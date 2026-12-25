// Readings that survive an outage on the device (NivaloSpool.h).
#include "NivaloSpool.h"

#include <stdio.h>
#include <string.h>

#include <new>

#include "NivaloWire.h"

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_timer.h>
#endif

// --- the partition ----------------------------------------------------------------------------------------------

namespace
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
// The partition named spiffs, raw: an encrypted one isn't used (its reads and writes go through the flash's
// encryption, not as NOR bytes).
class PartitionFlash : public NivaloLogFlash
{
public:
    bool find()
    {
        _partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
        return _partition != nullptr && !_partition->encrypted && _partition->size >= 4U * SectorBytes;
    }
    uint32_t sectors() const override { return _partition != nullptr ? _partition->size / SectorBytes : 0U; }
    bool read(uint32_t address, void *data, size_t length) override
    {
        return _partition != nullptr && esp_partition_read(_partition, address, data, length) == ESP_OK;
    }
    bool write(uint32_t address, const void *data, size_t length) override
    {
        return _partition != nullptr && esp_partition_write(_partition, address, data, length) == ESP_OK;
    }
    bool erase(uint32_t sector) override
    {
        return _partition != nullptr &&
               esp_partition_erase_range(_partition, sector * SectorBytes, SectorBytes) == ESP_OK;
    }

private:
    const esp_partition_t *_partition = nullptr;
};

void randomBytes(uint8_t *data, size_t length) { esp_fill_random(data, length); }
#else
// The virtual board and the host keep no readings in flash.
class PartitionFlash : public NivaloLogFlash
{
public:
    bool find() { return false; }
    uint32_t sectors() const override { return 0U; }
    bool read(uint32_t, void *, size_t) override { return false; }
    bool write(uint32_t, const void *, size_t) override { return false; }
    bool erase(uint32_t) override { return false; }
};

void randomBytes(uint8_t *data, size_t length) { memset(data, 0x5A, length); }
#endif

void copyDeviceId(char (&to)[37], const char *from)
{
    memcpy(to, from, sizeof(to) - 1U);
    to[sizeof(to) - 1U] = '\0';
}

uint32_t nameHash(const char *name)
{
    uint32_t hash = 2166136261U;
    for (const char *c = name; *c != '\0'; ++c) hash = (hash ^ (uint8_t)*c) * 16777619U;
    return hash == 0U ? 1U : hash;
}

// The spool that has begun (the device's): a claim starts its own log over.
NivaloSpool *activeSpool = nullptr;

// A new identity's log, from the claim (NivaloDeviceStore::initializeIdentity()): opened for the new identity, it is
// of another one, and starts over. A partition that isn't ours, or no partition, is left as it is.
bool startOverForClaim(const char *deviceId)
{
    if (activeSpool != nullptr) return activeSpool->startOverFor(deviceId);
    PartitionFlash flash;
    if (!flash.find()) return true;
    NivaloReadingsLog *log = new (std::nothrow) NivaloReadingsLog(flash, randomBytes);
    if (log == nullptr) return true;
    const NivaloLogStatus status = log->open(deviceId);
    if (status == NIVALO_LOG_READY && log->otherIdentity()) (void)log->startOver(deviceId);
    delete log;
    // A start-over that couldn't finish is done at the next start (NivaloSpool::begin()); the claim goes on.
    return true;
}

struct StartOverHook
{
    StartOverHook() { nivaloStartOverReadings = &startOverForClaim; }
};
StartOverHook startOverHook;
} // namespace

// --- the spool --------------------------------------------------------------------------------------------------

void NivaloSpool::begin(const char *deviceId, Say say, void *context)
{
    if (deviceId == nullptr || !nivaloIsUuid(deviceId)) return;
    if (_begun && strcmp(deviceId, _deviceId) == 0) return;
    _say = say;
    _sayContext = context;
    // Another identity: nothing queued before is written for it (offer() tags each reading with the generation).
    _usable.store(false, std::memory_order_release);
    _generation.fetch_add(1U, std::memory_order_acq_rel);
    _schedule.stop();
    _deviceId[0] = '\0';
    if (_log == nullptr)
    {
        NivaloLogFlash *flash = _testFlash;
        if (flash == nullptr)
        {
            PartitionFlash *partition = new (std::nothrow) PartitionFlash();
            if (partition == nullptr) return;
            if (!partition->find())
            {
                delete partition;
                return;
            }
            _flash = partition;
            flash = partition;
        }
        _log = new (std::nothrow) NivaloReadingsLog(*flash, randomBytes);
        if (_log == nullptr) return;
    }
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    const int64_t startedUs = esp_timer_get_time();
#endif
    NivaloLogStatus status = _log->open(deviceId);
    bool startOverFailed = false;
    if (status == NIVALO_LOG_READY && _log->otherIdentity())
    {
        // A claim or reset a restart cut short: nothing of the earlier identity is ever sent.
        startOverFailed = !_log->startOver(deviceId);
        status = startOverFailed ? NIVALO_LOG_UNUSABLE : _log->status();
    }
    if (status == NIVALO_LOG_NOT_OURS && say != nullptr)
        say(context, "readings: the partition 'spiffs' holds other data (the sketch's files?), so readings taken "
                     "while offline aren't kept");
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    if ((status == NIVALO_LOG_BLANK || status == NIVALO_LOG_READY) && say != nullptr)
    {
        // What every start pays for the check of the partition (a sleeping board at every wake).
        char line[96];
        snprintf(line, sizeof(line), "readings: kept in flash while offline (%lu waiting); partition checked in %lu ms",
                 (unsigned long)_log->liveReadings(), (unsigned long)((esp_timer_get_time() - startedUs) / 1000LL));
        say(context, line);
    }
#endif
    _usable.store(status == NIVALO_LOG_BLANK || status == NIVALO_LOG_READY, std::memory_order_release);
    // The log is this identity's once its owner is: a start-over or a repair that failed is tried again at the next
    // begin() (the device's start).
    if (!startOverFailed && status != NIVALO_LOG_UNUSABLE) copyDeviceId(_deviceId, deviceId);
    _begun = true;
    activeSpool = this;
}

