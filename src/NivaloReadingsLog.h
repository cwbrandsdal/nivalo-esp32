#ifndef NIVALO_READINGS_LOG_H
#define NIVALO_READINGS_LOG_H

// The readings log in flash, format 1 (specs/cloud-mqtt-v1.1.md section 19, protocol v1.2): readings the device can't
// send live, kept in order until a receipt covers them. Arduino-free; the host tests run it on a model of NOR flash
// that cuts the power at any write or erase.
//
// WHERE. The partition named `spiffs` (data, subtype 0x82), all of it, in 4 KiB sectors. Sectors 0 and 1 are the two
// control sectors; sectors 2 to N-1 are the ring (30 in 128 KiB). The ring holds readings, gaps, boot and clock
// records; a control sector holds the stream, the checkpoint, the seal on its way, the open gap and intents. Nothing
// is written before the first reading that must be stored.
//
// WHOSE IT IS. A sector is blank (all 0xFF), ours (a header that checks, format 1) or other. The partition is ours
// when no sector is other, except one that a record of ours explains: the target of the current control sector's last
// intent not yet done (an erase cut short, a header half written), or a log being started: everything blank except
// the first 32 bytes of sector 0, which hold the magic `NVRD` complete (anything behind it in the 32 bytes), or the
// magic unfinished (every bit set that is set in `NVRD`) with the rest of the 32 bytes blank. Anything else (SPIFFS,
// LittleFS, FAT, unknown data, a damaged header nothing explains) means the partition is the sketch's: nothing is
// written, erased or sent. A header of ours with another format is left alone too: an SDK writes, erases or sends
// nothing in a log of a format it doesn't know. Format 1 may be written while an update is on trial (11.5 step 4); a
// later format waits for the confirmation. The whole partition is checked blank again right before the first header
// is written, and before every write or erase the current control header and the target are read again (a target
// whose header is blank must be blank throughout, unless the last intent names it), and a start-over checks every
// sector before its intent: a sketch that formats the partition before Nivalo.begin() (every file system writes its
// first blocks first) is noticed before anything of ours touches it. A format running at the same moment as a write
// of ours isn't: a sketch with files of its own begins its file system before Nivalo.begin(). A read that fails while
// the log is opened means no log until the next start, and nothing written.
//
// HEADERS (32 bytes; the 4-byte magic is written first and alone, then bytes 4-31):
//   0-3    magic "NVRD"
//   4      format, 1
//   5      kind: 1 control, 2 ring
//   6-7    reserved, 0xFF
//   8-15   log id: random, new whenever the log starts over
//   16-19  control sequence, or ring sequence (1, 2, 3, ... in ring order: sequence s is sector 2 + (s - 1) % ring)
//   20-23  ring: the readings taken into the stream before this sector, lost ones included (u32); control: 0xFF
//   24-27  ring: the run this sector starts in (every open() is a run: one above the highest the flash names);
//          control: 0xFF
//   28-31  CRC-32 of bytes 0-27
//
// RECORDS, 4-byte aligned after the header (padding stays 0xFF): length u16 (header, payload and CRC), type u8,
// flags u8, payload, CRC-32 of everything before it. Little-endian. Times are u48 ms: UTC since 1970, or since boot
// for a reading taken before the clock was valid.
//   ring     reading     18 + name + unit + text  time, the lengths of name, unit and text, then name, unit, and the
//                                                 value as the decimal text the live path sends, or raw (flag)
//   ring     gap         32   number, count, why, from, to (each only when known, flags)
//   ring     boot        12   the run: the readings after it are of this run
//   ring     clock       24   run, UTC at ms since its start: dates that run's undated readings; only a run's first
//                             counts
//   control  stream      40   stream (all zero: none chosen yet), device ID
//   control  checkpoint  32   erased n, total through it, the tail (ring sequence and offset of the oldest live
//                             entry), the highest gap number behind the tail
//   control  seal        36   n, total, end of the batch, readings it holds, body length and CRC-32
//   control  open gap    32   as a gap: the gap still counting while the ring is full
//   control  intent      16   take ring sector i as sequence s; wipe sector j; swap to control sector j as sequence
//                             k, only ever in the sector's last 16 bytes
//                        24   start over with log id x
//   control  done        8    the wipe named by the intent before it is done
//
// WHAT DECIDES. A reading is stored once its record checks. A batch exists once its seal checks; it is sent only
// after that. A receipt counts once its checkpoint checks, and only then is a ring sector free. A gap is closed once a
// ring gap with the open gap's number checks. A ring sector is taken with intent, erase, magic, header (the erase is
// done every time, also on a sector that reads blank: an erase cut short can read 0xFF and not hold). A control
// sector counts once it has a checkpoint: when the current one is full, the other gets intent, erase, header, the
// present state (stream, the open gap, the seal) and, last, the checkpoint. Starting over (a new claim, a reset of the
// identity, storage gone for good) is an intent, then erasing the ring and the other control sector, the new log's
// control sector there (stream, checkpoint), an intent to wipe the old control sector, its erase, and done. After a
// cut the device finds the state before or after each step.
//
// After a restart the log goes on in the head sector when everything behind its last good record is blank, else in a
// new sector; the records that still check behind a damaged one there (found in steps of four bytes) are counted with
// it, so the next sector's header counts them. A control sector goes on behind what a cut left (its next record is
// found by its CRC). In a closed sector a record that doesn't check becomes one gap `storage` in its place, counted
// from the next sector's header. The seal fixes n, total and which readings the batch holds; the body is built from
// them again by the rules of format 1. If its entries no longer check, the same n and total go out as a gap `storage`
// with the seal's count; if they check but build another body (a later SDK writes a number differently), what they
// build now goes out: the server knows a batch by its number. Memory short or a read that fails while a batch is
// built is no damage: nothing is sent or sealed, and it is tried again later.
//
// ROOM KEPT. From a run's first undated reading on, the head keeps 24 bytes for its clock record, so a full ring
// still learns the time; the record is tried again at most once a second until it stands. A reading of a new run goes
// in only with its boot record in front of it, or first in a new sector (whose header names the run); with neither,
// it is lost (`full`), never stored under another run. A reading taken while the clock isn't valid, after it was in
// this run, is dated by the last valid clock. The last 16 bytes of a control sector are the swap intent's, and
// nothing else is written there; every other control record goes below them, and when one doesn't fit the swap comes
// first (the state it copies, 140 bytes at most, fits an empty sector). The swap intent's bytes are the same every
// time (target and sequence follow from the full sector), so one a cut tore is written again whole at the next swap.
// One intent at a time: a ring intent is done at once, in the same call, and a ring sector whose taking a cut stopped
// is erased at the next start (and before a swap) unless it reads blank, so no later intent has to explain it. So
// after a cut the current control sector's last intent, if not done, is the only thing to finish: an unfinished swap,
// start-over or wipe is finished at the next start (a start-over erases in sector order and checks each sector first:
// blank, ours, or the first that is neither with only blank ones before it, the one its cut came in; a pass that only
// reads comes first, and a second such sector, or one behind a sector that isn't blank, erases nothing). The open gap
// is written when it opens, at the first loss of every run (a board that wakes for less than a minute), and whenever
// its count has doubled, at least a minute after the last time; within a minute a burst of losses can go uncounted by
// a power cut.
//
// SIZES. A ring sector takes 4,064 bytes of records: about 3,800 readings of 32 bytes in 128 KiB (2.6 days at one
// value a minute, 6.3 hours at ten). Each batch puts a seal and a checkpoint in the control sector, 68 bytes. Times in
// a batch are written without a fraction when their milliseconds are zero (4.1 allows both).
// ERASES. In the ring one per sector of new readings once the ring has gone round, in the service task, while new
// readings wait in RAM; in the control sectors one per about 59 batches. Each takes about 45 ms (up to 400 ms on a
// slow chip), and code in flash stops on both cores meanwhile. WEAR. A year of ten values a minute, offline half the
// time: about 690 erases per ring sector; a connection lost every two minutes, day and night, makes about 2,200 per
// control sector. Both against a rated 100,000.
//
// A thinned reading (keepReadings) isn't part of the stream: telemetry() returns false for it.

