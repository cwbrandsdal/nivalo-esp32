// The readings log in flash, format 1 (NivaloReadingsLog.h has the format).
#include "NivaloReadingsLog.h"

#include <string.h>

#include <new>

#include "NivaloJournal.h"
#include "NivaloKeptClock.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"

namespace
{
const uint8_t Magic[4] = {'N', 'V', 'R', 'D'};
const uint8_t Format = 1U;
const uint8_t KindControl = 1U;
const uint8_t KindRing = 2U;
const uint32_t HeaderBytes = 32U;
const uint32_t Sector = NivaloLogFlash::SectorBytes;

enum RecordType : uint8_t
{
    REC_READING = 1,
    REC_GAP = 2,
    REC_BOOT = 3,
    REC_CLOCK = 4,
    REC_STREAM = 16,
    REC_CHECKPOINT = 17,
    REC_SEAL = 18,
    REC_OPEN_GAP = 19,
    REC_INTENT = 20,
    REC_DONE = 21
};

const uint8_t ReadingDated = 1U;
const uint8_t ReadingRaw = 2U;
const uint8_t GapFrom = 1U;
const uint8_t GapTo = 2U;

// The swap intent's own place, the last 16 bytes of a control sector: no other record is ever written there. The room
// the head keeps for a boot's clock record, and the boot record.
const uint32_t SwapSlot = NivaloLogFlash::SectorBytes - 16U;
const size_t ClockRecordBytes = 24U;
const size_t BootRecordBytes = 12U;
const int64_t ClockRetryMs = 1000;
const size_t RecordOverhead = 8U;
const size_t MaxPayload = 10U + 64U + 32U + 512U;
const size_t MaxRecord = RecordOverhead + MaxPayload;
const uint32_t MaxRows = 24U;
const int64_t GapPersistMs = 60000;
const uint64_t MaxMs48 = 0xFFFFFFFFFFFFULL;

size_t align4(size_t value) { return (value + 3U) & ~(size_t)3U; }

void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
void put48(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 6; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
void put64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t *p)
{
    uint32_t v = 0U;
    for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
uint64_t get48(const uint8_t *p)
{
    uint64_t v = 0U;
    for (int i = 5; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
uint64_t get64(const uint8_t *p)
{
    uint64_t v = 0U;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

bool allFF(const uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i)
    {
        if (data[i] != 0xFFU) return false;
    }
    return true;
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// A canonical UUID's 16 bytes, in text order.
bool uuidBytes(const char *text, uint8_t out[16])
{
    if (text == nullptr || !nivaloIsUuid(text)) return false;
    size_t k = 0U;
    for (size_t i = 0U; text[i] != '\0' && k < 16U; ++i)
    {
        if (text[i] == '-') continue;
        const int high = hexValue(text[i]);
        const int low = hexValue(text[i + 1U]);
        if (high < 0 || low < 0) return false;
        out[k++] = (uint8_t)((high << 4) | low);
        ++i;
    }
    return k == 16U;
}

void uuidText(const uint8_t bytes[16], char out[37])
{
    static const char Hex[] = "0123456789abcdef";
    size_t o = 0U;
    for (size_t i = 0U; i < 16U; ++i)
    {
        if (i == 4U || i == 6U || i == 8U || i == 10U) out[o++] = '-';
        out[o++] = Hex[bytes[i] >> 4];
        out[o++] = Hex[bytes[i] & 0x0FU];
    }
    out[o] = '\0';
}

// Copies a device ID (at most 36 characters) with its NUL.
void copyId(char (&to)[37], const char *from)
{
    size_t length = 0U;
    while (from != nullptr && length < 36U && from[length] != '\0') ++length;
    if (length > 0U) memcpy(to, from, length);
    to[length] = '\0';
}

bool zero16(const uint8_t bytes[16])
{
    for (size_t i = 0U; i < 16U; ++i)
    {
        if (bytes[i] != 0U) return false;
    }
    return true;
}

// The bytes of the largest envelope around a stored batch (milliseconds in sentAt, the largest session): the room
// the body has within the 3072 bytes of a message (19.2 step 4).
size_t largestEnvelopeBytes()
{
    static size_t cached = 0U;
    if (cached != 0U) return cached;
    static const char DeviceId[] = "00000000-0000-4000-8000-000000000001";
    static const char MessageId[] = "00000000-0000-4000-8000-000000000002";
    NivaloEpoch session;
    session.boot = 4294967295U;
    session.connection = 4294967295U;
    NivaloEnvelopeExtras extras;
    extras.session = &session;
    char empty[320];
    const size_t length = nivaloBuildEnvelope(DeviceId, MessageId, 4102444799999LL, nullptr, nullptr, "{}", 2U, empty,
                                              sizeof(empty), &extras);
    cached = length > 2U ? length - 2U : NivaloV11::MaxUplinkBytes;
    return cached;
}

size_t bodyLimit() { return NivaloV11::MaxUplinkBytes - largestEnvelopeBytes(); }

// A time as a stored batch writes it: whole seconds without a fraction, else with three digits (4.1 allows both).
bool formatTime(int64_t ms, char *output, size_t capacity)
{
    if (!nivaloFormatUtc(ms, output, capacity)) return false;
    const size_t length = strlen(output);
    if (length >= 5U && strcmp(output + length - 5U, ".000Z") == 0)
    {
        output[length - 5U] = 'Z';
        output[length - 4U] = '\0';
    }
    return true;
}

bool formattable(int64_t ms)
{
    char text[NivaloV11::UtcCapacity];
    return formatTime(ms, text, sizeof(text));
}

// A time a kept clock may have put ahead of the board's valid clock (at most NivaloKeptClock::MostOffMs, 19.2 step 2):
// a new batch waits for the clock to get there. A time further ahead can't come from a kept clock and goes as before
// (the server counts it), so nothing waits longer than that.
bool waitsForClock(int64_t ms, int64_t latestMs)
{
    return ms > latestMs && (uint64_t)ms - (uint64_t)latestMs <= (uint64_t)NivaloKeptClock::MostOffMs;
}
} // namespace

const char *nivaloLogWhyName(uint8_t why)
{
    switch (why)
    {
    case NIVALO_LOG_WHY_FULL: return "full";
    case NIVALO_LOG_WHY_CLOCK: return "clock";
    case NIVALO_LOG_WHY_STORAGE: return "storage";
    case NIVALO_LOG_WHY_SIZE: return "size";
    default: return "storage";
    }
}

NivaloReadingsLog::NivaloReadingsLog(NivaloLogFlash &flash, Random random) : _flash(flash), _random(random) {}

// --- flash access -----------------------------------------------------------------------------------------------

// Every read of the flash: a failure is remembered (open() then writes nothing, batch() sends nothing).
bool NivaloReadingsLog::readFlash(uint32_t address, void *data, size_t length)
{
    if (_flash.read(address, data, length)) return true;
    _readFailed = true;
    return false;
}

// Every Entry: an allocation that fails is remembered (batch() sends and seals nothing then). failAllocation() makes
// one fail, for tests.
NivaloReadingsLog::Entry *NivaloReadingsLog::newEntry()
{
    if (_failAllocation > 0U && --_failAllocation == 0U)
    {
        _short = true;
        return nullptr;
    }
    Entry *entry = new (std::nothrow) Entry();
    if (entry == nullptr) _short = true;
    return entry;
}

bool NivaloReadingsLog::readHeader(uint32_t sector, uint8_t header[32])
{
    return readFlash(sectorAddress(sector), header, HeaderBytes);
}

bool NivaloReadingsLog::sectorBlank(uint32_t sector, uint32_t from) { return blankUpTo(sector, from, Sector); }

bool NivaloReadingsLog::blankUpTo(uint32_t sector, uint32_t from, uint32_t until)
{
    uint8_t chunk[256];
    for (uint32_t offset = from; offset < until;)
    {
        const uint32_t take = until - offset < sizeof(chunk) ? until - offset : (uint32_t)sizeof(chunk);
        if (!readFlash(sectorAddress(sector) + offset, chunk, take)) return false;
        if (!allFF(chunk, take)) return false;
        offset += take;
    }
    return true;
}

namespace
{
bool headerChecks(const uint8_t h[32]) { return memcmp(h, Magic, 4) == 0 && get32(h + 28) == nivaloCrc32(h, 28U); }

void buildHeader(uint8_t h[32], uint8_t kind, const uint8_t logId[8], uint32_t seq, uint32_t before, uint32_t boot)
{
    memcpy(h, Magic, 4);
    h[4] = Format;
    h[5] = kind;
    h[6] = 0xFFU;
    h[7] = 0xFFU;
    memcpy(h + 8, logId, 8);
    put32(h + 16, seq);
    put32(h + 20, before);
    put32(h + 24, boot);
    put32(h + 28, nivaloCrc32(h, 28U));
}

// The first four bytes keep every bit set that is set in the magic: a magic complete or unfinished.
bool magicSoFar(const uint8_t h[4])
{
    for (int i = 0; i < 4; ++i)
    {
        if ((h[i] & Magic[i]) != Magic[i]) return false;
    }
    return true;
}

// What a cut can leave of a first header: the magic complete (then anything in the rest of the 32 bytes), or the
// magic unfinished with the rest of the 32 bytes blank.
bool tornStart(const uint8_t h[32]) { return memcmp(h, Magic, 4) == 0 || (magicSoFar(h) && allFF(h + 4, 28U)); }
} // namespace

// Magic first and alone, then the rest: a cut in between leaves a sector that says it was ours. Before each of the
// two writes the control sector is checked (when there is one), and before the second the magic is read back: a
// sketch that formats the partition in between is noticed.
bool NivaloReadingsLog::putHeader(uint32_t sector, const uint8_t h[32], bool controlExists)
{
    if (controlExists && !guard(-1)) return false;
    if (!_flash.write(sectorAddress(sector), h, 4U)) return false;
    uint8_t back[32];
    // Read back: a read that fails ends this step; bytes that differ make the partition the sketch's.
    if (!readHeader(sector, back)) return false;
    if (memcmp(back, h, 4) != 0 || !allFF(back + 4, 28U))
    {
        _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    if (controlExists && !guard(-1)) return false;
    return _flash.write(sectorAddress(sector) + 4U, h + 4, 28U);
}

bool NivaloReadingsLog::writeHeader(uint32_t sector, uint8_t kind, uint32_t seq, uint32_t before, uint32_t boot)
{
    uint8_t h[32];
    buildHeader(h, kind, _logId, seq, before, boot);
    if (!putHeader(sector, h, true)) return false;
    if (kind == KindRing) memcpy(_headHeader, h, sizeof(h));
    return true;
}

// The partition is still ours where it matters: the present control header is unchanged, and target (a sector about
// to be erased, or -1) holds nothing but blank, a header of ours, or what the last intent explains.
// A read that fails refuses this step only (the status stays): only a header that reads and differs makes the
// partition the sketch's.
bool NivaloReadingsLog::guard(int target)
{
    uint8_t h[32];
    if (!readHeader(_control, h)) return false;
    if (memcmp(h, _controlHeader, sizeof(h)) != 0)
    {
        _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    if (target < 0) return true;
    const bool failedBefore = _readFailed;
    _readFailed = false;
    const bool free = targetFree((uint32_t)target);
    const bool failed = _readFailed;
    _readFailed = failedBefore || failed;
    if (!free)
    {
        if (!failed) _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    return true;
}

// A sector may be erased or written: what the last intent names, a header of ours, or blank throughout (a blank
// header alone says nothing: a file system may have written further in).
bool NivaloReadingsLog::targetFree(uint32_t sector)
{
    if (_lastIntent != INTENT_NONE && _intentSector == sector) return true;
    return sectorOurs(sector);
}

bool NivaloReadingsLog::sectorOurs(uint32_t sector)
{
    uint8_t h[32];
    if (!readHeader(sector, h)) return false;
    if (headerChecks(h) && h[4] == Format) return true;
    return allFF(h, sizeof(h)) && sectorBlank(sector, HeaderBytes);
}

bool NivaloReadingsLog::eraseSector(uint32_t sector) { return _flash.erase(sector); }

// --- records ----------------------------------------------------------------------------------------------------

bool NivaloReadingsLog::writeRecord(uint32_t address, uint8_t type, uint8_t flags, const uint8_t *payload, size_t length)
{
    uint8_t record[MaxRecord];
    const size_t total = RecordOverhead + length;
    if (total > sizeof(record)) return false;
    put16(record, (uint16_t)total);
    record[2] = type;
    record[3] = flags;
    if (length > 0U) memcpy(record + 4, payload, length);
    put32(record + 4 + length, nivaloCrc32(record, 4U + length));
    return _flash.write(address, record, total);
}

bool NivaloReadingsLog::readRecord(uint32_t sector, uint32_t offset, uint8_t *type, uint8_t *flags, uint8_t *payload,
                                   size_t *length, uint32_t *next, bool *damaged, uint32_t limit)
{
    *damaged = false;
    if (offset + RecordOverhead > limit) return false;
    uint8_t head[4];
    if (!readFlash(sectorAddress(sector) + offset, head, sizeof(head)))
    {
        *damaged = true;
        return false;
    }
    if (allFF(head, sizeof(head))) return false;
    const uint16_t total = get16(head);
    if (total < RecordOverhead || total > MaxRecord || offset + total > limit)
    {
        *damaged = true;
        return false;
    }
    uint8_t record[MaxRecord];
    if (!readFlash(sectorAddress(sector) + offset, record, total) ||
        get32(record + total - 4U) != nivaloCrc32(record, total - 4U))
    {
        *damaged = true;
        return false;
    }
    *type = record[2];
    *flags = record[3];
    *length = total - RecordOverhead;
    if (payload != nullptr) memcpy(payload, record + 4, *length);
    *next = offset + (uint32_t)align4(total);
    return true;
}

// A control record goes in below the swap intent's place; when it doesn't fit there, the other control sector takes
// over first.
bool NivaloReadingsLog::appendControl(uint8_t type, uint8_t flags, const uint8_t *payload, size_t length)
{
    const size_t need = align4(RecordOverhead + length);
    if (_controlEnd + need > SwapSlot)
    {
        if (!swapControl() || _controlEnd + need > SwapSlot) return false;
    }
    if (!guard(-1)) return false;
    if (!writeRecord(sectorAddress(_control) + _controlEnd, type, flags, payload, length))
    {
        // What a failed write left stands where it is; the next record goes behind it.
        _controlEnd += (uint32_t)need;
        return false;
    }
    _controlEnd += (uint32_t)need;
    return true;
}

bool NivaloReadingsLog::roomInHead(size_t record, bool clockRecord) const
{
    if (!_hasHead || _headClosed) return false;
    const size_t keep = (_undatedThisBoot && !_clockWritten && !clockRecord) ? ClockRecordBytes : 0U;
    return _headEnd + record + keep <= Sector;
}

bool NivaloReadingsLog::ringFull() const
{
    const uint32_t next = _hasHead ? _headSeq + 1U : _tail.seq;
    return next - _tail.seq >= _ringCount;
}

bool NivaloReadingsLog::appendRing(uint8_t type, uint8_t flags, const uint8_t *payload, size_t length, bool clockRecord)
{
    const size_t need = align4(RecordOverhead + length);
    if (!roomInHead(need, clockRecord) && !takeNext()) return false;
    if (!roomInHead(need, clockRecord)) return false;
    if (!guard(-1)) return false;
    uint8_t h[32];
    // A header that can't be read ends this step; only one that reads and differs is the sketch's.
    if (!readHeader(ringSector(_headSeq), h)) return false;
    if (memcmp(h, _headHeader, sizeof(h)) != 0)
    {
        _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    if (!writeRecord(sectorAddress(ringSector(_headSeq)) + _headEnd, type, flags, payload, length))
    {
        _headClosed = true;
        return false;
    }
    _headEnd += (uint32_t)need;
    return true;
}

// Taking the next ring sector: intent, erase, magic, header. Done in one call, so it is always done before the next
// intent or a swap.
bool NivaloReadingsLog::takeNext()
{
    if (ringFull()) return false;
    const uint32_t seq = _hasHead ? _headSeq + 1U : _tail.seq;
    const uint32_t sector = ringSector(seq);
    const uint32_t before = _hasHead ? _headBefore + _headCount : (uint32_t)_erasedTotal;
    if (!guard((int)sector)) return false;
    uint8_t payload[8];
    put16(payload, (uint16_t)sector);
    payload[2] = 0xFFU;
    payload[3] = 0xFFU;
    put32(payload + 4, seq);
    if (!appendControl(REC_INTENT, INTENT_TAKE, payload, sizeof(payload))) return false;
    _lastIntent = INTENT_TAKE;
    _intentSector = sector;
    _intentSeq = seq;
    if (!guard((int)sector) || !eraseSector(sector) || !writeHeader(sector, KindRing, seq, before, _boot)) return false;
    _hasHead = true;
    _headSeq = seq;
    _headEnd = HeaderBytes;
    _headClosed = false;
    _headBefore = before;
    _headCount = 0U;
    _headBoot = _boot;
    _bootWritten = true;
    return true;
}

// --- control state ----------------------------------------------------------------------------------------------

bool NivaloReadingsLog::writeStream()
{
    uint8_t payload[32];
    memcpy(payload, _stream, 16);
    memcpy(payload + 16, _streamDevice, 16);
    return appendControl(REC_STREAM, 0U, payload, sizeof(payload));
}

namespace
{
void checkpointPayload(uint8_t p[24], uint32_t erased, uint64_t total, uint32_t tailSeq, uint16_t tailOffset,
                       uint32_t gaps)
{
    put32(p, erased);
    put64(p + 4, total);
    put32(p + 12, tailSeq);
    put16(p + 16, tailOffset);
    p[18] = 0xFFU;
    p[19] = 0xFFU;
    put32(p + 20, gaps);
}

void gapPayload(uint8_t p[22], uint32_t number, uint32_t count, uint8_t why, bool hasFrom, int64_t fromMs, bool hasTo,
                int64_t toMs)
{
    put32(p, number);
    put32(p + 4, count);
    p[8] = why;
    p[9] = 0xFFU;
    put48(p + 10, hasFrom ? (uint64_t)fromMs : 0U);
    put48(p + 16, hasTo ? (uint64_t)toMs : 0U);
}
} // namespace

bool NivaloReadingsLog::writeCheckpoint()
{
    uint8_t payload[24];
    checkpointPayload(payload, _erased, _erasedTotal, _tail.seq, _tail.offset, _gapsThrough);
    return appendControl(REC_CHECKPOINT, 0U, payload, sizeof(payload));
}

bool NivaloReadingsLog::writeOpenGap()
{
    uint8_t payload[22];
    gapPayload(payload, _gap.number, _gap.count, _gap.why, _gap.hasFrom, _gap.fromMs, _gap.hasTo, _gap.toMs);
    return appendControl(REC_OPEN_GAP, (uint8_t)((_gap.hasFrom ? GapFrom : 0U) | (_gap.hasTo ? GapTo : 0U)), payload,
                         sizeof(payload));
}

bool NivaloReadingsLog::writeSealRecord()
{
    uint8_t payload[28];
    put32(payload, _seal.n);
    put64(payload + 4, _seal.total);
    put32(payload + 12, _seal.end.seq);
    put16(payload + 16, _seal.end.offset);
    put16(payload + 18, _seal.bodyLength);
    put32(payload + 20, _seal.count);
    put32(payload + 24, _seal.bodyCrc);
    return appendControl(REC_SEAL, 0U, payload, sizeof(payload));
}

// The other control sector takes over: the intent in the full one's last 16 bytes, then erase, header, the present
// state and, last, the checkpoint, which makes it count. The intent's bytes are the same every time (target and
// sequence follow from the full sector), so one a cut tore is written again whole; an unfinished swap (a cut, a
// failed write) is finished without a new intent.
bool NivaloReadingsLog::swapControl()
{
    const uint32_t target = 1U - _control;
    const uint32_t seq = _controlSeq + 1U;
    if (!(_lastIntent == INTENT_SWAP && _intentSector == target && _intentSeq == seq))
    {
        // A ring sector whose taking didn't finish is erased first: the new control sector has no intent to explain it.
        if (!endTake() || !guard((int)target)) return false;
        uint8_t payload[8];
        put16(payload, (uint16_t)target);
        payload[2] = 0xFFU;
        payload[3] = 0xFFU;
        put32(payload + 4, seq);
        if (!guard(-1) || !writeRecord(sectorAddress(_control) + SwapSlot, REC_INTENT, INTENT_SWAP, payload,
                                       sizeof(payload)))
            return false;
        _lastIntent = INTENT_SWAP;
        _intentSector = target;
        _intentSeq = seq;
    }
    return finishSwap(target, seq);
}

// The last intent is a take that didn't finish (its sector holds neither its header nor blank): the sector is erased,
// so that nothing has to explain it once a later intent replaces this one.
bool NivaloReadingsLog::endTake()
{
    if (_lastIntent != INTENT_TAKE) return true;
    _readFailed = false;
    const uint32_t sector = _intentSector;
    uint8_t h[32];
    if (!readHeader(sector, h)) return false;
    if (headerChecks(h) && memcmp(h + 8, _logId, 8) == 0 && get32(h + 16) == _intentSeq) return true;
    if (allFF(h, sizeof(h)) && sectorBlank(sector, HeaderBytes)) return true;
    if (_readFailed) return false;
    return guard((int)sector) && eraseSector(sector);
}

bool NivaloReadingsLog::finishSwap(uint32_t target, uint32_t seq)
{
    if (!guard((int)target) || !eraseSector(target)) return false;
    uint8_t h[32];
    buildHeader(h, KindControl, _logId, seq, 0xFFFFFFFFU, 0xFFFFFFFFU);
    if (!putHeader(target, h, true)) return false;
    // The state goes into the new sector directly; it counts only once the checkpoint stands.
    const uint32_t oldControl = _control;
    const uint32_t oldSeq = _controlSeq;
    const uint32_t oldEnd = _controlEnd;
    uint8_t oldHeader[32];
    memcpy(oldHeader, _controlHeader, sizeof(oldHeader));
    _control = target;
    _controlSeq = seq;
    _controlEnd = HeaderBytes;
    memcpy(_controlHeader, h, sizeof(h));
    bool ok = writeStream();
    if (ok && _gap.open) ok = writeOpenGap();
    if (ok && _hasSeal) ok = writeSealRecord();
    if (ok) ok = writeCheckpoint();
    if (!ok)
    {
        _control = oldControl;
        _controlSeq = oldSeq;
        _controlEnd = oldEnd;
        memcpy(_controlHeader, oldHeader, sizeof(oldHeader));
        return false;
    }
    _lastIntent = INTENT_NONE;
    return true;
}

// --- starting, starting over ------------------------------------------------------------------------------------

bool NivaloReadingsLog::startLog()
{
    // Blank throughout right before the first header (a sketch may have made its file system in setup()). A read
    // that fails stops the start, and it is tried again at the next reading.
    _readFailed = false;
    for (uint32_t sector = 0U; sector < _sectors; ++sector)
    {
        if (sector == 0U && _sector0Dirty) continue;
        if (!sectorBlank(sector, 0U))
        {
            if (!_readFailed) _status = NIVALO_LOG_NOT_OURS;
            return false;
        }
    }
    if (_sector0Dirty)
    {
        // What open() found, read again right before the erase: a start a cut tore, or a header of ours.
        uint8_t h[32];
        if (!readHeader(0U, h)) return false;
        const bool torn = tornStart(h) && sectorBlank(0U, HeaderBytes);
        if (!torn && !(headerChecks(h) && h[4] == Format && h[5] == KindControl))
        {
            _status = _readFailed ? _status : NIVALO_LOG_NOT_OURS;
            return false;
        }
        if (_readFailed || !eraseSector(0U)) return false;
        _sector0Dirty = false;
    }
    _random(_logId, sizeof(_logId));
    uint8_t h[32];
    buildHeader(h, KindControl, _logId, 1U, 0xFFFFFFFFU, 0xFFFFFFFFU);
    if (!sectorBlank(0U, 0U))
    {
        if (!_readFailed) _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    // Started from right before the first write until the header stands: a try that failed in between is checked
    // as a torn start next time, not taken for the sketch's data.
    _sector0Dirty = true;
    if (!putHeader(0U, h, false)) return false;
    _sector0Dirty = false;
    _control = 0U;
    _controlSeq = 1U;
    _controlEnd = HeaderBytes;
    memcpy(_controlHeader, h, sizeof(h));
    _status = NIVALO_LOG_READY;
    if (_beginStream)
    {
        memcpy(_stream, _beginStreamBytes, 16);
        _erased = _beginErased;
        _erasedTotal = _beginTotal;
    }
    else
    {
        _random(_stream, 16);
        _stream[6] = (uint8_t)((_stream[6] & 0x0FU) | 0x40U);
        _stream[8] = (uint8_t)((_stream[8] & 0x3FU) | 0x80U);
    }
    _hasStream = true;
    uuidBytes(_deviceId, _streamDevice);
    _tail.seq = 1U;
    _tail.offset = (uint16_t)HeaderBytes;
    if (!writeStream() || !writeCheckpoint())
    {
        _status = NIVALO_LOG_UNUSABLE;
        return false;
    }
    return true;
}

bool NivaloReadingsLog::startOver(const char *deviceId, const char *stream)
{
    if (deviceId == nullptr || !nivaloIsUuid(deviceId)) return false;
    copyId(_deviceId, deviceId);
    // The log is the other identity's until the new log's checkpoint stands: nothing of it is offered, sent or
    // named meanwhile, also when this start-over fails (the next start finishes it).
    _otherIdentity = _status == NIVALO_LOG_READY;
    uint8_t chosen[16] = {0};
    const bool given = stream != nullptr && uuidBytes(stream, chosen);
    if (_status == NIVALO_LOG_BLANK)
    {
        _otherIdentity = false;
        if (given)
        {
            _beginStream = true;
            memcpy(_beginStreamBytes, chosen, 16);
            _beginErased = 0U;
            _beginTotal = 0U;
        }
        return true;
    }
    if (_status != NIVALO_LOG_READY || !endTake()) return false;
    // Every sector blank or ours before the intent: a start-over the next start resumes then explains no sector but
    // the one its own cut left.
    _readFailed = false;
    for (uint32_t sector = 0U; sector < _sectors; ++sector)
    {
        if (sector == _control || sectorOurs(sector)) continue;
        if (!_readFailed) _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    uint8_t logId[8];
    _random(logId, sizeof(logId));
    uint8_t payload[16];
    payload[0] = 0xFFU;
    payload[1] = 0xFFU;
    payload[2] = 0xFFU;
    payload[3] = 0xFFU;
    // A swap first when the intent doesn't fit (appendControl()): the sequence is the one after the sector it lands
    // in, so it is set once there is room.
    if (_controlEnd + align4(RecordOverhead + sizeof(payload)) > SwapSlot && !swapControl()) return false;
    put32(payload + 4, _controlSeq + 1U);
    memcpy(payload + 8, logId, 8);
    if (!appendControl(REC_INTENT, INTENT_START_OVER, payload, sizeof(payload))) return false;
    _lastIntent = INTENT_START_OVER;
    _intentSector = 0xFFFFFFFFU;
    memcpy(_intentLogId, logId, sizeof(logId));
    _intentSeq = _controlSeq + 1U;
    if (given)
    {
        _beginStream = true;
        memcpy(_beginStreamBytes, chosen, 16);
        _beginErased = 0U;
        _beginTotal = 0U;
    }
    else
    {
        _beginStream = false;
    }
    return finishStartOver(logId, false);
}

// Erases every sector but the present control one, makes the new log's control sector in the other one, then wipes
// the old control sector (intent and done in the new one). Each sector is checked right before its erase: blank, or a
// header of ours. resumed (a start-over a cut stopped): the erases go in sector order, so the one the cut came in is
// the first that is neither, with only blank ones before it. A pass that only reads comes first: when more than one
// sector is neither, or one is with a sector not blank before it, the partition isn't ours (a file system formats
// two blocks first), and nothing is erased.
bool NivaloReadingsLog::finishStartOver(const uint8_t logId[8], bool resumed)
{
    const uint32_t oldControl = _control;
    const uint32_t target = 1U - oldControl;
    _readFailed = false;
    uint32_t cutSector = 0xFFFFFFFFU;
    if (resumed)
    {
        bool onlyBlank = true;
        for (uint32_t sector = 0U; sector < _sectors; ++sector)
        {
            if (sector == oldControl) continue;
            uint8_t h[32];
            if (!readHeader(sector, h)) return false;
            const bool blank = allFF(h, sizeof(h)) && sectorBlank(sector, HeaderBytes);
            const bool ours = headerChecks(h) && h[4] == Format;
            if (_readFailed) return false;
            if (!blank && !ours)
            {
                if (cutSector != 0xFFFFFFFFU || !onlyBlank)
                {
                    _status = NIVALO_LOG_NOT_OURS;
                    return false;
                }
                cutSector = sector;
            }
            if (!blank) onlyBlank = false;
        }
    }
    for (uint32_t sector = 0U; sector < _sectors; ++sector)
    {
        if (sector == oldControl) continue;
        if (!guard(-1)) return false;
        uint8_t h[32];
        if (!readHeader(sector, h)) return false;
        const bool blank = allFF(h, sizeof(h)) && sectorBlank(sector, HeaderBytes);
        const bool ours = headerChecks(h) && h[4] == Format;
        if (_readFailed) return false;
        if (!blank && !ours && sector != cutSector)
        {
            _status = NIVALO_LOG_NOT_OURS;
            return false;
        }
        if (!eraseSector(sector)) return false;
    }
    memcpy(_logId, logId, 8);
    uint8_t h[32];
    buildHeader(h, KindControl, _logId, _intentSeq, 0xFFFFFFFFU, 0xFFFFFFFFU);
    if (!putHeader(target, h, true)) return false;
    _control = target;
    _controlSeq = _intentSeq;
    _controlEnd = HeaderBytes;
    memcpy(_controlHeader, h, sizeof(h));
    // The new log: no ring, nothing sealed, no gap; a stream only when one was given.
    _hasHead = false;
    _headSeq = 0U;
    _headEnd = HeaderBytes;
    _headClosed = false;
    _headCount = 0U;
    _headBefore = 0U;
    _hasSeal = false;
    _sealReadings = 0U;
    _sealGapMax = 0U;
    _gap = OpenGap();
    _nextGapNumber = 1U;
    _gapsThrough = 0U;
    _ringGapMax = 0U;
    _liveReadings = 0U;
    _liveGaps = 0U;
    _sealGaps = 0U;
    _undatedThisBoot = false;
    _clockWritten = false;
    _clockBootKnown = false;
    _bootWritten = false;
    _tail.seq = 1U;
    _tail.offset = (uint16_t)HeaderBytes;
    _erased = _beginStream ? _beginErased : 0U;
    _erasedTotal = _beginStream ? _beginTotal : 0U;
    _hasStream = _beginStream;
    if (_beginStream) memcpy(_stream, _beginStreamBytes, 16);
    else memset(_stream, 0, sizeof(_stream));
    uuidBytes(_deviceId, _streamDevice);
    _lastIntent = INTENT_NONE;
    if (!writeStream() || !writeCheckpoint()) return false;
    _otherIdentity = false;
    // The old control sector last: wipe intent, erase, done.
    uint8_t payload[8];
    put16(payload, (uint16_t)oldControl);
    payload[2] = 0xFFU;
    payload[3] = 0xFFU;
    put32(payload + 4, 0U);
    if (!guard((int)oldControl) || !appendControl(REC_INTENT, INTENT_WIPE, payload, sizeof(payload))) return false;
    _lastIntent = INTENT_WIPE;
    _intentSector = oldControl;
    return finishWipe(oldControl);
}

bool NivaloReadingsLog::finishWipe(uint32_t target)
{
    if (!guard((int)target) || !eraseSector(target)) return false;
    if (!appendControl(REC_DONE, 0U, nullptr, 0U)) return false;
    _lastIntent = INTENT_NONE;
    return true;
}

void NivaloReadingsLog::beginWith(const char *stream, uint32_t erased, uint64_t total)
{
    _beginStream = uuidBytes(stream, _beginStreamBytes);
    _beginErased = erased;
    _beginTotal = total;
}

// --- open -------------------------------------------------------------------------------------------------------

// Reads one control sector's records, going on behind a record that doesn't check (a write a cut short) at the next
// one that does. apply: takes its state. Returns whether it holds a checkpoint.
bool NivaloReadingsLog::scanControl(uint32_t sector, bool apply)
{
    uint8_t payload[MaxPayload];
    bool checkpoint = false;
    uint32_t offset = HeaderBytes;
    uint32_t lastWritten = HeaderBytes;
    IntentKind lastIntent = INTENT_NONE;
    uint32_t intentSector = 0U;
    uint32_t intentSeq = 0U;
    uint8_t intentLog[8] = {0};
    bool done = false;
    while (offset + RecordOverhead <= SwapSlot)
    {
        uint8_t type = 0U;
        uint8_t flags = 0U;
        size_t length = 0U;
        uint32_t next = 0U;
        bool damaged = false;
        if (!readRecord(sector, offset, &type, &flags, payload, &length, &next, &damaged, SwapSlot))
        {
            if (!damaged)
            {
                // Blank here: the next record may still stand behind a torn one further on.
                if (blankUpTo(sector, offset, SwapSlot)) break;
            }
            offset += 4U;
            continue;
        }
        lastWritten = next;
        offset = next;
        if (type == REC_CHECKPOINT && length >= 24U)
        {
            checkpoint = true;
            if (apply)
            {
                _erased = get32(payload);
                _erasedTotal = get64(payload + 4);
                _tail.seq = get32(payload + 12);
                _tail.offset = get16(payload + 16);
                _gapsThrough = get32(payload + 20);
            }
        }
        else if (!apply)
        {
            continue;
        }
        else if (type == REC_STREAM && length >= 32U)
        {
            memcpy(_stream, payload, 16);
            memcpy(_streamDevice, payload + 16, 16);
            _hasStream = !zero16(_stream);
        }
        else if (type == REC_SEAL && length >= 28U)
        {
            _seal.n = get32(payload);
            _seal.total = get64(payload + 4);
            _seal.end.seq = get32(payload + 12);
            _seal.end.offset = get16(payload + 16);
            _seal.bodyLength = get16(payload + 18);
            _seal.count = get32(payload + 20);
            _seal.bodyCrc = get32(payload + 24);
            _hasSeal = true;
        }
        else if (type == REC_OPEN_GAP && length >= 22U)
        {
            _gap.open = true;
            _gap.number = get32(payload);
            _gap.count = get32(payload + 4);
            _gap.why = payload[8];
            _gap.hasFrom = (flags & GapFrom) != 0U;
            _gap.hasTo = (flags & GapTo) != 0U;
            _gap.fromMs = (int64_t)get48(payload + 10);
            _gap.toMs = (int64_t)get48(payload + 16);
            _gap.persistedCount = _gap.count;
        }
        else if (type == REC_INTENT && length >= 8U)
        {
            lastIntent = (IntentKind)flags;
            intentSector = get16(payload);
            intentSeq = get32(payload + 4);
            if (lastIntent == INTENT_START_OVER && length >= 16U) memcpy(intentLog, payload + 8, 8);
            done = false;
        }
        else if (type == REC_DONE)
        {
            done = true;
        }
    }
    if (apply)
    {
        _lastIntent = (lastIntent == INTENT_WIPE && done) ? INTENT_NONE : lastIntent;
        _intentSector = intentSector;
        _intentSeq = intentSeq;
        memcpy(_intentLogId, intentLog, 8);
        // A swap intent that checks in its own place is the sector's last intent (nothing is written here after
        // it); one a cut tore doesn't count, and the next swap writes it again whole.
        {
            uint8_t type = 0U;
            uint8_t flags = 0U;
            size_t length = 0U;
            uint32_t next = 0U;
            bool damaged = false;
            if (readRecord(sector, SwapSlot, &type, &flags, payload, &length, &next, &damaged) && type == REC_INTENT &&
                flags == INTENT_SWAP && length >= 8U)
            {
                _lastIntent = INTENT_SWAP;
                _intentSector = get16(payload);
                _intentSeq = get32(payload + 4);
            }
        }
        // The next record goes behind everything written, a torn record included.
        uint32_t end = lastWritten;
        uint8_t chunk[256];
        for (uint32_t at = lastWritten; at < SwapSlot; at += sizeof(chunk))
        {
            const uint32_t take = SwapSlot - at < sizeof(chunk) ? SwapSlot - at : (uint32_t)sizeof(chunk);
            if (!readFlash(sectorAddress(sector) + at, chunk, take)) break;
            for (uint32_t i = 0U; i < take; ++i)
            {
                if (chunk[i] != 0xFFU) end = (uint32_t)align4(at + i + 1U);
            }
        }
        _controlEnd = end;
    }
    return checkpoint;
}

NivaloLogStatus NivaloReadingsLog::open(const char *deviceIdIn)
{
    char deviceId[37] = {0};
    copyId(deviceId, deviceIdIn);
    // Everything but the test hooks starts again.
    const uint32_t limit = _readingLimit;
    const bool beginStream = _beginStream;
    uint8_t beginBytes[16];
    memcpy(beginBytes, _beginStreamBytes, 16);
    const uint32_t beginErased = _beginErased;
    const uint64_t beginTotal = _beginTotal;
    NivaloLogFlash &flash = _flash;
    Random random = _random;
    this->~NivaloReadingsLog();
    new (this) NivaloReadingsLog(flash, random);
    _readingLimit = limit;
    _beginStream = beginStream;
    memcpy(_beginStreamBytes, beginBytes, 16);
    _beginErased = beginErased;
    _beginTotal = beginTotal;

    copyId(_deviceId, deviceId);
    // A blank partition's first run; a log's is found below.
    _boot = 1U;
    _sectors = _flash.sectors();
    if (_sectors < 4U)
    {
        _status = NIVALO_LOG_UNUSABLE;
        return _status;
    }
    _ringCount = _sectors - 2U;

    enum Class : uint8_t
    {
        CLASS_BLANK = 0,
        CLASS_CONTROL,
        CLASS_RING,
        CLASS_OTHER
    };
    uint8_t *classes = new (std::nothrow) uint8_t[_sectors];
    if (classes == nullptr)
    {
        _status = NIVALO_LOG_UNUSABLE;
        return _status;
    }
    bool anyNotBlank = false;
    for (uint32_t sector = 0U; sector < _sectors; ++sector)
    {
        uint8_t h[32];
        if (!readHeader(sector, h))
        {
            delete[] classes;
            _status = NIVALO_LOG_UNUSABLE;
            return _status;
        }
        if (allFF(h, sizeof(h)))
        {
            classes[sector] = sectorBlank(sector, HeaderBytes) ? CLASS_BLANK : CLASS_OTHER;
        }
        else if (headerChecks(h))
        {
            if (h[4] != Format)
            {
                // A log of a format this SDK doesn't know: left alone.
                delete[] classes;
                _status = NIVALO_LOG_NOT_OURS;
                return _status;
            }
            const uint32_t seq = get32(h + 16);
            const bool control = h[5] == KindControl && sector < 2U;
            const bool ring = h[5] == KindRing && sector >= 2U && seq != 0U && ringSector(seq) == sector;
            classes[sector] = control ? CLASS_CONTROL : (ring ? CLASS_RING : CLASS_OTHER);
        }
        else
        {
            classes[sector] = CLASS_OTHER;
        }
        if (classes[sector] != CLASS_BLANK) anyNotBlank = true;
    }

    // The current control sector: the highest sequence that holds a checkpoint.
    int current = -1;
    uint32_t currentSeq = 0U;
    for (uint32_t sector = 0U; sector < 2U; ++sector)
    {
        if (classes[sector] != CLASS_CONTROL) continue;
        uint8_t h[32];
        if (!readHeader(sector, h)) continue;
        const uint32_t seq = get32(h + 16);
        if (scanControl(sector, false) && (current < 0 || seq > currentSeq))
        {
            current = (int)sector;
            currentSeq = seq;
        }
    }
    if (current < 0)
    {
        if (!anyNotBlank)
        {
            delete[] classes;
            _status = NIVALO_LOG_BLANK;
            return _status;
        }
        // A log being started: everything blank but sector 0, which holds the magic so far in its first bytes and
        // nothing behind its first 32, or a header of ours that checks.
        bool starting = classes[0] == CLASS_OTHER || classes[0] == CLASS_CONTROL;
        for (uint32_t sector = 1U; sector < _sectors && starting; ++sector) starting = classes[sector] == CLASS_BLANK;
        if (starting && classes[0] == CLASS_OTHER)
        {
            uint8_t h[32];
            starting = readHeader(0U, h) && tornStart(h) && sectorBlank(0U, HeaderBytes);
        }
        delete[] classes;
        if (_readFailed)
        {
            _status = NIVALO_LOG_UNUSABLE;
            return _status;
        }
        if (starting)
        {
            _sector0Dirty = true;
            _status = NIVALO_LOG_BLANK;
        }
        else
        {
            _status = NIVALO_LOG_NOT_OURS;
        }
        return _status;
    }

    _control = (uint32_t)current;
    _controlSeq = currentSeq;
    readHeader(_control, _controlHeader);
    memcpy(_logId, _controlHeader + 8, 8);
    scanControl(_control, true);
    // A read that failed anywhere so far may have hidden the newer control sector: nothing is written on what was
    // read, and the log waits for the next start.
    if (_readFailed)
    {
        delete[] classes;
        _status = NIVALO_LOG_UNUSABLE;
        return _status;
    }

    // Every other sector is blank, ours, or what the last intent explains.
    for (uint32_t sector = 0U; sector < _sectors; ++sector)
    {
        if (sector == _control || classes[sector] != CLASS_OTHER) continue;
        const bool explained = _lastIntent == INTENT_START_OVER ||
                               ((_lastIntent == INTENT_TAKE || _lastIntent == INTENT_SWAP || _lastIntent == INTENT_WIPE) &&
                                _intentSector == sector);
        if (!explained)
        {
            delete[] classes;
            _status = NIVALO_LOG_NOT_OURS;
            return _status;
        }
    }

    _status = NIVALO_LOG_READY;
    uint8_t present[16] = {0};
    _otherIdentity = !uuidBytes(_deviceId, present) || memcmp(present, _streamDevice, 16) != 0;

    // Finish what a cut left unfinished. A take: its sector erased when it holds neither its header nor blank.
    if (_lastIntent == INTENT_TAKE && !endTake())
    {
        delete[] classes;
        if (_status == NIVALO_LOG_READY) _status = NIVALO_LOG_UNUSABLE;
        return _status;
    }
    if (_lastIntent == INTENT_SWAP)
    {
        delete[] classes;
        if (!finishSwap(_intentSector, _intentSeq) && _status == NIVALO_LOG_READY) _status = NIVALO_LOG_UNUSABLE;
        return _status == NIVALO_LOG_READY ? open(deviceId) : _status;
    }
    if (_lastIntent == INTENT_START_OVER)
    {
        delete[] classes;
        const uint8_t *logId = _intentLogId;
        uint8_t copy[8];
        memcpy(copy, logId, 8);
        if (!finishStartOver(copy, true) && _status == NIVALO_LOG_READY) _status = NIVALO_LOG_UNUSABLE;
        return _status == NIVALO_LOG_READY ? open(deviceId) : _status;
    }
    if (_lastIntent == INTENT_WIPE)
    {
        delete[] classes;
        if (!finishWipe(_intentSector) && _status == NIVALO_LOG_READY) _status = NIVALO_LOG_UNUSABLE;
        return _status == NIVALO_LOG_READY ? open(deviceId) : _status;
    }

    // The other control sector of an earlier log (a start-over whose wipe intent a cut stopped): wiped now, so
    // nothing of an earlier identity stays.
    {
        const uint32_t other = 1U - _control;
        uint8_t h[32];
        if (classes[other] == CLASS_CONTROL && readHeader(other, h) && memcmp(h + 8, _logId, 8) != 0)
        {
            uint8_t payload[8];
            put16(payload, (uint16_t)other);
            payload[2] = 0xFFU;
            payload[3] = 0xFFU;
            put32(payload + 4, 0U);
            if (!guard((int)other) || !appendControl(REC_INTENT, INTENT_WIPE, payload, sizeof(payload)))
            {
                delete[] classes;
                if (_status == NIVALO_LOG_READY) _status = NIVALO_LOG_UNUSABLE;
                return _status;
            }
            _lastIntent = INTENT_WIPE;
            _intentSector = other;
            delete[] classes;
            if (!finishWipe(other) && _status == NIVALO_LOG_READY) _status = NIVALO_LOG_UNUSABLE;
            return _status == NIVALO_LOG_READY ? open(deviceId) : _status;
        }
    }

    // The ring: the head is the highest sequence of this log; every sector from the tail to it must be ours.
    _hasHead = false;
    uint32_t highestRun = 0U;
    for (uint32_t sector = 2U; sector < _sectors; ++sector)
    {
        if (classes[sector] != CLASS_RING) continue;
        uint8_t h[32];
        if (!readHeader(sector, h) || memcmp(h + 8, _logId, 8) != 0) continue;
        const uint32_t seq = get32(h + 16);
        if (get32(h + 24) > highestRun) highestRun = get32(h + 24);
        if (!_hasHead || seq > _headSeq)
        {
            _hasHead = true;
            _headSeq = seq;
        }
    }
    _boot = highestRun;
    delete[] classes;
    if (!scanRing()) return _status;
    if (_readFailed) _status = NIVALO_LOG_UNUSABLE;
    return _status;
}

bool NivaloReadingsLog::scanRing()
{
    if (!_hasHead)
    {
        _headEnd = HeaderBytes;
        _boot += 1U;
        return true;
    }
    if (_tail.seq > _headSeq + 1U || _headSeq + 1U - _tail.seq > _ringCount)
    {
        _status = NIVALO_LOG_NOT_OURS;
        return false;
    }
    for (uint32_t seq = _tail.seq; seq <= _headSeq; ++seq)
    {
        uint8_t h[32];
        if (!readHeader(ringSector(seq), h) || !headerChecks(h) || memcmp(h + 8, _logId, 8) != 0 || get32(h + 16) != seq)
        {
            _status = _readFailed ? NIVALO_LOG_UNUSABLE : NIVALO_LOG_NOT_OURS;
            return false;
        }
        if (seq == _headSeq)
        {
            memcpy(_headHeader, h, sizeof(h));
            _headBefore = get32(h + 20);
            _headBoot = get32(h + 24);
        }
    }
    // The head: its readings, and where the next record goes; something torn behind the last good record closes it.
    // The runs it names, its header's included (an earlier sector can't name a later run than the head's header).
    uint32_t runSeen = _headBoot;
    _headCount = 0U;
    uint32_t offset = HeaderBytes;
    uint8_t payload[MaxPayload];
    for (;;)
    {
        uint8_t type = 0U;
        uint8_t flags = 0U;
        size_t length = 0U;
        uint32_t next = 0U;
        bool damaged = false;
        if (!readRecord(ringSector(_headSeq), offset, &type, &flags, payload, &length, &next, &damaged)) break;
        if (type == REC_READING) _headCount += 1U;
        else if (type == REC_GAP && length >= 22U) _headCount += get32(payload + 4);
        else if (type == REC_BOOT && length >= 4U) _headBoot = get32(payload);
        // Every run the head sector names counts for the next run's number, also before the tail.
        if ((type == REC_BOOT || type == REC_CLOCK) && length >= 4U && get32(payload) > runSeen) runSeen = get32(payload);
        offset = next;
    }
    _headEnd = offset;
    _headClosed = !sectorBlank(ringSector(_headSeq), offset);
    // Something behind the last good record: the records that still check behind it (found in steps of four bytes)
    // count, and the damage once when any does, so the next sector's header counts them and nextEntry() makes them
    // a gap `storage`. A record a cut tore has nothing behind it.
    uint32_t headGapMax = 0U;
    if (_headClosed)
    {
        uint32_t behind = 0U;
        bool follows = false;
        for (uint32_t at = offset + 4U; at + RecordOverhead <= Sector;)
        {
            uint8_t type = 0U;
            uint8_t flags = 0U;
            size_t length = 0U;
            uint32_t next = 0U;
            bool damaged = false;
            if (!readRecord(ringSector(_headSeq), at, &type, &flags, payload, &length, &next, &damaged))
            {
                if (!damaged && sectorBlank(ringSector(_headSeq), at)) break;
                at += 4U;
                continue;
            }
            follows = true;
            if ((type == REC_BOOT || type == REC_CLOCK) && length >= 4U && get32(payload) > runSeen)
                runSeen = get32(payload);
            if (type == REC_READING) behind += 1U;
            else if (type == REC_GAP && length >= 22U)
            {
                behind += get32(payload + 4);
                if (get32(payload) > headGapMax) headGapMax = get32(payload);
            }
            at = next;
        }
        if (follows) _headCount += behind + 1U;
    }

    // The live entries: readings (for the limit), the highest gap number, the batch on the way.
    Entry *entry = newEntry();
    if (entry == nullptr)
    {
        _status = NIVALO_LOG_UNUSABLE;
        return false;
    }
    Position cursor = _tail;
    _liveReadings = 0U;
    _liveGaps = 0U;
    _ringGapMax = headGapMax;
    _sealReadings = 0U;
    _sealGaps = 0U;
    _sealGapMax = 0U;
    const bool sealOnWay = _hasSeal && _seal.n == _erased + 1U;
    while (nextEntry(&cursor, entry))
    {
        if ((entry->kind == Entry::BOOT || entry->kind == Entry::CLOCK) && entry->boot > _boot) _boot = entry->boot;
        const bool inSeal = sealOnWay && (entry->at.seq < _seal.end.seq ||
                                          (entry->at.seq == _seal.end.seq && entry->at.offset < _seal.end.offset));
        if (entry->kind == Entry::READING)
        {
            _liveReadings++;
            if (inSeal) _sealReadings++;
        }
        else if (entry->kind == Entry::GAP)
        {
            _liveGaps++;
            if (inSeal) _sealGaps++;
            if (!entry->synthetic && entry->number > _ringGapMax) _ringGapMax = entry->number;
            if (!entry->synthetic && inSeal && entry->number > _sealGapMax) _sealGapMax = entry->number;
        }
    }
    delete entry;
    // This run: one above every run the ring names, behind the tail too.
    if (runSeen > _boot) _boot = runSeen;
    _boot += 1U;
    _hasSeal = sealOnWay;
    // An open gap whose number stands in the ring, or behind the tail, is over.
    uint32_t highest = _ringGapMax > _gapsThrough ? _ringGapMax : _gapsThrough;
    if (_gap.open && _gap.number <= highest) _gap = OpenGap();
    if (_gap.open && _gap.number > highest) highest = _gap.number;
    _nextGapNumber = highest + 1U;
    return true;
}

// --- entries ----------------------------------------------------------------------------------------------------

// The readings of the records in seq's sector before untilOffset; *damaged with *damagedAt when one doesn't check.
bool NivaloReadingsLog::sectorReadings(uint32_t seq, uint32_t untilOffset, uint32_t *count, bool *damaged,
                                       uint32_t *damagedAt)
{
    *count = 0U;
    *damaged = false;
    uint32_t offset = HeaderBytes;
    uint8_t payload[MaxPayload];
    while (offset < untilOffset)
    {
        uint8_t type = 0U;
        uint8_t flags = 0U;
        size_t length = 0U;
        uint32_t next = 0U;
        bool bad = false;
        if (!readRecord(ringSector(seq), offset, &type, &flags, payload, &length, &next, &bad))
        {
            if (bad || !sectorBlank(ringSector(seq), offset))
            {
                *damaged = true;
                *damagedAt = offset;
            }
            return true;
        }
        if (type == REC_READING) *count += 1U;
        else if (type == REC_GAP && length >= 22U) *count += get32(payload + 4);
        offset = next;
    }
    return true;
}

bool NivaloReadingsLog::nextEntry(Position *cursor, Entry *entry)
{
    uint8_t payload[MaxPayload];
    while (_hasHead && cursor->seq <= _headSeq)
    {
        const uint32_t sector = ringSector(cursor->seq);
        if (cursor->offset < HeaderBytes) cursor->offset = (uint16_t)HeaderBytes;
        if (cursor->seq == _headSeq && cursor->offset >= _headEnd) return false;
        uint8_t type = 0U;
        uint8_t flags = 0U;
        size_t length = 0U;
        uint32_t next = 0U;
        bool damaged = false;
        if (!readRecord(sector, cursor->offset, &type, &flags, payload, &length, &next, &damaged))
        {
            const bool blank = !damaged && sectorBlank(sector, cursor->offset);
            if (cursor->seq == _headSeq) return false;
            const Position here = *cursor;
            cursor->seq += 1U;
            cursor->offset = (uint16_t)HeaderBytes;
            if (blank) continue;
            // A closed sector's records from here on don't check: one gap `storage` for what its header and the next
            // one's say it held.
            uint8_t h[32];
            uint8_t hn[32];
            uint32_t readable = 0U;
            bool bad = false;
            uint32_t badAt = 0U;
            if (!readHeader(sector, h) || !readHeader(ringSector(here.seq + 1U), hn) ||
                !sectorReadings(here.seq, here.offset, &readable, &bad, &badAt))
                continue;
            if (get32(hn + 20) < get32(h + 20)) continue;
            const uint32_t held = get32(hn + 20) - get32(h + 20);
            if (held <= readable) continue;
            *entry = Entry();
            entry->kind = Entry::GAP;
            entry->synthetic = true;
            entry->why = NIVALO_LOG_WHY_STORAGE;
            entry->count = held - readable;
            entry->at = here;
            entry->next = *cursor;
            return true;
        }
        const Position here = *cursor;
        cursor->offset = (uint16_t)next;
        if (type == REC_READING && length >= 10U)
        {
            const uint8_t nameLength = payload[6];
            const uint8_t unitLength = payload[7];
            const uint16_t textLength = get16(payload + 8);
            if ((size_t)10U + nameLength + unitLength + textLength > length || nameLength > 64U || unitLength > 32U ||
                textLength > 512U)
                continue;
            *entry = Entry();
            entry->kind = Entry::READING;
            entry->at = here;
            entry->next = *cursor;
            entry->dated = (flags & ReadingDated) != 0U;
            entry->raw = (flags & ReadingRaw) != 0U;
            entry->timeMs = (int64_t)get48(payload);
            entry->nameLength = nameLength;
            entry->unitLength = unitLength;
            entry->textLength = textLength;
            memcpy(entry->name, payload + 10, nameLength);
            entry->name[nameLength] = '\0';
            memcpy(entry->unit, payload + 10 + nameLength, unitLength);
            entry->unit[unitLength] = '\0';
            memcpy(entry->text, payload + 10 + nameLength + unitLength, textLength);
            entry->text[textLength] = '\0';
            return true;
        }
        if (type == REC_GAP && length >= 22U)
        {
            *entry = Entry();
            entry->kind = Entry::GAP;
            entry->at = here;
            entry->next = *cursor;
            entry->number = get32(payload);
            entry->count = get32(payload + 4);
            entry->why = payload[8];
            entry->hasFrom = (flags & GapFrom) != 0U;
            entry->hasTo = (flags & GapTo) != 0U;
            entry->fromMs = (int64_t)get48(payload + 10);
            entry->toMs = (int64_t)get48(payload + 16);
            return true;
        }
        if (type == REC_BOOT && length >= 4U)
        {
            *entry = Entry();
            entry->kind = Entry::BOOT;
            entry->at = here;
            entry->next = *cursor;
            entry->boot = get32(payload);
            return true;
        }
        if (type == REC_CLOCK && length >= 16U)
        {
            *entry = Entry();
            entry->kind = Entry::CLOCK;
            entry->at = here;
            entry->next = *cursor;
            entry->boot = get32(payload);
            entry->clockUtcMs = (int64_t)get48(payload + 4);
            entry->clockMonotonicMs = (int64_t)get48(payload + 10);
            return true;
        }
        // A record type format 1 doesn't name: skipped.
    }
    return false;
}

// The boot of the entry at position: its sector's header, then the boot records before it.
namespace
{
} // namespace

bool NivaloReadingsLog::findClock(Position from, uint32_t boot, int64_t *utcMs, int64_t *monotonicMs)
{
    if (_clockBootKnown && _clockBoot == boot)
    {
        *utcMs = _clockBootUtc;
        *monotonicMs = _clockBootMonotonic;
        return _clockBootFound;
    }
    Entry *entry = newEntry();
    if (entry == nullptr) return false;
    const bool failedBefore = _readFailed;
    _readFailed = false;
    bool found = false;
    uint32_t current = boot;
    uint32_t seq = from.seq;
    Position cursor = from;
    while (nextEntry(&cursor, entry))
    {
        if (entry->at.seq != seq)
        {
            seq = entry->at.seq;
            uint8_t h[32];
            if (readHeader(ringSector(seq), h)) current = get32(h + 24);
            if (current != boot) break;
        }
        if (entry->kind == Entry::BOOT)
        {
            current = entry->boot;
            if (current != boot) break;
        }
        if (entry->kind == Entry::CLOCK && entry->boot == boot)
        {
            *utcMs = entry->clockUtcMs;
            *monotonicMs = entry->clockMonotonicMs;
            found = true;
            break;
        }
    }
    delete entry;
    const bool failed = _readFailed;
    _readFailed = failedBefore || failed;
    // A boot still running may learn its time later: only a found clock, or an ended boot's that every read on the
    // way answered, is kept.
    if (found || (boot != _boot && !failed))
    {
        _clockBootKnown = true;
        _clockBoot = boot;
        _clockBootFound = found;
        _clockBootUtc = found ? *utcMs : 0;
        _clockBootMonotonic = found ? *monotonicMs : 0;
    }
    return found;
}

// --- capture ----------------------------------------------------------------------------------------------------

void NivaloReadingsLog::countLost(uint8_t why, const NivaloLogReading *reading, int64_t monotonicMs)
{
    if (!_gap.open)
    {
        _gap = OpenGap();
        _gap.open = true;
        _gap.number = _nextGapNumber++;
        _gap.why = why;
    }
    _gap.count++;
    const bool dated = reading != nullptr && reading->dated;
    // from: the first lost reading's time; to: the last one's (each only when it had one).
    if (_gap.count == 1U)
    {
        _gap.hasFrom = dated;
        _gap.fromMs = dated ? reading->atMs : 0;
    }
    _gap.hasTo = dated;
    _gap.toMs = dated ? reading->atMs : 0;
    // Written when it opens, at the first loss of every run (a board that wakes for less than a minute), and
    // whenever its count has doubled, at least a minute after the last time.
    if (_gap.count == 1U || !_gapWrittenThisRun ||
        (_gap.count >= 2U * _gap.persistedCount && monotonicMs - _gap.persistedAtMs >= GapPersistMs))
        persistGap(monotonicMs);
}

void NivaloReadingsLog::persistGap(int64_t monotonicMs)
{
    if (_status != NIVALO_LOG_READY || !writeOpenGap()) return;
    _gap.persistedCount = _gap.count;
    _gap.persistedAtMs = monotonicMs;
    _gapWrittenThisRun = true;
}

bool NivaloReadingsLog::hasRoom(size_t bytes) const
{
    if (roomInHead(bytes, false)) return true;
    const size_t keep = (_undatedThisBoot && !_clockWritten) ? ClockRecordBytes : 0U;
    return !ringFull() && HeaderBytes + bytes + keep <= Sector;
}

// The open gap goes into the ring once there is room for it and a reading behind it.
bool NivaloReadingsLog::closeGap(size_t following)
{
    if (!_gap.open) return true;
    if (_readingLimit > 0U && _liveReadings >= _readingLimit) return false;
    if (!roomInHead(32U + following, false) && !hasRoom(32U + following)) return false;
    uint8_t payload[22];
    gapPayload(payload, _gap.number, _gap.count, _gap.why, _gap.hasFrom, _gap.fromMs, _gap.hasTo, _gap.toMs);
    if (!appendRing(REC_GAP, (uint8_t)((_gap.hasFrom ? GapFrom : 0U) | (_gap.hasTo ? GapTo : 0U)), payload,
                    sizeof(payload)))
        return false;
    _headCount += _gap.count;
    _liveGaps += 1U;
    if (_gap.number > _ringGapMax) _ringGapMax = _gap.number;
    _gap = OpenGap();
    return true;
}

void NivaloReadingsLog::settle(int64_t monotonicMs)
{
    if (_status == NIVALO_LOG_READY && _gap.open && _gap.count != _gap.persistedCount) persistGap(monotonicMs);
}

void NivaloReadingsLog::maintain(int64_t monotonicMs)
{
    if (_status != NIVALO_LOG_READY) return;
    // The clock record, tried again at most once a second while readings of this run wait for it.
    if (_clockKnown && _undatedThisBoot && !_clockWritten && monotonicMs - _clockTriedMs >= ClockRetryMs)
        writeClock(monotonicMs);
    if (!_gap.open) return;
    if (!closeGap(64U) && _gap.count > _gap.persistedCount && _gap.count >= 2U * _gap.persistedCount &&
        monotonicMs - _gap.persistedAtMs >= GapPersistMs)
        persistGap(monotonicMs);
}

NivaloLogCapture NivaloReadingsLog::capture(const NivaloLogReading &input, int64_t monotonicMs)
{
    if (input.name == nullptr || input.name[0] == '\0' || strlen(input.name) > 64U || input.text == nullptr ||
        input.textLength > 512U || (input.unit != nullptr && strlen(input.unit) > 32U) || input.atMs < 0 ||
        (uint64_t)input.atMs > MaxMs48)
        return NIVALO_LOG_REFUSED;
    if (_status == NIVALO_LOG_BLANK && !startLog()) return NIVALO_LOG_REFUSED;
    if (_status != NIVALO_LOG_READY || _otherIdentity) return NIVALO_LOG_REFUSED;
    NivaloLogReading reading = input;
    // Taken while the clock wasn't valid, after it was in this run: dated by the last valid clock.
    if (!reading.dated && _clockKnown)
    {
        reading.dated = true;
        reading.atMs = _clockUtcMs - (_clockMonotonicMs - input.atMs);
        if (reading.atMs < 0) reading.atMs = 0;
    }
    if (!_hasStream)
    {
        _random(_stream, 16);
        _stream[6] = (uint8_t)((_stream[6] & 0x0FU) | 0x40U);
        _stream[8] = (uint8_t)((_stream[8] & 0x3FU) | 0x80U);
        _hasStream = true;
        if (!writeStream())
        {
            _hasStream = false;
            return NIVALO_LOG_REFUSED;
        }
    }
    if (!reading.dated) _undatedThisBoot = true;
    const size_t nameLength = strlen(reading.name);
    const size_t unitLength = reading.unit != nullptr ? strlen(reading.unit) : 0U;
    uint8_t payload[MaxPayload];
    put48(payload, (uint64_t)reading.atMs);
    payload[6] = (uint8_t)nameLength;
    payload[7] = (uint8_t)unitLength;
    put16(payload + 8, (uint16_t)reading.textLength);
    memcpy(payload + 10, reading.name, nameLength);
    if (unitLength > 0U) memcpy(payload + 10 + nameLength, reading.unit, unitLength);
    memcpy(payload + 10 + nameLength + unitLength, reading.text, reading.textLength);
    const size_t length = 10U + nameLength + unitLength + reading.textLength;
    const size_t need = align4(RecordOverhead + length);
    // The gap goes in after the readings stored before it, and before this one.
    if (_gap.open && !closeGap(need))
    {
        countLost(_gap.why, &reading, monotonicMs);
        return _status == NIVALO_LOG_READY ? NIVALO_LOG_COUNTED : NIVALO_LOG_REFUSED;
    }
    if (_readingLimit > 0U && _liveReadings >= _readingLimit)
    {
        countLost(NIVALO_LOG_WHY_FULL, &reading, monotonicMs);
        return NIVALO_LOG_COUNTED;
    }
    // A reading of this run in a sector that started in another: a boot record first, in the same room as the
    // reading. A new sector's header says the run itself; with neither, the reading is lost (`full`), never stored
    // under another run.
    if (!_bootWritten && _hasHead && _headBoot != _boot)
    {
        if (roomInHead(need + BootRecordBytes, false))
        {
            uint8_t boot[4];
            put32(boot, _boot);
            if (!appendRing(REC_BOOT, 0U, boot, sizeof(boot)))
            {
                countLost(NIVALO_LOG_WHY_STORAGE, &reading, monotonicMs);
                return _status == NIVALO_LOG_READY ? NIVALO_LOG_COUNTED : NIVALO_LOG_REFUSED;
            }
            _headBoot = _boot;
            _bootWritten = true;
        }
        else if (!ringFull())
        {
            _headClosed = true;
        }
        else
        {
            countLost(NIVALO_LOG_WHY_FULL, &reading, monotonicMs);
            return _status == NIVALO_LOG_READY ? NIVALO_LOG_COUNTED : NIVALO_LOG_REFUSED;
        }
    }
    const uint8_t flags = (uint8_t)((reading.dated ? ReadingDated : 0U) | (reading.raw ? ReadingRaw : 0U));
    if (!appendRing(REC_READING, flags, payload, length))
    {
        if (_status != NIVALO_LOG_READY) return NIVALO_LOG_REFUSED;
        countLost(roomInHead(need, false) || !ringFull() ? NIVALO_LOG_WHY_STORAGE : NIVALO_LOG_WHY_FULL, &reading,
                  monotonicMs);
        return _status == NIVALO_LOG_READY ? NIVALO_LOG_COUNTED : NIVALO_LOG_REFUSED;
    }
    _headCount += 1U;
    _liveReadings += 1U;
    return NIVALO_LOG_STORED;
}

void NivaloReadingsLog::clock(int64_t utcMs, int64_t monotonicMs)
{
    _clockUtcMs = utcMs;
    _clockMonotonicMs = monotonicMs;
    if (_clockKnown) return;
    _clockKnown = true;
    _clockFirstUtcMs = utcMs;
    _clockFirstMonotonicMs = monotonicMs;
    writeClock(monotonicMs);
}

// The clock record: the run's first valid clock, which dates the readings stored before it.
void NivaloReadingsLog::writeClock(int64_t monotonicMs)
{
    if (_status != NIVALO_LOG_READY || !_undatedThisBoot || _clockWritten) return;
    _clockTriedMs = monotonicMs;
    uint8_t payload[16];
    put32(payload, _boot);
    put48(payload + 4, (uint64_t)_clockFirstUtcMs);
    put48(payload + 10, (uint64_t)_clockFirstMonotonicMs);
    if (appendRing(REC_CLOCK, 0U, payload, sizeof(payload), true)) _clockWritten = true;
    _clockBootKnown = false;
}

// --- batches ----------------------------------------------------------------------------------------------------

size_t NivaloReadingsLog::gapBody(uint32_t n, uint64_t total, uint32_t count, uint8_t why, bool hasFrom, int64_t fromMs,
                                  bool hasTo, int64_t toMs, char *body, size_t capacity) const
{
    char stream[37];
    uuidText(_stream, stream);
    NivaloJsonWriter writer(body, capacity);
    writer.beginObject();
    writer.key("stream");
    writer.string(stream);
    writer.key("n");
    writer.uint(n);
    writer.key("total");
    writer.uint(total);
    writer.key("gap");
    writer.beginObject();
    writer.key("count");
    writer.uint(count);
    writer.key("why");
    writer.string(nivaloLogWhyName(why));
    // With both known, from is the earlier and to the later (19.2 step 3).
    int64_t first = fromMs;
    int64_t last = toMs;
    if (hasFrom && hasTo && first > last)
    {
        first = toMs;
        last = fromMs;
    }
    char at[NivaloV11::UtcCapacity];
    if (hasFrom && formatTime(first, at, sizeof(at)))
    {
        writer.key("from");
        writer.string(at);
    }
    if (hasTo && formatTime(last, at, sizeof(at)))
    {
        writer.key("to");
        writer.string(at);
    }
    writer.endObject();
    writer.endObject();
    return writer.failed() ? 0U : writer.length();
}

// Builds the batch that starts at from. seal: decides where it ends (the longest prefix that fits), *count its
// readings; else rebuilds the batch that ends at end. *unreadable: an entry it holds doesn't check any more.
bool NivaloReadingsLog::buildBody(uint32_t n, uint64_t total, Position from, Position end, char *body, size_t capacity,
                                  size_t *length, uint32_t *count, bool seal, bool *unreadable)
{
    *unreadable = false;
    *length = 0U;
    Entry *entry = newEntry();
    if (entry == nullptr) return false;
    Position cursor = from;
    // The boot of each reading: its sector's header, then boot records.
    uint32_t boot = 0U;
    uint32_t bootSeq = 0U;
    auto bootOf = [&](const Entry &e) {
        if (e.at.seq != bootSeq)
        {
            bootSeq = e.at.seq;
            uint8_t h[32];
            boot = readHeader(ringSector(bootSeq), h) ? get32(h + 24) : 0U;
            // Boot records between the sector's start and this entry.
            Position scan;
            scan.seq = bootSeq;
            scan.offset = (uint16_t)HeaderBytes;
            Entry *probe = newEntry();
            if (probe != nullptr)
            {
                while (scan.seq == bootSeq && (scan.offset < e.at.offset) && nextEntry(&scan, probe))
                {
                    if (probe->at.seq != bootSeq || probe->at.offset >= e.at.offset) break;
                    if (probe->kind == Entry::BOOT) boot = probe->boot;
                }
                delete probe;
            }
        }
        return boot;
    };
    auto before = [&](const Position &p) {
        return p.seq < end.seq || (p.seq == end.seq && p.offset < end.offset);
    };

    // The first entry decides the kind of batch.
    bool found = false;
    while (nextEntry(&cursor, entry))
    {
        if (!seal && !before(entry->at)) break;
        if (entry->kind == Entry::BOOT)
        {
            boot = entry->boot;
            bootSeq = entry->at.seq;
            continue;
        }
        if (entry->kind == Entry::CLOCK) continue;
        found = true;
        break;
    }
    if (!found)
    {
        delete entry;
        return false;
    }
    _builtReadings = 0U;
    _builtGaps = 0U;
    if (entry->kind == Entry::GAP)
    {
        *count = entry->count;
        const Position last = entry->next;
        const uint64_t batchTotal = seal ? _erasedTotal + entry->count : total;
        if (!seal && entry->synthetic) *unreadable = true;
        // A gap whose times (those the body writes) a kept clock put ahead of the valid clock waits, as a reading does.
        if (seal && ((entry->hasFrom && formattable(entry->fromMs) && waitsForClock(entry->fromMs, _sealLatestMs)) ||
                     (entry->hasTo && formattable(entry->toMs) && waitsForClock(entry->toMs, _sealLatestMs))))
        {
            delete entry;
            return false;
        }
        *length = gapBody(n, batchTotal, entry->count, entry->why, entry->hasFrom, entry->fromMs, entry->hasTo,
                          entry->toMs, body, capacity);
        _builtGaps = 1U;
        if (seal)
        {
            _seal.end = last;
            _sealGapMax = entry->synthetic ? 0U : entry->number;
        }
        delete entry;
        return *length > 0U;
    }

    // Readings: the first one's time.
    auto timeOf = [&](const Entry &e, uint32_t entryBoot, int64_t *ms) {
        if (e.dated)
        {
            *ms = e.timeMs;
            return 1;
        }
        int64_t utc = 0;
        int64_t mono = 0;
        if (findClock(e.at, entryBoot, &utc, &mono))
        {
            *ms = utc - (mono - e.timeMs);
            return 1;
        }
        // Not dated yet: this boot may still learn its time; an ended boot never will.
        return entryBoot == _boot ? 0 : -1;
    };
    uint32_t firstBoot = bootOf(*entry);
    int64_t firstMs = 0;
    const int dating = timeOf(*entry, firstBoot, &firstMs);
    if (dating == 0)
    {
        delete entry;
        return false;
    }
    if (dating < 0)
    {
        // Undated readings of an ended boot: one gap `clock` of the run of them, in their place.
        uint32_t run = 0U;
        Position runEnd = entry->next;
        do
        {
            if (entry->kind == Entry::BOOT)
            {
                if (entry->boot != firstBoot) break;
                continue;
            }
            if (entry->kind == Entry::CLOCK) continue;
            if (entry->kind != Entry::READING || entry->dated || bootOf(*entry) != firstBoot) break;
            if (!seal && !before(entry->at)) break;
            run++;
            runEnd = entry->next;
        } while (nextEntry(&cursor, entry));
        *count = run;
        _builtReadings = run;
        const uint64_t batchTotal = seal ? _erasedTotal + run : total;
        *length = gapBody(n, batchTotal, run, NIVALO_LOG_WHY_CLOCK, false, 0, false, 0, body, capacity);
        if (seal)
        {
            _seal.end = runEnd;
            _sealGapMax = 0U;
        }
        delete entry;
        return *length > 0U;
    }

    // Rows: written behind room for the head of the body, which is put in front of them at the end.
    const size_t limit = bodyLimit() < capacity ? bodyLimit() : capacity;
    const size_t headRoom = 128U;
    if (capacity < headRoom + 64U)
    {
        delete entry;
        return false;
    }
    char stream[37];
    uuidText(_stream, stream);
    size_t rowsLength = 0U;
    uint32_t rows = 0U;
    Position rowsEnd = from;
    char head[headRoom];
    auto headFor = [&](uint64_t batchTotal) {
        NivaloJsonWriter writer(head, sizeof(head));
        writer.beginObject();
        writer.key("stream");
        writer.string(stream);
        writer.key("n");
        writer.uint(n);
        writer.key("total");
        writer.uint(batchTotal);
        writer.key("rows");
        writer.beginArray();
        // The writer closes nothing: the head ends with "[".
        return writer.failed() ? 0U : writer.length();
    };
    bool first = true;
    for (;;)
    {
        if (!first)
        {
            if (!nextEntry(&cursor, entry)) break;
            if (!seal && !before(entry->at)) break;
            if (entry->kind == Entry::BOOT)
            {
                boot = entry->boot;
                bootSeq = entry->at.seq;
                continue;
            }
            if (entry->kind == Entry::CLOCK) continue;
        }
        if (entry->kind != Entry::READING)
        {
            if (!seal && entry->synthetic) *unreadable = true;
            break;
        }
        int64_t ms = firstMs;
        if (!first && timeOf(*entry, bootOf(*entry), &ms) <= 0) break;
        if (rows >= MaxRows) break;
        char time[NivaloV11::UtcCapacity];
        if (!formatTime(ms, time, sizeof(time)))
        {
            // A time no batch can write (outside the range 4.1 allows): the batch ends before it, and a batch of its
            // own counts it in a gap `clock` in its place.
            if (rows > 0U) break;
            *count = 1U;
            _builtReadings = 1U;
            *length = gapBody(n, seal ? _erasedTotal + 1U : total, 1U, NIVALO_LOG_WHY_CLOCK, false, 0, false, 0, body,
                              capacity);
            if (seal)
            {
                _seal.end = entry->next;
                _sealGapMax = 0U;
            }
            delete entry;
            return *length > 0U;
        }
        // A new batch ends before a time a kept clock put ahead of the valid clock; when it is the first, the batch
        // waits.
        if (seal && waitsForClock(ms, _sealLatestMs))
        {
            if (rows == 0U)
            {
                delete entry;
                return false;
            }
            break;
        }
        // The row, behind those before it.
        char *at = body + headRoom + rowsLength;
        const size_t room = capacity - headRoom - rowsLength;
        const size_t comma = rows > 0U ? 1U : 0U;
        if (comma > 0U && room > 0U) at[0] = ',';
        NivaloJsonWriter row(at + comma, room > comma ? room - comma : 0U);
        row.beginObject();
        row.key("at");
        row.string(time);
        row.key("name");
        row.string(entry->name, entry->nameLength);
        if (entry->raw)
        {
            row.key("raw");
            row.string(entry->text, entry->textLength);
        }
        else
        {
            row.key("value");
            row.raw(entry->text, entry->textLength);
        }
        if (entry->unitLength > 0U)
        {
            row.key("unit");
            row.string(entry->unit, entry->unitLength);
        }
        row.endObject();
        const size_t headLength = headFor(seal ? _erasedTotal + rows + 1U : total);
        const size_t whole = headLength + rowsLength + comma + row.length() + 2U;
        if (row.failed() || headLength == 0U || whole > limit)
        {
            if (rows == 0U)
            {
                // A reading no batch can carry: one gap `size` in its place.
                *count = 1U;
                _builtReadings = 1U;
                const uint64_t sizeTotal = seal ? _erasedTotal + 1U : total;
                *length = gapBody(n, sizeTotal, 1U, NIVALO_LOG_WHY_SIZE, true, ms, true, ms, body, capacity);
                if (seal)
                {
                    _seal.end = entry->next;
                    _sealGapMax = 0U;
                }
                delete entry;
                return *length > 0U;
            }
            break;
        }
        rowsLength += comma + row.length();
        rows++;
        rowsEnd = entry->next;
        first = false;
    }
    delete entry;
    *count = rows;
    _builtReadings = rows;
    const uint64_t batchTotal = seal ? _erasedTotal + rows : total;
    const size_t headLength = headFor(batchTotal);
    if (headLength == 0U || headLength + rowsLength + 2U > capacity) return false;
    memmove(body + headLength, body + headRoom, rowsLength);
    memcpy(body, head, headLength);
    body[headLength + rowsLength] = ']';
    body[headLength + rowsLength + 1U] = '}';
    *length = headLength + rowsLength + 2U;
    if (*length < capacity) body[*length] = '\0';
    if (seal)
    {
        _seal.end = rowsEnd;
        _sealGapMax = 0U;
    }
    return true;
}

bool NivaloReadingsLog::batch(char *body, size_t capacity, NivaloLogBatch *out, int64_t latestMs)
{
    if (!pending() || body == nullptr || out == nullptr) return false;
    _sealLatestMs = latestMs;
    size_t length = 0U;
    uint32_t count = 0U;
    bool unreadable = false;
    // Memory short or a read that failed is no damage: nothing is sent or sealed, and it is tried again later.
    _short = false;
    _readFailed = false;
    if (_hasSeal)
    {
        // The batch on the way, built again from its entries: the same n and total until a receipt covers it.
        const bool built = buildBody(_seal.n, _seal.total, _tail, _seal.end, body, capacity, &length, &count, false,
                                     &unreadable);
        if (_short || _readFailed) return false;
        if (!built || unreadable || count != _seal.count)
        {
            length = gapBody(_seal.n, _seal.total, _seal.count, NIVALO_LOG_WHY_STORAGE, false, 0, false, 0, body, capacity);
            if (length == 0U) return false;
        }
        out->n = _seal.n;
        out->total = _seal.total;
        out->length = length;
        return true;
    }
    if (_gap.open) (void)closeGap(0U);
    Position end;
    end.seq = 0xFFFFFFFFU;
    if (!buildBody(_erased + 1U, 0U, _tail, end, body, capacity, &length, &count, true, &unreadable) || _short ||
        _readFailed)
        return false;
    Seal seal;
    seal.n = _erased + 1U;
    seal.total = _erasedTotal + count;
    seal.end = _seal.end;
    seal.count = count;
    seal.bodyLength = (uint16_t)length;
    seal.bodyCrc = nivaloCrc32((const uint8_t *)body, length);
    const uint32_t gapMax = _sealGapMax;
    _seal = seal;
    // The seal stands before the batch is first sent.
    if (!writeSealRecord()) return false;
    _hasSeal = true;
    _sealGapMax = gapMax;
    _sealReadings = _builtReadings;
    _sealGaps = _builtGaps;
    out->n = _seal.n;
    out->total = _seal.total;
    out->length = length;
    return true;
}

NivaloLogReceipt NivaloReadingsLog::receipt(const char *stream, uint32_t through)
{
    uint8_t named[16];
    if (_status != NIVALO_LOG_READY || !_hasStream || _otherIdentity || !uuidBytes(stream, named) ||
        memcmp(named, _stream, 16) != 0)
        return NIVALO_LOG_RECEIPT_IGNORED;
    if (!_hasSeal) return through < _erased ? NIVALO_LOG_RECEIPT_POLL : NIVALO_LOG_RECEIPT_KEPT;
    if (through >= _seal.n)
    {
        const uint32_t erased = _erased;
        const uint64_t erasedTotal = _erasedTotal;
        const Position tail = _tail;
        const uint32_t gaps = _gapsThrough;
        _erased = _seal.n;
        _erasedTotal = _seal.total;
        _tail = _seal.end;
        if (_sealGapMax > _gapsThrough) _gapsThrough = _sealGapMax;
        // The checkpoint decides: before it the batch is still on the way, after it erased.
        if (!writeCheckpoint())
        {
            _erased = erased;
            _erasedTotal = erasedTotal;
            _tail = tail;
            _gapsThrough = gaps;
            return NIVALO_LOG_RECEIPT_FAILED;
        }
        _hasSeal = false;
        _liveReadings = _liveReadings >= _sealReadings ? _liveReadings - _sealReadings : 0U;
        _liveGaps = _liveGaps >= _sealGaps ? _liveGaps - _sealGaps : 0U;
        _sealReadings = 0U;
        _sealGaps = 0U;
        return NIVALO_LOG_RECEIPT_ERASED;
    }
    if (through < _erased) return NIVALO_LOG_RECEIPT_POLL;
    return NIVALO_LOG_RECEIPT_KEPT;
}

NivaloLogSpool NivaloReadingsLog::spool() const
{
    NivaloLogSpool spool;
    if (_status != NIVALO_LOG_READY || !_hasStream || _otherIdentity) return spool;
    spool.exists = true;
    uuidText(_stream, spool.stream);
    spool.erased = _erased;
    spool.total = _erasedTotal;
    return spool;
}