NivaloSpool::~NivaloSpool()
{
    if (activeSpool == this) activeSpool = nullptr;
    delete _log;
    delete _flash;
    delete[] _body;
}

bool NivaloSpool::startOverFor(const char *deviceId)
{
    if (_log == nullptr || deviceId == nullptr || !nivaloIsUuid(deviceId)) return true;
    _usable.store(false, std::memory_order_release);
    _generation.fetch_add(1U, std::memory_order_acq_rel);
    _schedule.stop();
    _deviceId[0] = '\0';
    const NivaloLogStatus status = _log->status();
    const bool done = (status == NIVALO_LOG_READY || status == NIVALO_LOG_BLANK) && _log->startOver(deviceId);
    const NivaloLogStatus after = _log->status();
    _usable.store(done && (after == NIVALO_LOG_BLANK || after == NIVALO_LOG_READY), std::memory_order_release);
    // deviceId's only once the start-over stood; else the next begin() (the device's start) tries it again.
    if (done) copyDeviceId(_deviceId, deviceId);
    // A start-over that couldn't finish is done at the next start (begin()); the claim goes on.
    return true;
}

bool NivaloSpool::thinned(const char *name, int64_t monotonicMs)
{
    const uint32_t seconds = keepSeconds();
    const uint32_t hash = nameHash(name);
    Kept *slot = nullptr;
    Kept *oldest = &_kept[0];
    for (Kept &each : _kept)
    {
        if (each.used && each.hash == hash) slot = &each;
        if (!each.used || each.atMs < oldest->atMs) oldest = &each;
    }
    if (slot != nullptr && monotonicMs - slot->atMs < (int64_t)seconds * 1000) return true;
    if (slot == nullptr) slot = oldest;
    slot->used = true;
    slot->hash = hash;
    slot->atMs = monotonicMs;
    return false;
}

bool NivaloSpool::offerAs(uint32_t generation, const char *name, const double *value, const char *raw,
                          const char *unit, bool clockValid, int64_t utcMs, int64_t monotonicMs)
{
    if (!offered() || name == nullptr) return false;
    // generation was read before offered() (offer()): read again once the spool is seen usable, so an identity
    // that changed in between, or began first, is never this reading's. A change after this makes service() drop
    // it.
    if (_generation.load(std::memory_order_acquire) != generation) return false;
    const size_t nameLength = strlen(name);
    const size_t unitLength = unit != nullptr ? strlen(unit) : 0U;
    char decimal[32];
    const char *text = raw;
    size_t textLength = 0U;
    if (value != nullptr)
    {
        if (!nivaloFormatDecimal(*value, decimal, sizeof(decimal))) return false;
        text = decimal;
        textLength = strlen(decimal);
    }
    else
    {
        if (raw == nullptr) return false;
        textLength = strlen(raw);
        // A raw text longer than the queue takes isn't kept while offline: the sketch is told.
        if (textLength > QueueTextBytes) return false;
    }
    if (nameLength == 0U || nameLength > 64U || unitLength > 32U) return false;
    // Room first, at the reading's real length, so a full queue doesn't use up the name's thinning.
    const size_t length = sizeof(QueuedHeader) + nameLength + unitLength + textLength;
    uint8_t *record = _queue.reserve(length);
    if (record == nullptr) return false;
    if (thinned(name, monotonicMs)) return false;
    QueuedHeader header;
    header.generation = generation;
    header.dated = clockValid ? 1U : 0U;
    header.atMs = clockValid ? utcMs : monotonicMs;
    header.raw = value == nullptr ? 1U : 0U;
    header.nameLength = (uint8_t)nameLength;
    header.unitLength = (uint8_t)unitLength;
    header.textLength = (uint16_t)textLength;
    memcpy(record, &header, sizeof(header));
    memcpy(record + sizeof(header), name, nameLength);
    if (unitLength > 0U) memcpy(record + sizeof(header) + nameLength, unit, unitLength);
    memcpy(record + sizeof(header) + nameLength + unitLength, text, textLength);
    (void)_queue.commit(length);
    return true;
}

