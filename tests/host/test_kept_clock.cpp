// The clock a board keeps through its own sleep (#171; NivaloKeptClock.h, protocol 19.2 step 2), on the readings log
// and the flash model, over several starts of one board. Each start does what NivaloDeviceSleep.cpp does: RTC
// memory taken before anything else, network time (when it comes) for every pass, and at the end in the SDK's own
// sleep the kept clock for the readings (the settle), then RTC memory's record. The rules:
// - K2: a kept clock only after the SDK's own deep sleep, with the same firmware and a sound record, used once;
// - K3: how far off it may be adds up over every start without network time, back to 0 only with network time, and
//   above five minutes the start's readings are counted as lost (`clock`), as before;
// - K4: no batch carries a time ahead of the board's valid clock: a reading dated ahead waits until it is there;
// - K5: a start that gets network time dates its readings by that.
#include "flash_model.h"
#include "stored_test_support.h"

#include <NivaloJournal.h>
#include <NivaloKeptClock.h>
#include <NivaloReadingsLog.h>
#include <NivaloUplink.h>
#include <NivaloWire.h>

#include <map>
#include <random>
#include <string>
#include <vector>

namespace
{
const char *const Device = "99999999-9999-4999-8999-999999999999";
const int64_t Base = 1795000000000LL;
const int64_t Minute = 60000;
const uint8_t Firmware[8] = {1, 2, 3, 4, 5, 6, 7, 8};
const uint8_t OtherFirmware[8] = {1, 2, 3, 4, 5, 6, 7, 9};

std::mt19937 &source()
{
    static std::mt19937 random(17U);
    return random;
}
void randomBytes(uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)source()();
}

// One board, start after start: its flash, its RTC memory, the true time and its RTC clock.
struct Board
{
    FlashModel flash{8U};
    NivaloReadingsLog log{flash, randomBytes};
    NivaloKeptClockRecord rtcMemory = {};
    NivaloKeptClock kept;
    const uint8_t *firmware = Firmware;
    int64_t utcMs = Base;
    // The RTC clock counts rtcPermille / 1000 of the true time.
    uint64_t rtcUs = 7000000ULL;
    int64_t rtcPermille = 1000;
    int64_t monotonicMs = 0;
    bool clockValid = false;
    // Each reading's true time.
    std::map<long, int64_t> taken;

    void run(int64_t ms)
    {
        utcMs += ms;
        rtcUs += (uint64_t)(ms * rtcPermille);
        monotonicMs += ms;
    }
    // A start: RTC memory taken before setup(), the log opened (a run of its own).
    void start(bool wokeFromDeepSleep, const uint8_t *image = Firmware)
    {
        firmware = image;
        kept = NivaloKeptClock();
        kept.take(NivaloKeptClock::takeFrom(rtcMemory), wokeFromDeepSleep, firmware);
        const NivaloLogStatus status = log.open(Device);
        STORED_CHECK(status == NIVALO_LOG_READY || status == NIVALO_LOG_BLANK, "the log opens: " << (int)status);
        monotonicMs = 0;
        clockValid = false;
        run(300);
    }
    // Network time (the first pass with a valid clock): the spool's service dates by it, the kept clock goes.
    void networkTime()
    {
        clockValid = true;
        log.clock(utcMs, monotonicMs);
        int64_t offBy = 0;
        int64_t keptMs = 0;
        int64_t bound = 0;
        (void)kept.networkTime(utcMs, rtcUs, &offBy, &keptMs, &bound);
    }
    // Passes of the service for ms.
    void pass(int64_t ms)
    {
        run(ms);
        if (clockValid) log.clock(utcMs, monotonicMs);
    }
    // A reading offered to flash now: with its UTC while the clock is valid, else its time since the start.
    void reading(long id)
    {
        taken[id] = utcMs;
        const std::string text = std::to_string(id);
        NivaloLogReading r;
        r.dated = clockValid;
        r.atMs = clockValid ? utcMs : monotonicMs;
        r.name = "temp";
        r.unit = "C";
        r.text = text.c_str();
        r.textLength = text.size();
        STORED_CHECK(log.capture(r, monotonicMs) == NIVALO_LOG_STORED, "reading " << id << " stored");
    }
    // The end in the SDK's own sleep (NivaloDevice::sleepNow()): the kept clock dates this start's readings, then
    // what was still queued goes in (the settle), then RTC memory's record, then the sleep itself.
    void sleep(int64_t ms, long queued = -1)
    {
        int64_t keptUtcMs = 0;
        if (kept.dates(clockValid, rtcUs, &keptUtcMs)) log.clock(keptUtcMs, monotonicMs);
        if (queued >= 0)
        {
            // Queued while the clock wasn't valid: its time since the start, dated as it goes into the log.
            taken[queued] = utcMs;
            const std::string text = std::to_string(queued);
            NivaloLogReading r;
            r.dated = false;
            r.atMs = monotonicMs;
            r.name = "temp";
            r.text = text.c_str();
            r.textLength = text.size();
            STORED_CHECK(log.capture(r, monotonicMs) != NIVALO_LOG_REFUSED, "queued reading " << queued << " taken");
        }
        log.settle(monotonicMs);
        rtcMemory = kept.keep(clockValid, utcMs, rtcUs, firmware);
        run(ms);
    }
    // A deep sleep of the sketch's own: RTC memory as the start left it.
    void ownSleep(int64_t ms)
    {
        log.settle(monotonicMs);
        run(ms);
    }
};