#include <stddef.h>
#include <stdint.h>

// A partition in whole sectors of NivaloLogFlash::SectorBytes. write() only clears bits, as NOR flash does.
class NivaloLogFlash
{
public:
    static const uint32_t SectorBytes = 4096U;
    virtual ~NivaloLogFlash() {}
    virtual uint32_t sectors() const = 0;
    virtual bool read(uint32_t address, void *data, size_t length) = 0;
    virtual bool write(uint32_t address, const void *data, size_t length) = 0;
    virtual bool erase(uint32_t sector) = 0;
};

enum NivaloLogStatus : uint8_t
{
    // Blank: nothing stored yet; the first reading that must be stored starts the log.
    NIVALO_LOG_BLANK = 0,
    NIVALO_LOG_READY,
    // The partition holds something else (or a format this SDK doesn't know): never touched.
    NIVALO_LOG_NOT_OURS,
    // Too small, or the flash couldn't be read.
    NIVALO_LOG_UNUSABLE
};

enum NivaloLogWhy : uint8_t
{
    NIVALO_LOG_WHY_FULL = 1,
    NIVALO_LOG_WHY_CLOCK = 2,
    NIVALO_LOG_WHY_STORAGE = 3,
    NIVALO_LOG_WHY_SIZE = 4
};
const char *nivaloLogWhyName(uint8_t why);

