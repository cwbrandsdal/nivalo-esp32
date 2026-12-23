// Stored readings across power cuts (D2 of the issue's brief, specs/cloud-mqtt-v1.1.md 19.2): a day with several
// outages, long enough to fill the ring twice with a gap open for a long time, is run once without a cut and then once
// with the power cut at every single write and erase. After each cut the device restarts: a new boot, the clock invalid
// until it is online again, so readings are taken undated too. At the end it is online until the log is empty, and
// what a model of the server (19.3) received is compared with what was measured:
// - every reading stored (capture said so) arrives exactly once, at its own time, in capture order, unless it is an
//   undated reading of a boot that never got its time, which is counted in a gap `clock` instead;
// - nothing arrives that wasn't taken, nothing twice; every batch's total adds up;
// - lost readings are counted in gaps, never more than were lost;
// - the log ends empty.
// A second part lets the sketch format the partition (LittleFS writes its first two blocks) after every n-th write or
// erase: the log never writes or erases again, neither in that boot nor after a restart.
#include "flash_model.h"
#include "stored_test_support.h"

#include <NivaloReadingsLog.h>
#include <NivaloWire.h>

#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace
{
const char *const DeviceId = "99999999-9999-4999-8999-999999999999";
const int64_t Base = 1795000000000LL; // 2026-11-18
const uint32_t Sectors = 6U;          // two control sectors, a ring of four
const int Names = 4;

std::mt19937 &source()
{
    static std::mt19937 random(5U);
    return random;
}
void randomBytes(uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)source()();
}

bool online(int minute)
{
    // Online, offline long enough to fill the ring and lose readings, back online, offline again, online.
    return minute < 30 || (minute >= 220 && minute < 260) || minute >= 450;
}
const int Minutes = 470;

enum Status
{
    LIVE,
    STORED,
    COUNTED,
    REFUSED,
    UNCERTAIN
};

struct Measured
{
    int64_t utc = 0;
    Status status = LIVE;
    bool dated = true;
    uint32_t boot = 0U;
};

struct Server
{
    uint32_t position = 0U;
    uint64_t total = 0U;
    std::vector<std::pair<long, int64_t>> rows; // id, at
    std::map<std::string, uint64_t> gaps;      // why -> count
    std::string stream;
    bool inconsistent = false;
    std::string why;

    uint32_t take(const char *body, size_t length)
    {
        DynamicJsonDocument document(16384);
        if (deserializeJson(document, body, length) != DeserializationError::Ok)
        {
            inconsistent = true;
            why = "a body that doesn't parse";
            return position;
        }
        const uint32_t n = document["n"];
        const uint64_t total = document["total"];
        if (stream.empty()) stream = document["stream"].as<const char *>();
        if (n != position + 1U) return position;
        uint64_t count = 0U;
        if (document.containsKey("rows"))
        {
            for (JsonObjectConst row : document["rows"].as<JsonArrayConst>())
            {
                int64_t at = 0;
                nivaloParseUtc(row["at"], &at);
                rows.push_back(std::make_pair(std::stol(row["value"].as<std::string>()), at));
                count++;
            }
        }
        else
        {
            count = document["gap"]["count"];
            gaps[document["gap"]["why"].as<std::string>()] += count;
        }
        if (this->total + count != total)
        {
            inconsistent = true;
            why = "batch " + std::to_string(n) + " total " + std::to_string(total) + " after " +
                  std::to_string(this->total) + " + " + std::to_string(count);
        }
        position = n;
        this->total = total;
        return position;
    }
};

struct Run
{
    long cutAt = -1;
    long formatAt = -1;
    bool cut = false;
    bool formatted = false;
    long opsAtFormat = 0;
    long ops = 0;
    std::vector<uint32_t> erases;
    std::string failure;
};

void formatLikeLittleFs(FlashModel &flash)
{
    // A LittleFS superblock in blocks 0 and 1: revision count, then "littlefs".
    for (uint32_t block = 0U; block < 2U; ++block)
    {
        uint8_t *bytes = flash.raw() + block * FlashModel::SectorBytes;
        memset(bytes, 0xFF, FlashModel::SectorBytes);
        const uint8_t superblock[] = {0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xFF, 0xF7, 'l', 'i', 't', 't',
                                      'l', 'e', 'f', 's'};
        memcpy(bytes, superblock, sizeof(superblock));
    }
}

