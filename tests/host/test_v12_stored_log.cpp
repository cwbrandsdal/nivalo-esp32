// The readings log's own rules (NivaloReadingsLog.h), case by case on the flash model:
// - whose the partition is: a file system, unknown data, a damaged header or another format is never touched; a log
//   cut short while it was being started is taken again; a sketch that formats between start and first store is
//   noticed;
// - a board that restarts often (sleeping) goes on in the same sector;
// - a record of a closed sector that doesn't check becomes a gap `storage` with the right count;
// - a full ring still takes the clock record, so its undated readings get their time;
// - a start-over with the power cut at every write and erase, and again at every write and erase of its repair,
//   leaves nothing of the old identity, and a start-over that fails leaves the log the old identity's (unused);
// - a sealed batch whose entries no longer check goes out as a gap `storage` with the same number and total;
// - a version on trial that goes back leaves the previous program (format 1) where it left off: the same stream,
//   erased number and total, the same batch on its way byte for byte, every reading once;
// - an offer that began before the spool's first open is refused, not taken and dropped;
// - the queue in front of the flash keeps what a minute brings while the service task is held (five names, twice),
//   and nothing queued for an earlier identity is written for the next (nivalo-esp32#184); a reading the log refuses
//   is said as lost, and holds nothing behind it;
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
#include <set>
#include <string>
#include <vector>

// The claim's hook, as NivaloDeviceStore.cpp defines it on a board (NivaloSpool.cpp sets it).
bool (*nivaloStartOverReadings)(const char *deviceId) = nullptr;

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

// A reading whose record takes exactly bytes (4-aligned, 24 to 84): its name is sized for it.
NivaloLogCapture storeSized(NivaloReadingsLog &log, long id, bool dated, int64_t atMs, size_t bytes, int64_t nowMs = 0)
{
    const std::string text = std::to_string(id);
    const std::string name(bytes - 18U - 1U - text.size(), 'n');
    NivaloLogReading reading;
    reading.dated = dated;
    reading.atMs = atMs;
    reading.name = name.c_str();
    reading.unit = "C";
    reading.text = text.c_str();
    reading.textLength = text.size();
    return log.capture(reading, nowMs);
}

// The bytes behind the last one written in a sector.
uint32_t sectorFree(FlashModel &flash, uint32_t sector)
{
    const uint8_t *bytes = flash.raw() + sector * FlashModel::SectorBytes;
    uint32_t end = 0U;
    for (uint32_t i = 0U; i < FlashModel::SectorBytes; ++i)
    {
        if (bytes[i] != 0xFFU) end = (i + 4U) & ~3U;
    }
    return FlashModel::SectorBytes - end;
}

// One reading stored, sent and erased by its receipt.
bool roundTrip(NivaloReadingsLog &log, long id)
{
    static char body[3072];
    if (store(log, id, true, Base + id * 1000) != NIVALO_LOG_STORED) return false;
    NivaloLogBatch batch;
    return log.batch(body, sizeof(body), &batch) && log.receipt(log.spool().stream, batch.n) == NIVALO_LOG_RECEIPT_ERASED;
}

uint32_t gapCount(const Drained &drained, const char *why)
{
    uint32_t count = 0U;
    for (const auto &gap : drained.gaps)
    {
        if (gap.first == why) count += gap.second;
    }
    return count;
}