// A reading as the reporter hands it over: the value as the decimal text the live path sends, or raw text.
struct NivaloLogReading
{
    // false: atMs is ms since boot (the clock wasn't valid when it was taken).
    bool dated = false;
    int64_t atMs = 0;
    const char *name = nullptr;
    // NULL or empty: no unit.
    const char *unit = nullptr;
    const char *text = nullptr;
    size_t textLength = 0U;
    bool raw = false;
};

enum NivaloLogCapture : uint8_t
{
    NIVALO_LOG_STORED = 0,
    // Counted in a gap (the ring is full, or the write failed).
    NIVALO_LOG_COUNTED,
    // Not ours, unusable, or not a valid reading: neither stored nor counted.
    NIVALO_LOG_REFUSED
};

struct NivaloLogSpool
{
    // A stream exists (spool goes in polls only then).
    bool exists = false;
    char stream[37] = {0};
    uint32_t erased = 0U;
    uint64_t total = 0U;
};

struct NivaloLogBatch
{
    uint32_t n = 0U;
    uint64_t total = 0U;
    size_t length = 0U;
};

enum NivaloLogReceipt : uint8_t
{
    // Not this stream (or no log): no effect.
    NIVALO_LOG_RECEIPT_IGNORED = 0,
    // The batch on the way was erased: the next may be sealed.
    NIVALO_LOG_RECEIPT_ERASED,
    // Kept: sent again on its schedule.
    NIVALO_LOG_RECEIPT_KEPT,
    // Below what the device erased: the server knows less (18.4); poll at once.
    NIVALO_LOG_RECEIPT_POLL,
    // The checkpoint couldn't be written: kept, as before.
    NIVALO_LOG_RECEIPT_FAILED
};

class NivaloReadingsLog
{
public:
    // Fills data with random bytes: log ids and streams.
    typedef void (*Random)(uint8_t *data, size_t length);

    NivaloReadingsLog(NivaloLogFlash &flash, Random random);

    // Reads the partition at start: whose it is, the current control sector, the ring. Finishes an unfinished swap,
    // start-over or wipe. deviceId is the present identity (a UUID). Every open() is a run of its own: its number is
    // one above the highest the flash names (ring headers, boot and clock records), so two starts without a network
    // never share one.
    NivaloLogStatus open(const char *deviceId);
    uint32_t run() const { return _boot; }
    NivaloLogStatus status() const { return _status; }
    // The log is of another identity (a claim or a reset that a restart cut short): start over before anything is
    // sent. Only meaningful while READY.
    bool otherIdentity() const { return _otherIdentity; }