// What the batches carried, each reading's time, and the gaps by why.
struct Drained
{
    std::map<long, int64_t> times;
    std::map<std::string, uint32_t> gaps;
    // A row whose time lay after the valid clock its batch was made at.
    bool ahead = false;
};

// Every batch the log gives now, against the board's valid clock now; each erased by its receipt.
void drain(Board &board, Drained &out)
{
    static char body[3072];
    for (int i = 0; i < 100; ++i)
    {
        NivaloLogBatch batch;
        if (!board.log.batch(body, sizeof(body), &batch, board.utcMs)) break;
        DynamicJsonDocument document(16384);
        deserializeJson(document, static_cast<const char *>(body), batch.length);
        if (document.containsKey("rows"))
        {
            for (JsonObjectConst row : document["rows"].as<JsonArrayConst>())
            {
                int64_t at = 0;
                nivaloParseUtc(row["at"], &at);
                if (at > board.utcMs) out.ahead = true;
                out.times[std::stol(row["value"].as<std::string>())] = at;
            }
        }
        else
        {
            JsonObjectConst gap = document["gap"];
            out.gaps[gap["why"].as<std::string>()] += gap["count"].as<uint32_t>();
            for (const char *key : {"from", "to"})
            {
                int64_t at = 0;
                if (gap.containsKey(key) && nivaloParseUtc(gap[key], &at) && at > board.utcMs) out.ahead = true;
            }
        }
        if (board.log.receipt(board.log.spool().stream, batch.n) != NIVALO_LOG_RECEIPT_ERASED) break;
    }
}

Drained drain(Board &board)
{
    Drained out;
    drain(board, out);
    return out;
}

// How far reading id's time is from its true time; a large number when it didn't arrive.
int64_t offBy(Board &board, const Drained &drained, long id)
{
    const auto at = drained.times.find(id);
    if (at == drained.times.end()) return INT64_MAX;
    const int64_t off = at->second - board.taken[id];
    return off < 0 ? -off : off;
}

uint32_t lost(const Drained &drained)
{
    const auto clock = drained.gaps.find("clock");
    return clock == drained.gaps.end() ? 0U : clock->second;
}
} // namespace

