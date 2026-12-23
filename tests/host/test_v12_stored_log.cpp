// The readings log's own rules (NivaloReadingsLog.h), case by case on the flash model:
// - whose the partition is: a file system, unknown data, a damaged header or another format is never touched; a log
//   cut short while it was being started is taken again; a sketch that formats between start and first store is
//   noticed;
// - a board that restarts often (sleeping) goes on in the same sector;
// - a record of a closed sector that doesn't check becomes a gap `storage` with the right count;
// - a full ring still takes the clock record, so its undated readings get their time;
// - a start-over with the power cut at every write and erase leaves nothing of the old identity;
// - a sealed batch whose entries no longer check goes out as a gap `storage` with the same number and total;
// - the batch on the way goes again on session.json's schedule (schedules.stored), waits while a live message does,
//   and a new batch goes no sooner than a second after the last.
#include "flash_model.h"
#include "stored_test_support.h"

#include <NivaloJournal.h>
#include <NivaloReadingsLog.h>
#include <NivaloSpool.h>
#include <NivaloUplink.h>
#include <NivaloWire.h>

#include <random>
#include <string>
#include <vector>

namespace
{
const char *const OldDevice = "99999999-9999-4999-8999-999999999999";
const char *const NewDevice = "99999999-9999-4999-8999-99999999999a";
const int64_t Base = 1795000000000LL;

std::mt19937 &source()
{
    static std::mt19937 random(9U);
    return random;
}
void randomBytes(uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)source()();
}

NivaloLogCapture store(NivaloReadingsLog &log, long id, bool dated, int64_t atMs, const char *name = "temp")
{
    const std::string text = std::to_string(id);
    NivaloLogReading reading;
    reading.dated = dated;
    reading.atMs = atMs;
    reading.name = name;
    reading.unit = "C";
    reading.text = text.c_str();
    reading.textLength = text.size();
    return log.capture(reading, 0);
}

// Every batch until the log is empty: rows' values, and gaps as (why, count).
struct Drained
{
    std::vector<long> values;
    std::vector<std::pair<std::string, uint32_t>> gaps;
    std::vector<int64_t> times;
    uint32_t batches = 0U;
};
Drained drain(NivaloReadingsLog &log)
{
    Drained out;
    static char body[3072];
    for (int i = 0; i < 1000; ++i)
    {
        NivaloLogBatch batch;
        if (!log.batch(body, sizeof(body), &batch)) break;
        DynamicJsonDocument document(16384);
        deserializeJson(document, static_cast<const char *>(body), batch.length);
        if (document.containsKey("rows"))
        {
            for (JsonObjectConst row : document["rows"].as<JsonArrayConst>())
            {
                out.values.push_back(std::stol(row["value"].as<std::string>()));
                int64_t at = 0;
                nivaloParseUtc(row["at"], &at);
                out.times.push_back(at);
            }
        }
        else
        {
            out.gaps.push_back(std::make_pair(document["gap"]["why"].as<std::string>(), document["gap"]["count"].as<uint32_t>()));
        }
        out.batches++;
        if (log.receipt(log.spool().stream, batch.n) != NIVALO_LOG_RECEIPT_ERASED) break;
    }
    return out;
}

void littleFs(FlashModel &flash)
{
    for (uint32_t block = 0U; block < 2U; ++block)
    {
        uint8_t *bytes = flash.raw() + block * FlashModel::SectorBytes;
        memset(bytes, 0xFF, FlashModel::SectorBytes);
        const uint8_t superblock[] = {0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xFF, 0xF7, 'l', 'i', 't', 't',
                                      'l', 'e', 'f', 's'};
        memcpy(bytes, superblock, sizeof(superblock));
    }
}

// The partition is left alone: open says so, a reading is refused, and nothing is written or erased.
void expectLeftAlone(FlashModel &flash, const std::string &what)
{
    storedtest::context() = what;
    NivaloReadingsLog log(flash, randomBytes);
    const long before = flash.ops;
    STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_NOT_OURS, "not ours");
    STORED_CHECK(store(log, 1, true, Base) == NIVALO_LOG_REFUSED, "refused");
    STORED_CHECK(!log.startOver(NewDevice), "no start-over");
    STORED_CHECK(flash.ops == before, "nothing written or erased");
}
} // namespace