    // A reading the device can't hand to the live connection (19.2 step 1). monotonicMs: ms since boot now.
    NivaloLogCapture capture(const NivaloLogReading &reading, int64_t monotonicMs);
    // The clock is valid: utcMs at monotonicMs (every pass while it is). The run's first call dates the readings
    // stored before it (the clock record); a reading taken later while the clock isn't valid gets its time from the
    // last call.
    void clock(int64_t utcMs, int64_t monotonicMs);
    // Persists the open gap when due (when its count has doubled, at least a minute after the last time), and tries
    // the clock record again (at most once a second) while readings of this run wait for it.
    void maintain(int64_t monotonicMs);
    // Before a planned restart or a sleep: the open gap's count into flash now, whatever maintain() would wait for.
    void settle(int64_t monotonicMs);

    // Something to send: a batch sealed, an entry in the ring, or the open gap (known in RAM, no flash read).
    bool pending() const
    {
        return _status == NIVALO_LOG_READY && _hasStream && !_otherIdentity &&
               (_hasSeal || _gap.open || _liveReadings > 0U || _liveGaps > 0U);
    }
    // The batch on the way: the sealed one built again, or a new one sealed now (its seal durable before it
    // returns). False when nothing can be sent (empty, waiting for the clock, a write failed, memory short or a read
    // failed: then it is tried again later). body gets the payload. latestMs is the board's valid clock now: a new
    // batch carries no time a kept clock put ahead of it (at most NivaloKeptClock::MostOffMs, 19.2 step 2), which
    // waits until the clock has got there; a time further ahead goes as before.
    bool batch(char *body, size_t capacity, NivaloLogBatch *out, int64_t latestMs = INT64_MAX);
    bool sealed() const { return _hasSeal; }
    // A `saved` of the present connection (the caller checks that) for stream through.
    NivaloLogReceipt receipt(const char *stream, uint32_t through);
    NivaloLogSpool spool() const;

    // A new identity: the old one's readings and stream are erased before it sends anything, and the new one starts
    // without a stream (chosen at its first stored reading; stream, when given, is used instead). Until the new
    // log's checkpoint stands the log is the other identity's (otherIdentity()), also when this returns false:
    // nothing is stored, sent or named, and the next start finishes it.
    bool startOver(const char *deviceId, const char *stream = nullptr);

    // Test hooks: a ring that holds at most this many readings (0: no limit beyond its bytes); a stream, erased number
    // and total to begin a new log with; the which-th allocation of an entry from now fails.
    void limitReadings(uint32_t readings) { _readingLimit = readings; }
    void failAllocation(uint32_t which) { _failAllocation = which; }
    void beginWith(const char *stream, uint32_t erased, uint64_t total);
    // The ring's sequence and offset of the head (append position), for tests.
    uint32_t headSequence() const { return _headSeq; }
    uint32_t liveReadings() const { return _liveReadings; }
    // The open gap's count not yet in flash: what a power cut now would lose of it.
    uint32_t unpersistedLoss() const { return _gap.open ? _gap.count - _gap.persistedCount : 0U; }