bool hasControlHeader(FlashModel &flash, uint32_t sector) { return memcmp(flash.raw() + sector * FlashModel::SectorBytes, "NVRD", 4) == 0; }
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
        // The next start's repair: open, and the start-over again while the log is still the old identity's; the
        // second cut, when armed, comes in it, and the start after that repairs again.
        auto recover = [&](FlashModel &flash, NivaloReadingsLog &after, long secondCut, long *ops) {
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                flash.cutAt = (attempt == 0 && secondCut > 0) ? flash.ops + secondCut : -1;
                const long before = flash.ops;
                try
                {
                    const NivaloLogStatus status = after.open(NewDevice);
                    if (status == NIVALO_LOG_READY && after.otherIdentity()) (void)after.startOver(NewDevice);
                    if (ops != nullptr) *ops = flash.ops - before;
                    flash.cutAt = -1;
                    return;
                }
                catch (const FlashModel::Cut &)
                {
                }
            }
        };
        for (long k = 1; k <= steps; ++k)
        {
            long recoveryOps = 0;
            for (long j = 0; j <= recoveryOps; ++j)
            {
                storedtest::context() = "a start-over cut at its write or erase " + std::to_string(k) +
                                        (j == 0 ? std::string() : ", again at the " + std::to_string(j) + ". of its repair");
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
                recover(flash, after, j, j == 0 ? &recoveryOps : nullptr);
                const NivaloLogStatus status = after.status();
                STORED_CHECK((status == NIVALO_LOG_READY || status == NIVALO_LOG_BLANK) && !after.otherIdentity(),
                             "the log after the repair: " << (int)status);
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

    // --- what the first review found ---------------------------------------------------------------------------------
    {
        FlashModel flash(8U);
        const uint8_t one[] = {0x00};
        flash.scribble(16U, one, sizeof(one));
        expectLeftAlone(flash, "a blank magic with one byte behind it in the first 32 bytes");
        ++checked;
    }
    {
        FlashModel flash(8U);
        const uint8_t partial[] = {'N', 'V', 0xFF, 0xFF, 0xFF, 0x01};
        flash.scribble(0U, partial, sizeof(partial));
        expectLeftAlone(flash, "an unfinished magic with a byte behind it");
        ++checked;
    }
    {
        storedtest::context() = "a torn start, then the sketch writes into the first 32 bytes before the first reading";
        FlashModel flash(8U);
        const uint8_t partial[] = {'N', 'V', 0xFF, 0xFF};
        flash.scribble(0U, partial, sizeof(partial));
        NivaloReadingsLog log(flash, randomBytes);
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_BLANK, "taken again");
        const uint8_t one[] = {0x00};
        flash.scribble(16U, one, sizeof(one));
        const long before = flash.ops;
        STORED_CHECK(store(log, 1, true, Base) == NIVALO_LOG_REFUSED, "refused");
        STORED_CHECK(flash.ops == before && flash.raw()[16] == 0x00U, "sector 0 neither erased nor written");
        ++checked;
    }
    {
        storedtest::context() = "the sketch writes inside a ring sector the log hasn't taken yet";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        store(log, 0, true, Base);
        const uint8_t data[] = {0x12, 0x34};
        flash.scribble(4U * FlashModel::SectorBytes + 1000U, data, sizeof(data));
        for (long i = 1; i < 2000 && log.status() == NIVALO_LOG_READY; ++i) store(log, i, true, Base + i * 1000);
        STORED_CHECK(log.status() == NIVALO_LOG_NOT_OURS, "the log stops");
        STORED_CHECK(flash.raw()[4U * FlashModel::SectorBytes + 1000U] == 0x12U, "the sketch's bytes are still there");
        ++checked;
    }
    {
        storedtest::context() = "control sector 1 current, the sketch formats sector 0, then a claim";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long id = 0;
        while (!hasControlHeader(flash, 1U) && id < 500) roundTrip(log, id++);
        STORED_CHECK(hasControlHeader(flash, 1U), "control sector 1 is current");
        roundTrip(log, id++);
        // LittleFS's first block only.
        uint8_t *bytes = flash.raw();
        memset(bytes, 0xFF, FlashModel::SectorBytes);
        const uint8_t superblock[] = {0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xFF, 0xF7, 'l', 'i', 't', 't',
                                      'l', 'e', 'f', 's'};
        memcpy(bytes, superblock, sizeof(superblock));
        STORED_CHECK(!log.startOver(NewDevice), "no start-over");
        NivaloReadingsLog later(flash, randomBytes);
        STORED_CHECK(later.open(NewDevice) == NIVALO_LOG_NOT_OURS, "not ours at the next start either");
        STORED_CHECK(memcmp(flash.raw() + 8, "littlefs", 8) == 0, "the sketch's block is still there");
        ++checked;
    }
    {
        storedtest::context() = "the swap's intent torn four times in a row";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        int cuts = 0;
        flash.cutBytes = 12;
        flash.cutWrite = [&](uint32_t, const uint8_t *data, size_t length) {
            if (cuts >= 4 || length != 16U || data[2] != 20U || data[3] != 2U) return false;
            ++cuts;
            return true;
        };
        std::set<long> values;
        static char body[3072];
        for (long id = 0; id < 150; ++id)
        {
            try
            {
                store(log, id, true, Base + id * 1000);
                NivaloLogBatch batch;
                if (log.batch(body, sizeof(body), &batch))
                {
                    DynamicJsonDocument document(16384);
                    deserializeJson(document, static_cast<const char *>(body), batch.length);
                    if (log.receipt(log.spool().stream, batch.n) == NIVALO_LOG_RECEIPT_ERASED)
                    {
                        for (JsonObjectConst row : document["rows"].as<JsonArrayConst>())
                            values.insert(std::stol(row["value"].as<std::string>()));
                    }
                }
            }
            catch (const FlashModel::Cut &)
            {
                log.open(OldDevice);
            }
        }
        for (long value : drain(log).values) values.insert(value);
        STORED_CHECK(cuts == 4 && hasControlHeader(flash, 1U), "the swap happened after four cuts (" << cuts << ")");
        STORED_CHECK(values.size() == 150U && log.status() == NIVALO_LOG_READY, values.size() << " of 150 arrived");
        ++checked;
    }
    {
        storedtest::context() = "a take cut after its magic, then a swap while the log drains";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long id = 0;
        for (int i = 0; i < 40; ++i) roundTrip(log, id++);
        // The fifth ring sector taken: its header cut after the magic.
        int magics = 0;
        flash.cutBytes = 4;
        flash.cutWrite = [&](uint32_t address, const uint8_t *, size_t length) {
            if (address < 2U * FlashModel::SectorBytes || address % FlashModel::SectorBytes != 0U || length != 4U)
                return false;
            return ++magics == 5;
        };
        bool cut = false;
        try
        {
            for (int i = 0; i < 1000; ++i)
            {
                store(log, id, true, Base + id * 1000);
                id++;
            }
        }
        catch (const FlashModel::Cut &)
        {
            cut = true;
        }
        flash.cutWrite = nullptr;
        STORED_CHECK(cut, "cut at the magic");
        log.open(OldDevice);
        const Drained first = drain(log);
        STORED_CHECK(hasControlHeader(flash, 1U), "the control sector swapped while the log drained");
        NivaloReadingsLog after(flash, randomBytes);
        STORED_CHECK(after.open(OldDevice) == NIVALO_LOG_READY, "still ours after a restart");
        for (int i = 0; i < 500; ++i) store(after, 10000 + i, true, Base + (10000 + i) * 1000LL);
        const Drained second = drain(after);
        STORED_CHECK(after.status() == NIVALO_LOG_READY && second.values.size() == 500U,
                     second.values.size() << " of 500 after the ring went round");
        ++checked;
    }
    {
        storedtest::context() = "a read fails while opening, after a swap";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long id = 0;
        while (!hasControlHeader(flash, 1U) && id < 500) roundTrip(log, id++);
        for (int i = 0; i < 5; ++i) roundTrip(log, id++);
        const uint32_t erased = log.spool().erased;
        int headerReads = 0;
        flash.failRead = [&](uint32_t address, size_t length) {
            return address == FlashModel::SectorBytes && length == 32U && ++headerReads == 2;
        };
        NivaloReadingsLog reopened(flash, randomBytes);
        const long before = flash.ops;
        const NivaloLogStatus status = reopened.open(OldDevice);
        STORED_CHECK(headerReads >= 2 && flash.ops == before, "nothing written or erased (status " << (int)status << ")");
        flash.failRead = nullptr;
        NivaloReadingsLog later(flash, randomBytes);
        STORED_CHECK(later.open(OldDevice) == NIVALO_LOG_READY && later.spool().erased == erased,
                     "the next start finds every receipt: " << later.spool().erased << " of " << erased);
        ++checked;
    }
    {
        storedtest::context() = "the middle one of three readings in the head doesn't check";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        for (long i = 0; i < 3; ++i) store(log, i, true, Base + i * 1000);
        uint8_t *sector = flash.raw() + 2U * FlashModel::SectorBytes;
        const uint32_t second = 32U + (uint32_t)(((sector[32] | (sector[33] << 8)) + 3U) & ~3U);
        sector[second + 6U] ^= 0x01U;
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "ready");
        store(log, 3, true, Base + 3000);
        const Drained drained = drain(log);
        const uint32_t lost = gapCount(drained, "storage");
        STORED_CHECK(drained.values.size() == 2U && lost == 2U,
                     drained.values.size() << " rows and " << lost << " counted lost of 4");
        ++checked;
    }
    {
        storedtest::context() = "the clock record's write fails once";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        store(log, 1, false, 5000);
        flash.failWrites = true;
        log.clock(Base + 10000, 10000);
        flash.failWrites = false;
        log.maintain(10500);
        log.maintain(11000);
        const Drained drained = drain(log);
        STORED_CHECK(drained.times.size() == 1U && drained.times[0] == Base + 5000, drained.times.size() << " rows");
        ++checked;
    }
    {
        storedtest::context() = "a reading taken while the clock isn't valid, after a correction";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        log.clock(Base, 1000);
        // 5 s later the clock was set 700 ms ahead; then it isn't valid any more.
        log.clock(Base + 5700, 6000);
        store(log, 1, false, 10000);
        const Drained drained = drain(log);
        STORED_CHECK(drained.times.size() == 1U && drained.times[0] == Base + 9700,
                     "dated by the last valid clock: " << (drained.times.empty() ? 0 : drained.times[0] - Base));
        ++checked;
    }
    {
        storedtest::context() = "a full ring with room for a reading but not for a boot record before it";
        FlashModel flash(4U); // a ring of two
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        long id = 0;
        // Undated readings until the last ring sector is nearly full, then the clock (its record in the room kept).
        while ((log.headSequence() < 2U || sectorFree(flash, 3U) >= 124U) && id < 1000)
        {
            STORED_CHECK(storeSized(log, id, false, 1000 + id, 32U) == NIVALO_LOG_STORED, "stored " << id);
            id++;
        }
        log.clock(Base, 100000);
        const uint32_t free = sectorFree(flash, 3U);
        STORED_CHECK(free >= 44U && free < 100U, free << " bytes left");
        // The next run: an undated reading that fits with the clock's room kept, but not behind a boot record.
        log.open(OldDevice);
        const size_t bytes = (free - 24U) & ~(size_t)3U;
        STORED_CHECK(storeSized(log, id, false, 2000, bytes) == NIVALO_LOG_COUNTED, "counted as lost");
        ++checked;
    }
    {
        storedtest::context() = "a full log, ten wakes of 30 seconds with one reading lost in each";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.limitReadings(1U);
        log.open(OldDevice);
        STORED_CHECK(store(log, 0, true, Base) == NIVALO_LOG_STORED, "stored");
        for (long wake = 1; wake <= 10; ++wake)
        {
            log.open(OldDevice);
            STORED_CHECK(storeSized(log, wake, true, Base + wake * 60000, 32U, 30000) == NIVALO_LOG_COUNTED,
                         "counted in wake " << wake);
        }
        log.limitReadings(0U);
        log.open(OldDevice);
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 1U && gapCount(drained, "full") == 10U,
                     gapCount(drained, "full") << " counted of 10");
        ++checked;
    }
    {
        // Run 1: a dated reading; run 2: undated ones behind its boot record, then its clock; one small batch erases
        // the first few, so the next one starts in the middle of the sector.
        FlashModel base(8U);
        {
            NivaloReadingsLog log(base, randomBytes);
            log.open(OldDevice);
            store(log, 0, true, Base);
            log.open(OldDevice);
            for (long i = 1; i <= 8; ++i) store(log, i, false, 1000 * i);
            log.clock(Base + 100000, 100000);
            static char small[400];
            NivaloLogBatch batch;
            STORED_CHECK(log.batch(small, sizeof(small), &batch) &&
                             log.receipt(log.spool().stream, batch.n) == NIVALO_LOG_RECEIPT_ERASED &&
                             log.liveReadings() > 0U && log.liveReadings() < 8U,
                         "a small batch erased " << 9U - log.liveReadings());
        }
        for (uint32_t which = 1U; which <= 6U; ++which)
        {
            storedtest::context() = "allocation " + std::to_string(which) + " of a batch fails";
            FlashModel flash = base;
            NivaloReadingsLog log(flash, randomBytes);
            STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "ready");
            const uint32_t waiting = log.liveReadings();
            log.failAllocation(which);
            static char body[3072];
            NivaloLogBatch batch;
            if (log.batch(body, sizeof(body), &batch))
            {
                DynamicJsonDocument document(16384);
                deserializeJson(document, static_cast<const char *>(body), batch.length);
                STORED_CHECK(document["rows"].size() == waiting, "a whole batch: " << std::string(body, batch.length));
            }
            log.failAllocation(0U);
            const Drained drained = drain(log);
            bool timed = drained.values.size() == waiting && drained.gaps.empty();
            for (size_t i = 0U; timed && i < drained.values.size(); ++i)
                timed = drained.times[i] == Base + drained.values[i] * 1000;
            STORED_CHECK(timed, drained.values.size() << " rows of " << waiting << ", " << drained.gaps.size()
                                                      << " gaps, each at its time");
            ++checked;
        }
    }

    // --- what the second review found --------------------------------------------------------------------------------
    {
        storedtest::context() = "a receipt covers the only boot record of a run";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        store(log, 0, true, Base);
        log.open(OldDevice);
        store(log, 1, true, Base + 1000);
        const Drained first = drain(log);
        STORED_CHECK(first.values.size() == 2U, "the first two arrive");
        // Run 3: an undated reading, then the power goes before the clock does.
        log.open(OldDevice);
        store(log, 2, false, 5000);
        // Run 4: an undated reading, and the clock.
        log.open(OldDevice);
        store(log, 3, false, 7000);
        log.clock(Base + 100000, 100000);
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 1U && drained.values[0] == 3 && drained.times[0] == Base + 7000 &&
                         gapCount(drained, "clock") == 1U,
                     drained.values.size() << " rows, " << gapCount(drained, "clock") << " in a gap clock");
        ++checked;
    }
    {
        // A's log; B's start-over with each of its writes and erases failing once, then each of its reads.
        FlashModel base(6U);
        {
            NivaloReadingsLog log(base, randomBytes);
            log.open(OldDevice);
            for (long i = 0; i < 150; ++i) store(log, i, true, Base + i * 1000);
        }
        std::string oldStream;
        long ops = 0;
        long reads = 0;
        {
            FlashModel copy = base;
            NivaloReadingsLog probe(copy, randomBytes);
            probe.open(OldDevice);
            oldStream = probe.spool().stream;
            const long before = copy.ops;
            copy.failRead = [&](uint32_t, size_t) {
                ++reads;
                return false;
            };
            probe.startOver(NewDevice);
            copy.failRead = nullptr;
            ops = copy.ops - before;
        }
        static char body[3072];
        for (long k = 1; k <= ops + reads; ++k)
        {
            storedtest::context() = k <= ops ? "a start-over whose write or erase " + std::to_string(k) + " fails"
                                             : "a start-over whose read " + std::to_string(k - ops) + " fails";
            FlashModel flash = base;
            NivaloReadingsLog log(flash, randomBytes);
            log.open(OldDevice);
            long n = 0;
            if (k <= ops) flash.failAt = flash.ops + k;
            else
                flash.failRead = [&](uint32_t, size_t) { return ++n == k - ops; };
            const bool done = log.startOver(NewDevice);
            flash.failAt = -1;
            flash.failRead = nullptr;
            // Nothing of A is offered, sent or named as B's, whether the start-over stood or not.
            STORED_CHECK(!log.spool().exists || log.spool().stream != oldStream, "A's stream named (done " << done << ")");
            NivaloLogBatch batch;
            if (log.batch(body, sizeof(body), &batch))
                STORED_CHECK(std::string(body, batch.length).find(oldStream) == std::string::npos, "A's batch sent");
            STORED_CHECK(log.receipt(oldStream.c_str(), 1000U) == NIVALO_LOG_RECEIPT_IGNORED, "A's receipt counted");
            // A reading of B goes only into a stream of B's, or nowhere while the log is still A's.
            const NivaloLogCapture taken = store(log, 5000, true, Base + 5000000);
            STORED_CHECK(taken != NIVALO_LOG_STORED || (log.spool().exists && log.spool().stream != oldStream),
                         "B's reading stored in A's stream");
            STORED_CHECK(done || taken != NIVALO_LOG_STORED || !log.otherIdentity(), "stored while still A's");
            // The next start finishes it.
            NivaloReadingsLog next(flash, randomBytes);
            NivaloLogStatus status = next.open(NewDevice);
            if (status == NIVALO_LOG_READY && next.otherIdentity()) STORED_CHECK(next.startOver(NewDevice), "starts over");
            status = next.status();
            STORED_CHECK(status == NIVALO_LOG_READY || status == NIVALO_LOG_BLANK, "usable: " << (int)status);
            STORED_CHECK(store(next, 6000, true, Base + 6000000) == NIVALO_LOG_STORED, "stores for B");
            const Drained drained = drain(next);
            STORED_CHECK(next.spool().stream != oldStream && !drained.values.empty() && drained.values.back() == 6000 &&
                             drained.values.front() >= 5000,
                         "only B's readings: " << drained.values.size());
            ++checked;
        }
    }
    {
        storedtest::context() = "a start-over cut after its intent, then a sketch writes two sectors";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        store(log, 0, true, Base);
        // The intent written whole, then the cut.
        flash.cutBytes = 24;
        flash.cutWrite = [&](uint32_t, const uint8_t *data, size_t length) {
            return length == 24U && data[2] == 20U && data[3] == 3U;
        };
        bool cut = false;
        try
        {
            log.startOver(NewDevice);
        }
        catch (const FlashModel::Cut &)
        {
            cut = true;
        }
        flash.cutWrite = nullptr;
        STORED_CHECK(cut, "cut after the intent");
        const uint8_t data[] = {0x12, 0x34, 0x56};
        flash.scribble(2U * FlashModel::SectorBytes, data, sizeof(data));
        flash.scribble(3U * FlashModel::SectorBytes + 100U, data, sizeof(data));
        NivaloReadingsLog after(flash, randomBytes);
        const long before = flash.ops;
        STORED_CHECK(after.open(NewDevice) == NIVALO_LOG_NOT_OURS, "not ours");
        STORED_CHECK(flash.ops == before && flash.raw()[2U * FlashModel::SectorBytes] == 0x12U, "nothing erased");
        ++checked;
    }
    {
        // Run 1: undated readings and the clock; the next run builds the batch with the clock record's read failing.
        FlashModel base(8U);
        {
            NivaloReadingsLog log(base, randomBytes);
            log.open(OldDevice);
            for (long i = 1; i <= 3; ++i) store(log, i, false, 1000 * i);
            log.clock(Base + 100000, 100000);
        }
        // The clock record: type 4 in the first ring sector.
        uint32_t clockAt = 0U;
        const uint8_t *sector = base.raw() + 2U * FlashModel::SectorBytes;
        for (uint32_t offset = 32U; offset < FlashModel::SectorBytes && sector[offset] != 0xFFU;
             offset += (uint32_t)((sector[offset] | (sector[offset + 1U] << 8)) + 3U) & ~3U)
        {
            if (sector[offset + 2U] == 4U) clockAt = 2U * FlashModel::SectorBytes + offset;
        }
        storedtest::context() = "the clock record's read fails once while a batch is built";
        STORED_CHECK(clockAt != 0U, "a clock record");
        FlashModel flash = base;
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        bool failed = false;
        flash.failRead = [&](uint32_t address, size_t) {
            if (failed || address != clockAt) return false;
            failed = true;
            return true;
        };
        static char body[3072];
        NivaloLogBatch batch;
        const bool sent = log.batch(body, sizeof(body), &batch);
        STORED_CHECK(failed && !sent, "the batch waits");
        flash.failRead = nullptr;
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 3U && drained.gaps.empty() && drained.times[0] == Base + 1000,
                     drained.values.size() << " rows, " << drained.gaps.size() << " gaps");
        ++checked;
    }
    {
        storedtest::context() = "the control header's read fails once while a batch is sealed";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        for (long i = 0; i < 3; ++i) store(log, i, true, Base + i * 1000);
        bool failed = false;
        flash.failRead = [&](uint32_t address, size_t length) {
            if (failed || address != 0U || length != 32U) return false;
            failed = true;
            return true;
        };
        static char body[3072];
        NivaloLogBatch batch;
        const bool sent = log.batch(body, sizeof(body), &batch);
        flash.failRead = nullptr;
        STORED_CHECK(failed && !sent && log.status() == NIVALO_LOG_READY, "the batch waits, the log stays");
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 3U, drained.values.size() << " rows");
        ++checked;
    }

    // --- updates on trial (11.5): a version that goes back ------------------------------------------------------------
    {
        storedtest::context() = "a version on trial goes back with a batch on its way";
        FlashModel flash(8U);
        NivaloReadingsLog trial(flash, randomBytes);
        trial.open(OldDevice);
        for (long i = 0; i < 40; ++i) store(trial, i, true, Base + i * 1000);
        // The version on trial sends a batch and erases it at its receipt, then seals the next one.
        static char sent[3072];
        NivaloLogBatch first;
        STORED_CHECK(trial.batch(sent, sizeof(sent), &first) &&
                         trial.receipt(trial.spool().stream, first.n) == NIVALO_LOG_RECEIPT_ERASED,
                     "the first batch erased");
        NivaloLogBatch onTheWay;
        STORED_CHECK(trial.batch(sent, sizeof(sent), &onTheWay) && onTheWay.n == first.n + 1U, "the next on its way");
        const std::string body(sent, onTheWay.length);
        const NivaloLogSpool before = trial.spool();
        // The previous program starts on the same flash (format 1): where the version on trial left off, the same
        // batch byte for byte until a receipt covers it, every reading once, in order.
        NivaloReadingsLog previous(flash, randomBytes);
        STORED_CHECK(previous.open(OldDevice) == NIVALO_LOG_READY && !previous.otherIdentity(), "reads on");
        STORED_CHECK(previous.spool().exists && std::string(previous.spool().stream) == before.stream &&
                         previous.spool().erased == before.erased && previous.spool().total == before.total,
                     "the same stream, erased number and total");
        static char again[3072];
        NivaloLogBatch batch;
        STORED_CHECK(previous.batch(again, sizeof(again), &batch) && batch.n == onTheWay.n &&
                         batch.total == onTheWay.total && std::string(again, batch.length) == body,
                     "the same batch");
        const Drained drained = drain(previous);
        bool inOrder = drained.gaps.empty() && drained.values.size() == 40U - first.total;
        for (size_t i = 0U; inOrder && i < drained.values.size(); ++i)
            inOrder = drained.values[i] == (long)(first.total + i);
        STORED_CHECK(inOrder, drained.values.size() << " readings after the first batch's " << first.total);
        ++checked;
    }

    // --- what the third review found ---------------------------------------------------------------------------------
    {
        storedtest::context() = "an offer that began before the spool's first open";
        FlashModel flash(8U);
        NivaloSpool spool;
        spool.useFlash(&flash);
        const uint32_t before = spool.generation();
        spool.begin(OldDevice, nullptr, nullptr);
        STORED_CHECK(spool.offered(), "store offered");
        const double value = 21.5;
        STORED_CHECK(!spool.offerAs(before, "temp", &value, nullptr, "C", true, Base, 1000), "refused, not taken");
        spool.service(true, Base + 2000, 2000);
        STORED_CHECK(!spool.pending(), "nothing stored");
        STORED_CHECK(spool.offer("temp", &value, nullptr, "C", true, Base + 3000, 3000), "the next offer is taken");
        spool.service(true, Base + 4000, 4000);
        STORED_CHECK(spool.pending(), "and stored");
        ++checked;
    }

    // --- the queue in front of the flash (nivalo-esp32#184) -----------------------------------------------------------
    {
        storedtest::context() = "the service held for a minute, five names once a minute: every reading kept";
        static const char *const Names[] = {"temperature", "humidity", "pressure", "battery", "signal"};
        static const char *const Units[] = {"C", "%", "hPa", "V", "dBm"};
        FlashModel flash(8U);
        {
            NivaloSpool spool;
            spool.useFlash(&flash);
            spool.begin(OldDevice, nullptr, nullptr);
            STORED_CHECK(spool.offered(), "store offered");
            spool.service(true, Base, 0);
            // A name lookup or a handshake that gets no answer holds the service task: nothing takes from the queue
            // while the sketch reads its five values at the start of a minute and again a minute later.
            for (long minute = 0; minute < 2; ++minute)
                for (long i = 0; i < 5; ++i)
                {
                    const double value = (double)(minute * 10 + i);
                    const int64_t at = 1000 + minute * 60000 + i;
                    STORED_CHECK(spool.offer(Names[i], &value, nullptr, Units[i], true, Base + at, at),
                                 Names[i] << " refused in minute " << minute);
                }
            spool.service(true, Base + 62000, 62000);
            spool.settle(true, Base + 62000, 62000);
        }
        // The next start reads them all from the flash, each once, with its own time.
        NivaloReadingsLog log(flash, randomBytes);
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "the log opens");
        const Drained drained = drain(log);
        bool all = drained.gaps.empty() && drained.values.size() == 10U && drained.times.size() == 10U;
        for (size_t k = 0U; all && k < 10U; ++k)
            all = drained.values[k] == (long)((k / 5U) * 10U + k % 5U) &&
                  drained.times[k] == Base + 1000 + (int64_t)(k / 5U) * 60000 + (int64_t)(k % 5U);
        STORED_CHECK(all, drained.values.size() << " readings, " << drained.gaps.size() << " gaps");
        ++checked;
    }
    {
        storedtest::context() = "readings queued for an earlier identity aren't written for the next";
        FlashModel flash(8U);
        {
            NivaloSpool spool;
            spool.useFlash(&flash);
            spool.begin(OldDevice, nullptr, nullptr);
            spool.service(true, Base, 0);
            for (long i = 0; i < 3; ++i)
            {
                const double value = (double)i;
                STORED_CHECK(spool.offer("old", &value, nullptr, "C", true, Base + 1000 + i * 60000, 1000 + i * 60000),
                             "offered for the old identity");
            }
            // A claim: the board is another device before the service took them.
            spool.begin(NewDevice, nullptr, nullptr);
            STORED_CHECK(spool.offered(), "store offered for the new identity");
            const double value = 7.0;
            STORED_CHECK(spool.offer("new", &value, nullptr, "C", true, Base + 200000, 200000), "offered");
            spool.service(true, Base + 201000, 201000);
            spool.settle(true, Base + 201000, 201000);
        }
        NivaloReadingsLog log(flash, randomBytes);
        STORED_CHECK(log.open(NewDevice) == NIVALO_LOG_READY && !log.otherIdentity(), "the new identity's log");
        const Drained drained = drain(log);
        STORED_CHECK(drained.gaps.empty() && drained.values.size() == 1U && drained.values[0] == 7L,
                     drained.values.size() << " readings for the new identity");
        ++checked;
    }
    {
        storedtest::context() = "a reading the log refuses (a read fails as the log starts): said as lost, not held";
        FlashModel flash(8U);
        std::vector<std::string> said;
        {
            NivaloSpool spool;
            spool.useFlash(&flash);
            spool.begin(OldDevice, [](void *context, const char *line) {
                static_cast<std::vector<std::string> *>(context)->push_back(line);
            }, &said);
            STORED_CHECK(spool.offered(), "store offered");
            spool.service(true, Base, 0);
            said.clear();
            const double first = 1.0;
            STORED_CHECK(spool.offer("temp", &first, nullptr, "C", true, Base + 1000, 1000), "the first offer");
            bool failed = false;
            flash.failRead = [&](uint32_t, size_t) {
                if (failed) return false;
                failed = true;
                return true;
            };
            spool.service(true, Base + 2000, 2000);
            flash.failRead = nullptr;
            STORED_CHECK(failed, "no read failed");
            STORED_CHECK(said.size() == 1U && said[0] == "readings: 1 taken offline couldn't be kept so far",
                         said.size() << " lines: " << (said.empty() ? std::string() : said[0]));
            // A second loss in the next pass: another line (the console drops one equal to the line before).
            const double lost = 1.5;
            STORED_CHECK(spool.offer("pressure", &lost, nullptr, "hPa", true, Base + 2500, 2500), "the lost offer");
            failed = false;
            flash.failRead = [&](uint32_t, size_t) {
                if (failed) return false;
                failed = true;
                return true;
            };
            spool.service(true, Base + 2600, 2600);
            flash.failRead = nullptr;
            STORED_CHECK(said.size() == 2U && said[1] == "readings: 2 taken offline couldn't be kept so far",
                         said.size() << " lines: " << (said.size() < 2U ? std::string() : said[1]));
            const double second = 2.0;
            // Another name: the same one is thinned for a while.
            STORED_CHECK(spool.offer("humidity", &second, nullptr, "%", true, Base + 3000, 3000), "the second offer");
            spool.service(true, Base + 4000, 4000);
            spool.settle(true, Base + 4000, 4000);
        }
        NivaloReadingsLog log(flash, randomBytes);
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_READY, "the log opens");
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 1U && drained.values[0] == 2L,
                     drained.values.size() << " readings, " << drained.gaps.size() << " gaps");
        ++checked;
    }
    {
        storedtest::context() = "a read fails while the earlier identity's control sector is wiped at a start";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        for (long i = 0; i < 5; ++i) store(log, i, true, Base + i * 1000);
        uint8_t oldLogId[8];
        memcpy(oldLogId, flash.raw() + 8, 8);
        // The new log's checkpoint stands; the cut comes before the wipe's intent is written.
        flash.cutWritesNothing = true;
        flash.cutWrite = [&](uint32_t, const uint8_t *data, size_t length) {
            return length == 16U && data[2] == 20U && data[3] == 4U;
        };
        bool cut = false;
        try
        {
            log.startOver(NewDevice);
        }
        catch (const FlashModel::Cut &)
        {
            cut = true;
        }
        flash.cutWrite = nullptr;
        flash.cutWritesNothing = false;
        STORED_CHECK(cut && memcmp(flash.raw() + 8, oldLogId, 8) == 0, "cut with the old control sector left");
        // The next start: the current control header's fourth read (the wipe's guard) fails once.
        int reads = 0;
        flash.failRead = [&](uint32_t address, size_t length) {
            return address == FlashModel::SectorBytes && length == 32U && ++reads == 4;
        };
        NivaloReadingsLog next(flash, randomBytes);
        const NivaloLogStatus status = next.open(NewDevice);
        flash.failRead = nullptr;
        STORED_CHECK(reads >= 4 && status != NIVALO_LOG_READY, "not ready before the wipe: " << (int)status);
        NivaloReadingsLog later(flash, randomBytes);
        STORED_CHECK(later.open(NewDevice) == NIVALO_LOG_READY && memcmp(flash.raw() + 8, oldLogId, 8) != 0,
                     "the start after it wipes it");
        ++checked;
    }
    {
        storedtest::context() = "the head's header can't be read once while a reading is stored";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        log.open(OldDevice);
        for (long i = 0; i < 3; ++i) store(log, i, true, Base + i * 1000);
        bool failed = false;
        flash.failRead = [&](uint32_t address, size_t length) {
            if (failed || address != 2U * FlashModel::SectorBytes || length != 32U) return false;
            failed = true;
            return true;
        };
        store(log, 3, true, Base + 3000);
        flash.failRead = nullptr;
        STORED_CHECK(failed && log.status() == NIVALO_LOG_READY, "the log stays");
        STORED_CHECK(store(log, 4, true, Base + 4000) == NIVALO_LOG_STORED, "the next reading is stored");
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() + gapCount(drained, "storage") == 5U && drained.values.size() >= 4U,
                     drained.values.size() << " rows");
        ++checked;
    }
    {
        storedtest::context() = "the first header's read-back fails once";
        FlashModel flash(8U);
        NivaloReadingsLog log(flash, randomBytes);
        STORED_CHECK(log.open(OldDevice) == NIVALO_LOG_BLANK, "blank");
        bool failed = false;
        flash.failRead = [&](uint32_t address, size_t length) {
            if (failed || address != 0U || length != 32U) return false;
            failed = true;
            return true;
        };
        store(log, 0, true, Base);
        flash.failRead = nullptr;
        STORED_CHECK(failed, "the read-back failed");
        STORED_CHECK(store(log, 1, true, Base + 1000) == NIVALO_LOG_STORED, "the next reading starts the log");
        const Drained drained = drain(log);
        STORED_CHECK(drained.values.size() == 1U && drained.values[0] == 1, drained.values.size() << " rows");
        ++checked;
    }

    // --- the largest poll fits the poll's buffer (a stored stream puts spool in every poll, beside the settings; a
    // sleep adds backBy) ------------------------------------------------------------------------------------------
    {
        storedtest::context() = "the largest poll";
        // Settings at their largest (section 20.3): cat and rev 2147483647, values of 1,024 bytes (16 settings with
        // 24-byte names), and a refusal of the largest revision naming all 16.
        struct LargestSettings : public NivaloPollSettings
        {
            bool writePollSettings(NivaloJsonWriter &writer) const override
            {
                std::string values = "{";
                std::string why = "{";
                for (int i = 0; i < 16; i++)
                {
                    char name[25];
                    snprintf(name, sizeof(name), "s%023d", i);
                    values += std::string(i == 0 ? "" : ",") + "\"" + name + "\":\"" + std::string(i < 15 ? 34U : 33U, 'x') + "\"";
                    why += std::string(i == 0 ? "" : ",") + "\"" + name + "\":\"storage\"";
                }
                values += "}";
                why += "}";
                const std::string text = "{\"cat\":2147483647,\"rev\":2147483647,\"values\":" + values +
                                         ",\"refused\":{\"rev\":2147483647,\"why\":" + why + "}}";
                writer.raw(text.c_str(), text.size());
                return values.size() == 1024U && !writer.failed();
            }
        } settings;
        NivaloPoll poll;
        poll.q = 4294967295U;
        poll.settings = &settings;
        poll.hasSpool = true;
        memcpy(poll.spoolStream, "77777777-7777-4777-8777-777777777777", 37U);
        poll.spoolErased = 4294967295U;
        poll.spoolTotal = 9007199254740991ULL;
        // 2099-12-31T23:59:59.999Z.
        poll.backByMs = 4102444799999LL;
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