int main()
{
    int checked = 0;

    // --- whose it is ---------------------------------------------------------------------------------------------
    {
        FlashModel flash(32U);
        littleFs(flash);
        expectLeftAlone(flash, "LittleFS in the partition");
        ++checked;
    }
    {
        FlashModel flash(32U);
        // SPIFFS writes its object lookup pages at the start of each block it uses.
        const uint8_t lookup[] = {0x01, 0x80, 0x02, 0x80, 0x03, 0x80};
        flash.scribble(5U * FlashModel::SectorBytes, lookup, sizeof(lookup));
        expectLeftAlone(flash, "SPIFFS in one block");
        ++checked;
    }
    {
        FlashModel flash(32U);
        const uint8_t data[] = {0x12, 0x34};
        flash.scribble(20U * FlashModel::SectorBytes + 1000U, data, sizeof(data));
        expectLeftAlone(flash, "two bytes of unknown data inside a sector");
        ++checked;
    }
    {
        // A log of ours, then a header damaged.
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        for (long i = 0; i < 400; ++i) store(log, i, true, Base + i * 1000);
        flash.raw()[3U * FlashModel::SectorBytes + 17U] ^= 0x10U;
        expectLeftAlone(flash, "a log with a ring header damaged");
        ++checked;
    }
    {
        // A header of ours of a format this SDK doesn't know.
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        store(log, 1, true, Base);
        uint8_t *h = flash.raw();
        h[4] = 2U;
        const uint32_t crc = nivaloCrc32(h, 28U);
        for (int i = 0; i < 4; ++i) h[28 + i] = (uint8_t)(crc >> (8 * i));
        expectLeftAlone(flash, "a log of format 2");
        ++checked;
    }
    {
        storedtest::context() = "a start cut inside the magic, or behind it";
        const uint8_t partial[] = {(uint8_t)('N' | 0x81), (uint8_t)('V' | 0x01), 0xFF, 0xFF};
        for (int variant = 0; variant < 3; ++variant)
        {
            FlashModel flash(8U);
            if (variant == 0) flash.scribble(0U, partial, sizeof(partial));
            if (variant >= 1)
            {
                const uint8_t magic[] = {'N', 'V', 'R', 'D', 0x01, 0x01};
                flash.scribble(0U, magic, variant == 1 ? 4U : sizeof(magic));
            }
            NivaloReadingsLog log(flash, randomBytes);
            STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_BLANK, "taken again (" << variant << ")");
            STORED_CHECK(store(log, 1, true, Base) == NIVALO_LOG_STORED, "stores (" << variant << ")");
            STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "ready after a restart (" << variant << ")");
            ++checked;
        }
        FlashModel flash(8U);
        const uint8_t magic[] = {'N', 'V', 'R', 'D'};
        flash.scribble(0U, magic, sizeof(magic));
        const uint8_t more[] = {0x00};
        flash.scribble(100U, more, sizeof(more));
        expectLeftAlone(flash, "a magic with something behind its first 32 bytes");
        ++checked;
    }
    {
        storedtest::context() = "the sketch formats between the start and the first stored reading";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_BLANK, "blank");
        littleFs(flash);
        const long before = flash.ops;
        STORED_CHECK(store(log, 1, true, Base) == NIVALO_LOG_REFUSED, "refused");
        STORED_CHECK(flash.ops == before && log.status() == NIVALO_LOG_NOT_OURS, "nothing written");
        ++checked;
    }

    // --- a sleeping board: a restart goes on in the same sector ------------------------------------------------------
    {
        storedtest::context() = "fifty restarts, one reading each";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        for (uint32_t boot = 1U; boot <= 50U; ++boot)
        {
            log.open(OldDevice);
            STORED_CHECK(store(log, boot, true, Base + boot * 60000) == NIVALO_LOG_STORED, "stored at boot " << boot);
        }
        STORED_CHECK(log.headSequence() == 1U, "still the first ring sector: " << log.headSequence());
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 50U && drained.gaps.empty(), "all fifty arrive");
        ++checked;
    }

    // --- a damaged record in a closed sector ---------------------------------------------------------------------------
    {
        storedtest::context() = "a record in the middle of a closed sector doesn't check";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long stored = 0;
        while (log.headSequence() < 3U)
        {
            store(log, stored, true, Base + stored * 1000);
            stored++;
        }
        // The tenth record of the first ring sector (sector 2): its CRC no longer checks.
        uint8_t *sector = flash.raw() + 2U * FlashModel::SectorBytes;
        uint32_t offset = 32U;
        for (int record = 0; record < 10; ++record) offset += (uint32_t)((sector[offset] | (sector[offset + 1U] << 8)) + 3U) & ~3U;
        sector[offset + 6U] ^= 0x01U;
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "still ours");
        const Drained drained = drain(log);
        uint32_t lost = 0U;
        for (const auto &gap : drained.gaps)
        {
            if (gap.first == "storage") lost += gap.second;
        }
        STORED_CHECK(drained.values.size() + lost == (size_t)stored, drained.values.size() << " rows + " << lost
                                                                                           << " lost of " << stored);
        STORED_CHECK(lost > 0U && drained.values.size() >= 10U && drained.values[9] == 9, "the first ten arrive");
        ++checked;
    }

    // --- a full ring still takes the clock record ----------------------------------------------------------------------
    {
        storedtest::context() = "undated readings fill the ring, then the clock comes";
        FlashModel flash(4U); // a ring of two
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long stored = 0;
        long counted = 0;
        for (long i = 0; i < 400; ++i)
        {
            const NivaloLogCapture result = store(log, i, false, 1000 + i * 1000);
            if (result == NIVALO_LOG_STORED) stored++;
            if (result == NIVALO_LOG_COUNTED) counted++;
        }
        STORED_CHECK(counted > 0, "the ring is full");
        log.clock(Base + 1000000, 1000000);
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == (size_t)stored, drained.values.size() << " rows of " << stored);
        bool timed = !drained.times.empty();
        for (size_t i = 0U; i < drained.times.size(); ++i)
            timed = timed && drained.times[i] == Base + 1000000 - (1000000 - (1000 + drained.values[i] * 1000));
        STORED_CHECK(timed, "every row has its real time");
        ++checked;
    }

    // --- a start-over with the power cut at every write and erase -----------------------------------------------------
    {
        FlashModel base(8U);
        NivaloReadingsLog log(base, randomBytes);
        log.open(OldDevice);
        for (long i = 0; i < 300; ++i) store(log, i, true, Base + i * 1000);
        const std::string oldStream = log.spool().stream;
        uint8_t oldLogId[8];
        memcpy(oldLogId, base.raw() + 8, 8);
        // How many writes and erases a start-over takes.
        long steps = 0;
        {
            FlashModel copy = base;
            NivaloReadingsLog probe(copy, randomBytes);
            probe.open(OldDevice);
            const long before = copy.ops;
            probe.startOver(NewDevice);
            steps = copy.ops - before;
        }
        for (long k = 1; k <= steps; ++k)
        {
            storedtest::context() = "a start-over cut at its write or erase " + std::to_string(k);
            FlashModel flash = base;
            NivaloReadingsLog cut(flash, randomBytes);
            cut.open(OldDevice);
            flash.cutAt = flash.ops + k;
            try
            {
                cut.startOver(NewDevice);
            }
            catch (const FlashModel::Cut &)
            {
            }
            flash.cutAt = -1;
            // The claim went on: the new identity is the present one from now on.
            NivaloReadingsLog after(flash, randomBytes);
            const NivaloLogStatus status = after.open(NewDevice);
            STORED_CHECK(status == NIVALO_LOG_READY || status == NIVALO_LOG_BLANK, "the log after the cut");
            if (status == NIVALO_LOG_READY && after.otherIdentity()) STORED_CHECK(after.startOver(NewDevice), "starts over");
            STORED_CHECK(!after.spool().exists || after.spool().stream != oldStream, "nothing of the old stream");
            STORED_CHECK(store(after, 1000, true, Base + 1000000) == NIVALO_LOG_STORED, "stores for the new identity");
            STORED_CHECK(after.spool().exists && after.spool().stream != oldStream && after.spool().erased == 0U,
                         "a new stream");
            for (uint32_t s = 0U; s < flash.sectors(); ++s)
                STORED_CHECK(memcmp(flash.raw() + s * FlashModel::SectorBytes + 8, oldLogId, 8) != 0 ||
                                 flash.raw()[s * FlashModel::SectorBytes] != 'N',
                             "sector " << s << " still holds the old log");
            const Drained drained = drain(after);
            STORED_CHECK(drained.values.size() == 1U && drained.values[0] == 1000, "only the new identity's reading");
            ++checked;
        }
    }

    // --- a sealed batch whose entries no longer check ------------------------------------------------------------------
    {
        storedtest::context() = "the sealed batch's entries are damaged";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long stored = 0;
        while (log.headSequence() < 2U)
        {
            store(log, stored, true, Base + stored * 1000);
            stored++;
        }
        static char body[3072];
        NivaloLogBatch first;
        STORED_CHECK(log.batch(body, sizeof(body), &first) && first.n == 1U, "sealed");
        // The second record of the first ring sector no longer checks.
        uint8_t *sector = flash.raw() + 2U * FlashModel::SectorBytes;
        const uint32_t second = 32U + (uint32_t)(((sector[32] | (sector[33] << 8)) + 3U) & ~3U);
        sector[second + 6U] ^= 0x01U;
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "ready");
        NivaloLogBatch again;
        STORED_CHECK(log.batch(body, sizeof(body), &again), "sent again");
        DynamicJsonDocument document(4096);
        deserializeJson(document, static_cast<const char *>(body), again.length);
        STORED_CHECK(again.n == first.n && again.total == first.total && document["gap"]["why"] == "storage" &&
                         document["gap"]["count"].as<uint64_t>() == first.total,
                     "the same n and total as a gap storage: " << std::string(body, again.length));
        ++checked;
    }

    // --- the largest poll fits the poll's buffer (a stored stream puts spool in every poll) ---------------------------
    {
        storedtest::context() = "the largest poll";
        NivaloPoll poll;
        poll.q = 4294967295U;
        poll.hasSpool = true;
        memcpy(poll.spoolStream, "77777777-7777-4777-8777-777777777777", 37U);
        poll.spoolErased = 4294967295U;
        poll.spoolTotal = 9007199254740991ULL;
        char exact[NivaloPollPayloadCapacity];
        const size_t length = nivaloPollPayload(poll, exact, sizeof(exact));
        STORED_CHECK(length == NivaloPollPayloadCapacity - 1U, "the largest poll takes " << length << " bytes");
        char small[NivaloPollPayloadCapacity - 1U];
        STORED_CHECK(nivaloPollPayload(poll, small, sizeof(small)) == 0U, "a byte less doesn't hold it");
        ++checked;
    }

    // --- the send schedule ---------------------------------------------------------------------------------------
    {
        storedtest::context() = "session.json schedules.stored";
        std::unique_ptr<DynamicJsonDocument> document = storedtest::loadFixture("fixtures/v1.2/vectors/session.json");
        NivaloStoredSchedule schedule;
        STORED_CHECK(schedule.due(0, false) == NivaloStoredSchedule::NOTHING, "nothing before a welcome agreed store");
        schedule.start();
        STORED_CHECK(schedule.due(0, true) == NivaloStoredSchedule::NOTHING, "a live message first");
        STORED_CHECK(schedule.due(0, false) == NivaloStoredSchedule::SEND_NEW, "the batch on the way goes at once");
        schedule.sent(0);
        std::vector<int64_t> repeats;
        for (int64_t ms = 0; ms <= 95000; ms += 100)
        {
            if (schedule.due(ms, false) == NivaloStoredSchedule::REPEAT)
            {
                repeats.push_back(ms);
                schedule.repeated(ms);
            }
        }
        JsonArrayConst offsets = (*document)["schedules"]["stored"]["offsets"];
        STORED_CHECK(repeats.size() == offsets.size(), repeats.size() << " repeats");
        for (size_t i = 0U; i < repeats.size() && i < offsets.size(); ++i)
            STORED_CHECK(repeats[i] == offsets[i].as<int64_t>() * 1000, "repeat " << i << " at " << repeats[i]);
        schedule.erased();
        STORED_CHECK(schedule.due(95000, false) == NivaloStoredSchedule::SEND_NEW, "the next batch after the receipt");
        schedule.sent(95000);
        schedule.erased();
        STORED_CHECK(schedule.due(95500, false) == NivaloStoredSchedule::NOTHING, "at most one new batch a second");
        STORED_CHECK(schedule.due(96000, false) == NivaloStoredSchedule::SEND_NEW, "a second later");
        schedule.stop();
        STORED_CHECK(schedule.due(97000, false) == NivaloStoredSchedule::NOTHING, "nothing once the connection ended");
        ++checked;
    }

    return storedtest::finish("the readings log", checked);
}