void NivaloSpool::service(bool clockValid, int64_t utcMs, int64_t monotonicMs)
{
    if (_log == nullptr || !_begun) return;
    // Every pass while the clock is valid: a reading taken after it stops being valid is dated by the last one.
    if (clockValid) _log->clock(utcMs, monotonicMs);
    const uint32_t generation = _generation.load(std::memory_order_acquire);
    // At most what the queue held when this began: a sketch that queues as fast as this frees can't hold the pass.
    const uint32_t end = _queue.postedCount();
    size_t length = 0U;
    uint32_t refused = 0U;
    for (const uint8_t *record = _queue.front(&length); record != nullptr && _queue.takenCount() != end;
         record = _queue.front(&length))
    {
        QueuedHeader header;
        memcpy(&header, record, sizeof(header));
        // Queued for an earlier identity: never written for this one.
        if (length == sizeof(header) + header.nameLength + header.unitLength + header.textLength &&
            header.generation == generation)
        {
            char name[65];
            char unit[33];
            memcpy(name, record + sizeof(header), header.nameLength);
            name[header.nameLength] = '\0';
            memcpy(unit, record + sizeof(header) + header.nameLength, header.unitLength);
            unit[header.unitLength] = '\0';
            NivaloLogReading reading;
            reading.dated = header.dated != 0U;
            reading.atMs = header.atMs;
            reading.name = name;
            reading.unit = header.unitLength > 0U ? unit : nullptr;
            reading.text = reinterpret_cast<const char *>(record + sizeof(header) + header.nameLength + header.unitLength);
            reading.textLength = header.textLength;
            reading.raw = header.raw != 0U;
            // Neither stored nor counted in the log (a read of the flash failed, say): lost, and said below. It
            // isn't kept first, where a refusal that never ends would hold every reading behind it.
            if (_log->capture(reading, monotonicMs) == NIVALO_LOG_REFUSED) refused++;
        }
        _queue.pop();
    }
    if (refused > 0U)
    {
        // The total since the start: the console drops a line equal to the one before.
        _refusedTotal += refused;
        if (_say != nullptr)
        {
            char line[80];
            snprintf(line, sizeof(line), "readings: %lu taken offline couldn't be kept so far",
                     (unsigned long)_refusedTotal);
            _say(_sayContext, line);
        }
    }
    _log->maintain(monotonicMs);
    const NivaloLogStatus status = _log->status();
    if (status != NIVALO_LOG_BLANK && status != NIVALO_LOG_READY) _usable.store(false, std::memory_order_release);
}

void NivaloSpool::settle(bool clockValid, int64_t utcMs, int64_t monotonicMs)
{
    // service() takes the whole queue as it is now.
    service(clockValid, utcMs, monotonicMs);
    if (_log != nullptr && _begun) _log->settle(monotonicMs);
}

bool NivaloSpool::store(const char *name, const double *value, const char *raw, const char *unit, int64_t atUtcMs,
                        int64_t monotonicMs)
{
    if (_log == nullptr || !_begun || !offered() || name == nullptr) return false;
    char text[32];
    NivaloLogReading reading;
    reading.dated = true;
    reading.atMs = atUtcMs;
    reading.name = name;
    reading.unit = unit != nullptr && unit[0] != '\0' ? unit : nullptr;
    if (value != nullptr)
    {
        if (!nivaloFormatDecimal(*value, text, sizeof(text))) return false;
        reading.text = text;
        reading.textLength = strlen(text);
    }
    else
    {
        if (raw == nullptr) return false;
        reading.text = raw;
        reading.textLength = strlen(raw);
        reading.raw = true;
    }
    return _log->capture(reading, monotonicMs) != NIVALO_LOG_REFUSED;
}

bool NivaloSpool::pending() const { return _log != nullptr && _log->pending(); }

bool NivaloSpool::batch(NivaloLogBatch *out, int64_t latestMs)
{
    // Nothing waiting: no buffer and no scan of the flash.
    if (!pending())
    {
        release();
        return false;
    }
    if (_body == nullptr) _body = new (std::nothrow) char[BodyCapacity];
    return _body != nullptr && _log->batch(_body, BodyCapacity, out, latestMs);
}

NivaloLogReceipt NivaloSpool::receipt(const char *stream, uint32_t through)
{
    if (_log == nullptr) return NIVALO_LOG_RECEIPT_IGNORED;
    const NivaloLogReceipt result = _log->receipt(stream, through);
    if (!_log->pending()) release();
    return result;
}

void NivaloSpool::release()
{
    delete[] _body;
    _body = nullptr;
}