    struct Position
    {
        uint32_t seq = 0U;
        uint16_t offset = 0U;
    };
    struct Entry
    {
        enum Kind : uint8_t
        {
            NONE = 0,
            READING,
            GAP,
            BOOT,
            CLOCK
        } kind = NONE;
        Position at;   // where the record starts
        Position next; // where the next one starts
        // reading
        bool dated = false;
        int64_t timeMs = 0;
        uint32_t boot = 0U;
        bool raw = false;
        uint8_t nameLength = 0U;
        uint8_t unitLength = 0U;
        uint16_t textLength = 0U;
        char name[65] = {0};
        char unit[33] = {0};
        char text[513] = {0};
        // gap
        uint32_t number = 0U;
        uint8_t why = 0U;
        uint32_t count = 0U;
        bool hasFrom = false;
        bool hasTo = false;
        int64_t fromMs = 0;
        int64_t toMs = 0;
        // clock
        int64_t clockUtcMs = 0;
        int64_t clockMonotonicMs = 0;
        // A gap `storage` made for records of a closed sector that don't check.
        bool synthetic = false;
    };

private:
    struct OpenGap
    {
        bool open = false;
        uint32_t number = 0U;
        uint8_t why = 0U;
        uint32_t count = 0U;
        bool hasFrom = false;
        bool hasTo = false;
        int64_t fromMs = 0;
        int64_t toMs = 0;
        uint32_t persistedCount = 0U;
        int64_t persistedAtMs = 0;
    };
    struct Seal
    {
        uint32_t n = 0U;
        uint64_t total = 0U;
        Position end;
        uint32_t count = 0U;
        uint16_t bodyLength = 0U;
        uint32_t bodyCrc = 0U;
    };
    enum IntentKind : uint8_t
    {
        INTENT_NONE = 0,
        INTENT_TAKE = 1,
        INTENT_SWAP = 2,
        INTENT_START_OVER = 3,
        INTENT_WIPE = 4
    };

    // --- flash access -------------------------------------------------------------------------------------------
    uint32_t sectorAddress(uint32_t sector) const { return sector * NivaloLogFlash::SectorBytes; }
    uint32_t ringSector(uint32_t seq) const { return 2U + (seq - 1U) % _ringCount; }
    bool readFlash(uint32_t address, void *data, size_t length);
    Entry *newEntry();
    bool readHeader(uint32_t sector, uint8_t header[32]);
    bool sectorBlank(uint32_t sector, uint32_t from);
    bool blankUpTo(uint32_t sector, uint32_t from, uint32_t until);
    // Blank throughout, or a header of ours.
    bool sectorOurs(uint32_t sector);
    bool writeHeader(uint32_t sector, uint8_t kind, uint32_t seq, uint32_t before, uint32_t boot);
    bool putHeader(uint32_t sector, const uint8_t header[32], bool controlExists);
    // The present control header and target's header still read as expected: else the partition is the sketch's now.
    bool guard(int target);
    bool targetFree(uint32_t sector);
    bool eraseSector(uint32_t sector);

    // --- records ------------------------------------------------------------------------------------------------
    bool appendControl(uint8_t type, uint8_t flags, const uint8_t *payload, size_t length);
    bool appendRing(uint8_t type, uint8_t flags, const uint8_t *payload, size_t length, bool clockRecord = false);
    bool writeRecord(uint32_t address, uint8_t type, uint8_t flags, const uint8_t *payload, size_t length);
    // Reads the record at sector/offset: its type, flags, payload (into buffer) and length; false at the end of the
    // records (blank) or a record that doesn't check (*damaged then).
    bool readRecord(uint32_t sector, uint32_t offset, uint8_t *type, uint8_t *flags, uint8_t *payload, size_t *length,
                    uint32_t *next, bool *damaged, uint32_t limit = NivaloLogFlash::SectorBytes);

    // --- the log ------------------------------------------------------------------------------------------------
    bool startLog();
    bool writeStream();
    bool writeCheckpoint();
    bool writeOpenGap();
    bool writeSealRecord();
    bool swapControl();
    bool finishSwap(uint32_t target, uint32_t seq);
    bool finishStartOver(const uint8_t logId[8], bool resumed);
    bool finishWipe(uint32_t target);
    bool endTake();
    bool takeNext();
    void writeClock(int64_t monotonicMs);
    void persistGap(int64_t monotonicMs);
    bool roomInHead(size_t record, bool clockRecord) const;
    bool ringFull() const;
    void countLost(uint8_t why, const NivaloLogReading *reading, int64_t monotonicMs);
    bool hasRoom(size_t bytes) const;
    bool closeGap(size_t following);
    bool scanControl(uint32_t sector, bool apply);
    bool scanRing();
    // Entries from position on, in order; false at the end of the live ring.
    bool nextEntry(Position *cursor, Entry *entry);
    bool sectorReadings(uint32_t seq, uint32_t untilOffset, uint32_t *count, bool *damaged, uint32_t *damagedAt);
    bool findClock(Position from, uint32_t boot, int64_t *utcMs, int64_t *monotonicMs);
    bool buildBody(uint32_t n, uint64_t total, Position from, Position end, char *body, size_t capacity, size_t *length,
                   uint32_t *count, bool seal, bool *unreadable);
    size_t gapBody(uint32_t n, uint64_t total, uint32_t count, uint8_t why, bool hasFrom, int64_t fromMs, bool hasTo,
                   int64_t toMs, char *body, size_t capacity) const;