Run runDay(long cutAt, long formatAt)
{
    Run run;
    run.cutAt = cutAt;
    run.formatAt = formatAt;
    FlashModel flash(Sectors, 3U);
    flash.cutAt = cutAt;
    if (formatAt >= 0)
    {
        flash.afterOp = [&](long op) {
            if (op == formatAt && !run.formatted)
            {
                formatLikeLittleFs(flash);
                run.formatted = true;
                run.opsAtFormat = op;
            }
        };
    }
    NivaloReadingsLog log(flash, randomBytes);
    if (formatAt == 0)
    {
        formatLikeLittleFs(flash);
        run.formatted = true;
    }
    uint32_t boot = 1U;
    int64_t bootUtc = Base;
    bool clockValid = false;
    std::vector<Measured> measured;
    Server server;
    static char body[3072];

    auto restart = [&](int64_t now) {
        flash.cutAt = -1;
        run.cut = true;
        ++boot;
        bootUtc = now;
        clockValid = false;
        log.open(DeviceId, boot);
    };
    // One step of the device; a cut in it restarts the device. False when it was cut.
    auto step = [&](int64_t now, const std::function<void()> &work) {
        try
        {
            work();
            return true;
        }
        catch (const FlashModel::Cut &)
        {
            restart(now);
            return false;
        }
    };

    step(Base, [&] { log.open(DeviceId, boot); });
    auto drain = [&](int64_t now, int batches) {
        for (int b = 0; b < batches; ++b)
        {
            NivaloLogBatch batch;
            bool sent = false;
            uint32_t through = 0U;
            if (!step(now, [&] {
                    sent = log.batch(body, sizeof(body), &batch);
                    if (sent) through = server.take(body, batch.length);
                    if (sent) (void)log.receipt(log.spool().stream, through);
                }))
                continue;
            if (!sent) break;
        }
    };

    for (int minute = 0; minute <= Minutes; ++minute)
    {
        const int64_t now = Base + (int64_t)minute * 60000;
        const bool isOnline = online(minute);
        if (isOnline && !clockValid)
        {
            clockValid = true;
            step(now, [&] { log.clock(now, now - bootUtc); });
        }
        for (int i = 0; i < Names; ++i)
        {
            const int64_t at = now + i * 1000;
            Measured reading;
            reading.utc = at;
            reading.boot = boot;
            if (isOnline)
            {
                reading.status = LIVE;
                measured.push_back(reading);
                continue;
            }
            reading.dated = clockValid;
            const long id = (long)measured.size();
            const std::string text = std::to_string(id);
            const std::string name = "r" + std::to_string(i);
            NivaloLogReading input;
            input.dated = clockValid;
            input.atMs = clockValid ? at : at - bootUtc;
            input.name = name.c_str();
            input.unit = "C";
            input.text = text.c_str();
            input.textLength = text.size();
            NivaloLogCapture result = NIVALO_LOG_REFUSED;
            const bool done = step(at, [&] { result = log.capture(input, at - bootUtc); });
            if (!done) reading.status = UNCERTAIN;
            else reading.status = result == NIVALO_LOG_STORED ? STORED : (result == NIVALO_LOG_COUNTED ? COUNTED : REFUSED);
            measured.push_back(reading);
        }
        if (isOnline) drain(now, 3);
        step(now, [&] { log.maintain(now - bootUtc); });
    }
    // Online until the log is empty.
    const int64_t end = Base + (int64_t)(Minutes + 1) * 60000;
    for (int round = 0; round < 400 && log.status() == NIVALO_LOG_READY; ++round)
    {
        step(end, [&] { log.maintain(end - bootUtc + round * 60000); });
        NivaloLogBatch batch;
        bool sent = false;
        step(end, [&] {
            sent = log.batch(body, sizeof(body), &batch);
            if (sent) (void)log.receipt(log.spool().stream, server.take(body, batch.length));
        });
        if (!sent && !log.sealed() && log.liveReadings() == 0U) break;
    }
    run.ops = flash.ops;
    run.erases = flash.eraseCount;

    if (run.formatted)
    {
        // Not a write or erase of ours after the sketch formatted the partition.
        if (flash.ops != run.opsAtFormat && formatAt > 0)
            run.failure = "the log wrote or erased " + std::to_string(flash.ops - run.opsAtFormat) +
                          " times after the partition was formatted";
        if (formatAt == 0 && flash.ops != 0)
            run.failure = "the log wrote or erased a partition the sketch had formatted";
        return run;
    }
    if (server.inconsistent)
    {
        run.failure = server.why;
        return run;
    }
    // What arrived, against what was measured.
    std::set<long> seen;
    long previous = -1;
    for (const auto &row : server.rows)
    {
        const long id = row.first;
        if (id < 0 || id >= (long)measured.size() ||
            (measured[(size_t)id].status != STORED && measured[(size_t)id].status != UNCERTAIN))
        {
            run.failure = "reading " + std::to_string(id) + " arrived but wasn't stored";
            return run;
        }
        if (!seen.insert(id).second)
        {
            run.failure = "reading " + std::to_string(id) + " arrived twice";
            return run;
        }
        if (row.second != measured[(size_t)id].utc)
        {
            run.failure = "reading " + std::to_string(id) + " arrived at another time";
            return run;
        }
        if (id < previous)
        {
            run.failure = "reading " + std::to_string(id) + " arrived out of order";
            return run;
        }
        previous = id;
    }
    uint64_t missingUndated = 0U;
    uint64_t uncertainUndated = 0U;
    uint64_t counted = 0U;
    uint64_t uncertain = 0U;
    for (size_t id = 0U; id < measured.size(); ++id)
    {
        const Measured &m = measured[id];
        if (m.status == COUNTED) counted++;
        if (m.status == UNCERTAIN)
        {
            uncertain++;
            if (!m.dated) uncertainUndated++;
        }
        if (m.status == STORED && seen.count((long)id) == 0U)
        {
            if (m.dated)
            {
                run.failure = "stored reading " + std::to_string(id) + " never arrived";
                return run;
            }
            missingUndated++;
        }
    }
    const uint64_t clockGaps = server.gaps["clock"];
    if (clockGaps < missingUndated || clockGaps > missingUndated + uncertainUndated)
    {
        run.failure = "gap clock " + std::to_string(clockGaps) + " for " + std::to_string(missingUndated) +
                      " undated readings";
        return run;
    }
    const uint64_t lost = server.gaps["full"] + server.gaps["storage"];
    if (lost > counted + uncertain)
    {
        run.failure = "gaps count " + std::to_string(lost) + " lost readings for " + std::to_string(counted) + " counted";
        return run;
    }
    if (log.status() != NIVALO_LOG_READY || log.sealed() || log.liveReadings() != 0U)
    {
        run.failure = "the log isn't empty at the end";
        return run;
    }
    if (cutAt < 0 && counted == 0U) run.failure = "the day never filled the ring";
    return run;
}
} // namespace

int main()
{
    int checked = 0;
    storedtest::context() = "a day without a cut";
    const Run clean = runDay(-1, -1);
    STORED_CHECK(clean.failure.empty(), clean.failure);
    STORED_CHECK(clean.ops > 100, "the day writes and erases (" << clean.ops << ")");
    ++checked;
    // The power cut at every single write and erase of the day.
    for (long k = 1; k <= clean.ops; ++k)
    {
        storedtest::context() = "the power cut at write or erase " + std::to_string(k);
        const Run run = runDay(k, -1);
        STORED_CHECK(run.failure.empty(), run.failure);
        ++checked;
    }
    // The sketch formats the partition before the log starts, and after every 7th write or erase.
    for (long k = 0; k <= clean.ops; k += (k == 0 ? 1 : 7))
    {
        storedtest::context() = "the sketch formats the partition after write or erase " + std::to_string(k);
        const Run run = runDay(-1, k);
        STORED_CHECK(run.failure.empty(), run.failure);
        ++checked;
    }
    std::printf("a day: %ld writes and erases; erases per sector:", clean.ops);
    for (uint32_t count : clean.erases) std::printf(" %u", count);
    std::printf("\n");
    return storedtest::finish("stored readings across power cuts", checked);
}