int main()
{
    int checked = 0;
    {
        storedtest::context() = "three starts without network time between two with it";
        Board board;
        board.rtcPermille = 1010;
        board.start(false);
        board.networkTime();
        board.reading(1);
        board.sleep(10 * Minute);
        for (long id = 2; id <= 4; ++id)
        {
            board.start(true);
            board.pass(2000);
            board.reading(id);
            board.sleep(10 * Minute);
        }
        board.start(true);
        board.pass(2000);
        board.networkTime();
        board.reading(5);
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.size() == 5U && lost(drained) == 0U,
                     drained.times.size() << " of 5 arrived, " << lost(drained) << " counted lost");
        STORED_CHECK(offBy(board, drained, 1) == 0 && offBy(board, drained, 5) == 0, "network time's readings exact");
        // A 1 % fast RTC clock over at most about 31 minutes: off by under 20 s, and within the bound of 5 %.
        for (long id = 2; id <= 4; ++id)
        {
            STORED_CHECK(offBy(board, drained, id) > 0 && offBy(board, drained, id) < 20000,
                         "reading " << id << " off by " << offBy(board, drained, id) << " ms");
        }
        ++checked;
    }
    {
        storedtest::context() = "the bound adds up over the starts without network time (K3)";
        Board board;
        board.start(false);
        board.networkTime();
        board.sleep(40 * Minute);
        // After 40, 80 and 120 minutes the kept clock may be off by 2, 4 and 6 minutes.
        for (long id = 2; id <= 4; ++id)
        {
            board.start(true);
            board.pass(2000);
            board.reading(id);
            board.sleep(40 * Minute);
        }
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(offBy(board, drained, 2) < 1000 && offBy(board, drained, 3) < 1000,
                     "the readings within 5 minutes arrive with their times");
        STORED_CHECK(drained.times.count(4) == 0U && lost(drained) == 1U,
                     "the one beyond 5 minutes is counted lost: " << lost(drained) << ", "
                                                                  << drained.times.count(4) << " arrived");
        ++checked;
    }
    {
        storedtest::context() = "network time sets the bound back to 0 (K3)";
        Board board;
        board.start(false);
        board.networkTime();
        board.sleep(40 * Minute);
        for (long id = 2; id <= 3; ++id)
        {
            board.start(true);
            board.reading(id);
            board.sleep(40 * Minute);
        }
        // Network time again, then another 40 minutes without: off by 2 minutes, not 8.
        board.start(true);
        board.networkTime();
        board.sleep(40 * Minute);
        board.start(true);
        board.reading(6);
        board.sleep(40 * Minute);
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.size() == 3U && offBy(board, drained, 6) < 1000 && lost(drained) == 0U,
                     drained.times.size() << " of 3 arrived, reading 6 off by " << offBy(board, drained, 6));
        ++checked;
    }
    {
        storedtest::context() = "a start that isn't the wake from a deep sleep has no kept clock (K2)";
        Board board;
        board.start(false);
        board.networkTime();
        board.sleep(10 * Minute);
        board.start(false);
        board.reading(2);
        board.sleep(10 * Minute);
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.empty() && lost(drained) == 1U, lost(drained) << " counted lost");
        ++checked;
    }
    {
        storedtest::context() = "another firmware has no kept clock (K2)";
        Board board;
        board.start(false);
        board.networkTime();
        board.sleep(10 * Minute);
        board.start(true, OtherFirmware);
        board.reading(2);
        board.sleep(10 * Minute);
        board.start(true, OtherFirmware);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.empty() && lost(drained) == 1U, lost(drained) << " counted lost");
        ++checked;
    }
    {
        storedtest::context() = "a damaged record is no kept clock (K2)";
        Board board;
        board.start(false);
        board.networkTime();
        board.sleep(10 * Minute);
        board.rtcMemory.utcMs ^= 0x10000;
        board.start(true);
        board.reading(2);
        board.sleep(10 * Minute);
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.empty() && lost(drained) == 1U, lost(drained) << " counted lost");
        ++checked;
    }
    {
        storedtest::context() = "the record is used once: the wake from a sleep of the sketch's own has none (K2)";
        Board board;
        board.start(false);
        board.networkTime();
        board.sleep(10 * Minute);
        board.start(true);
        board.reading(2);
        board.ownSleep(10 * Minute);
        board.start(true);
        board.reading(3);
        board.sleep(10 * Minute);
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.empty() && lost(drained) == 2U, lost(drained) << " counted lost of 2");
        ++checked;
    }
    {
        storedtest::context() = "a reading dated ahead waits until the valid clock is there (K4)";
        Board board;
        // A 4 % fast RTC clock: after an hour the kept clock is 2.4 minutes ahead (and may be off by 3).
        board.rtcPermille = 1040;
        board.start(false);
        board.networkTime();
        board.reading(1);
        board.sleep(60 * Minute);
        board.start(true);
        board.reading(2);
        board.sleep(30000);
        board.start(true);
        board.networkTime();
        board.reading(3);
        // The reading of network time goes; the one dated ahead, and the one behind it, wait.
        Drained drained = drain(board);
        STORED_CHECK(drained.times.size() == 1U && drained.times.count(1) == 1U && !drained.ahead,
                     drained.times.size() << " sent" << (drained.ahead ? ", one ahead of the clock" : ""));
        // Two minutes on, the clock is there.
        board.pass(2 * Minute);
        drain(board, drained);
        STORED_CHECK(drained.times.size() == 3U && !drained.ahead && lost(drained) == 0U,
                     drained.times.size() << " of 3 arrived" << (drained.ahead ? ", one ahead of the clock" : ""));
        ++checked;
    }
    {
        storedtest::context() = "a gap dated ahead waits too (K4)";
        Board board;
        board.rtcPermille = 1040;
        board.log.limitReadings(1U);
        board.start(false);
        board.networkTime();
        board.reading(1);
        board.sleep(60 * Minute);
        // The log is full: the reading queued at the sleep is counted lost, with the kept clock's time.
        board.start(true);
        board.sleep(30000, 2);
        board.start(true);
        board.networkTime();
        Drained drained = drain(board);
        STORED_CHECK(drained.times.size() == 1U && drained.gaps.empty() && !drained.ahead,
                     drained.gaps.size() << " gap(s) sent" << (drained.ahead ? ", ahead of the clock" : ""));
        board.pass(2 * Minute);
        drain(board, drained);
        STORED_CHECK(drained.gaps.count("full") == 1U && drained.gaps["full"] == 1U && !drained.ahead,
                     drained.gaps.size() << " gap(s)" << (drained.ahead ? ", ahead of the clock" : ""));
        ++checked;
    }
    {
        storedtest::context() = "network time that came just before the sleep dates the start's readings (K5)";
        Board board;
        board.rtcPermille = 1020;
        board.start(false);
        board.networkTime();
        board.sleep(10 * Minute);
        board.start(true);
        board.reading(2);
        // The clock became valid after the last pass that took note of it: the settle before the sleep dates by it.
        board.pass(3000);
        board.clockValid = true;
        board.log.clock(board.utcMs, board.monotonicMs);
        board.sleep(10 * Minute, 4);
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(offBy(board, drained, 2) == 0 && offBy(board, drained, 4) == 0,
                     "off by " << offBy(board, drained, 2) << " and " << offBy(board, drained, 4) << " ms");
        ++checked;
    }
    {
        storedtest::context() = "a start with network time, then none at its sleep, dates by network time (K5)";
        Board board;
        board.rtcPermille = 1020;
        board.start(false);
        board.networkTime();
        board.sleep(10 * Minute);
        board.start(true);
        board.reading(2);
        board.pass(3000);
        board.networkTime();
        board.reading(3);
        board.pass(3000);
        // The clock no longer valid at the sleep: what is queued is dated by the last valid clock.
        board.clockValid = false;
        board.pass(3000);
        board.sleep(10 * Minute, 4);
        board.start(true);
        board.networkTime();
        const Drained drained = drain(board);
        STORED_CHECK(drained.times.size() == 3U && offBy(board, drained, 2) == 0 && offBy(board, drained, 3) == 0 &&
                         offBy(board, drained, 4) == 0,
                     drained.times.size() << " of 3; reading 4 off by " << offBy(board, drained, 4) << " ms");
        ++checked;
    }
    return storedtest::finish("nivalo_kept_clock_tests", checked);
}