    NivaloLogFlash &_flash;
    Random _random;
    NivaloLogStatus _status = NIVALO_LOG_UNUSABLE;
    bool _otherIdentity = false;
    // A read of the flash failed, an allocation failed (since open(), or since batch() began); the test hook.
    bool _readFailed = false;
    bool _short = false;
    uint32_t _failAllocation = 0U;
    uint32_t _sectors = 0U;
    uint32_t _ringCount = 0U;
    uint32_t _boot = 0U;
    char _deviceId[37] = {0};

    uint8_t _logId[8] = {0};
    uint8_t _controlHeader[32] = {0};
    uint32_t _control = 0U;
    uint32_t _controlSeq = 0U;
    uint32_t _controlEnd = 0U;
    bool _controlClosed = false;
    IntentKind _lastIntent = INTENT_NONE;
    uint32_t _intentSector = 0U;
    uint32_t _intentSeq = 0U;
    uint8_t _intentLogId[8] = {0};
    bool _sector0Dirty = false;

    uint8_t _stream[16] = {0};
    bool _hasStream = false;
    uint8_t _streamDevice[16] = {0};
    uint32_t _erased = 0U;
    uint64_t _erasedTotal = 0U;
    Position _tail;
    bool _hasSeal = false;
    Seal _seal;
    uint32_t _sealReadings = 0U;
    OpenGap _gap;
    uint32_t _nextGapNumber = 1U;

    bool _hasHead = false;
    uint32_t _headSeq = 0U;
    uint32_t _headEnd = 0U;
    bool _headClosed = false;
    uint8_t _headHeader[32] = {0};
    uint32_t _headBefore = 0U;
    uint32_t _headCount = 0U;
    uint32_t _headBoot = 0U;
    bool _bootWritten = false;
    bool _undatedThisBoot = false;
    bool _clockWritten = false;
    bool _clockKnown = false;
    int64_t _clockTriedMs = 0;
    bool _gapWrittenThisRun = false;
    // Live entries in the ring (for pending()), and those of the batch on the way; what buildBody() last built.
    uint32_t _liveReadings = 0U;
    uint32_t _liveGaps = 0U;
    uint32_t _sealGaps = 0U;
    uint32_t _builtReadings = 0U;
    uint32_t _builtGaps = 0U;
    uint32_t _readingLimit = 0U;
    // The highest gap numbers: behind the tail (from the checkpoint), in the ring, in the batch on the way.
    uint32_t _gapsThrough = 0U;
    uint32_t _ringGapMax = 0U;
    uint32_t _sealGapMax = 0U;
    // The last valid clock, and the run's first one (its clock record's).
    int64_t _clockUtcMs = 0;
    int64_t _clockMonotonicMs = 0;
    int64_t _clockFirstUtcMs = 0;
    int64_t _clockFirstMonotonicMs = 0;

    // A start-over before the first stream: the stream to use, and the initial erased number and total.
    bool _beginStream = false;
    uint8_t _beginStreamBytes[16] = {0};
    uint32_t _beginErased = 0U;
    uint64_t _beginTotal = 0U;

    // The last boot whose clock was looked up, for dating a batch.
    uint32_t _clockBoot = 0U;
    bool _clockBootKnown = false;
    bool _clockBootFound = false;
    int64_t _clockBootUtc = 0;
    int64_t _clockBootMonotonic = 0;
    // batch()'s latestMs, for the batch it seals.
    int64_t _sealLatestMs = INT64_MAX;
};

#endif
