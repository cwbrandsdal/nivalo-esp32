#ifndef NIVALO_SPOOL_H
#define NIVALO_SPOOL_H

// Readings that survive an outage on the device (specs/cloud-mqtt-v1.1.md section 19; README, "Readings kept while
// offline"): the readings log in flash (NivaloReadingsLog.h) in the partition named `spiffs`, fed from the sketch's
// task and sent from the service task.
//
// - One way per reading (19.2 step 1): a reading the reporter can't hand to the live connection is offered here; one
//   handed to it never is. offer() never waits for the flash: it puts the reading into a queue that the service task
//   writes, and says false when the reading isn't kept (thinned by keepReadings(), the queue full, no log), so the
//   sketch is told. A reading taken while the clock isn't valid keeps its time since boot. The queue keeps each
//   reading at its real length in one ring of QueueBytes (NivaloRecordRing.h), up to QueueRecords of them: about 30
//   readings of a short name, a number and a unit, so the readings a minute brings wait while the service task is
//   held in a name lookup or a handshake that gets no answer (nivalo-esp32#184).
// - Thinning: at most one reading per name every keepReadings() seconds (60 by default; 0 switches storing off).
// - Sending (19.2 steps 5 and 6, NivaloStoredSchedule): only after a welcome of the present connection agreed
//   `store`, one batch on the way, the oldest first, at most one new batch a second, and only while no live message
//   waits. The same envelope again 2 s after sending, then 4, 8 and 16 s after that, then every 30 s, until a
//   receipt covers it or the connection ends; the next connection puts a new envelope around the same body.
// - A new identity's log starts over before anything is sent (nivaloStartOverReadings(), and at every start).

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include "NivaloReadingsLog.h"
#include "NivaloRecordRing.h"

// When the batch on the way goes out (19.2 step 5). Arduino-free; the host tests run it on session.json's schedule.
class NivaloStoredSchedule
{
public:
    enum Action
    {
        NOTHING = 0,
        // The batch on the way (a new one or the sealed one) in a new envelope.
        SEND_NEW,
        // The same envelope again.
        REPEAT
    };
    // A connection whose welcome agreed `store`: the batch on the way goes again first.
    void start() { _active = true; _onTheWay = false; }
    void stop() { _active = false; _onTheWay = false; }
    bool active() const { return _active; }
    Action due(int64_t nowMs, bool liveWaiting) const
    {
        if (!_active || liveWaiting) return NOTHING;
        if (!_onTheWay) return nowMs - _lastNewMs >= 1000 ? SEND_NEW : NOTHING;
        return nowMs >= _nextMs ? REPEAT : NOTHING;
    }
    // A batch went out in a new envelope at nowMs.
    void sent(int64_t nowMs)
    {
        _onTheWay = true;
        _lastNewMs = nowMs;
        _repeats = 0U;
        _nextMs = nowMs + 2000;
    }
    // A repeat of it went out: the next 4, 8 and 16 s after, then every 30 s.
    void repeated(int64_t nowMs)
    {
        static const int64_t GapsMs[] = {4000, 8000, 16000, 30000};
        _nextMs = nowMs + (_repeats < 4U ? GapsMs[_repeats] : 30000);
        _repeats++;
    }
    // A receipt erased the batch on the way: the next goes no sooner than a second after this one was first sent.
    void erased() { _onTheWay = false; }
    // No batch could go at nowMs: the next look comes a second later.
    void waited(int64_t nowMs) { _lastNewMs = nowMs; }
    bool onTheWay() const { return _onTheWay; }

private:
    bool _active = false;
    bool _onTheWay = false;
    int64_t _nextMs = 0;
    int64_t _lastNewMs = INT64_MIN / 2;
    unsigned _repeats = 0U;
};

class NivaloSpool
{
public:
    static const uint32_t DefaultKeepSeconds = 60U;
    static const size_t BodyCapacity = 2900U;
    // The queue in front of the flash: QueueBytes shared by up to QueueRecords readings.
    static const uint32_t QueueBytes = 1024U;
    static const uint32_t QueueRecords = 32U;
    // The longest raw text a queued reading takes; a longer one isn't kept while offline, and the sketch is told.
    static const size_t QueueTextBytes = 64U;

    // Any task: at most one reading per name every seconds while offline; 0 switches storing off.
    void keep(uint32_t seconds) { _keepSeconds.store(seconds, std::memory_order_release); }
    uint32_t keepSeconds() const { return _keepSeconds.load(std::memory_order_acquire); }

    // The service task, as soon as the board knows its identity (before Wi-Fi and the clock: readings are kept from
    // the start), and again at the device's start: the log of the present identity (a log of another one starts
    // over). The same identity again changes nothing. say: one line for the console at the first begin(); it is kept
    // and called again later from service(), for readings the store refused, so it and context must outlive the
    // spool.
    typedef void (*Say)(void *context, const char *line);
    void begin(const char *deviceId, Say say, void *context);
    // `store` can be offered: the log can be used and storing is on.
    bool offered() const { return _usable.load(std::memory_order_acquire) && keepSeconds() > 0U; }

    // The sketch's task: a reading the device can't send live (value, or raw text). True when it goes to flash.
    bool offer(const char *name, const double *value, const char *raw, const char *unit, bool clockValid,
               int64_t utcMs, int64_t monotonicMs)
    {
        return offerAs(generation(), name, value, raw, unit, clockValid, utcMs, monotonicMs);
    }
    // offer() for the identity of generation (read before anything else): false when the identity has changed
    // since, also at the first begin(); nothing is thinned or queued then.
    bool offerAs(uint32_t generation, const char *name, const double *value, const char *raw, const char *unit,
                 bool clockValid, int64_t utcMs, int64_t monotonicMs);
    uint32_t generation() const { return _generation.load(std::memory_order_acquire); }
    // Test hook: begin() opens the log on this flash instead of the partition named spiffs (the caller keeps it).
    void useFlash(NivaloLogFlash *flash) { _testFlash = flash; }

    // The service task, every pass: queued readings into the log, the clock, the open gap.
    void service(bool clockValid, int64_t utcMs, int64_t monotonicMs);
    // The service task, before a planned restart or a sleep (NivaloDevice::shutdown(), sleepNow()): every queued
    // reading into the log and the open gap's count into flash, so neither is lost with the RAM.
    void settle(bool clockValid, int64_t utcMs, int64_t monotonicMs);
    // The service task, before a sleep: a reading the sketch handed to the live connection that never went out (the
    // starter API's outbox), into the log with its own time (UTC ms), in the order given. Not thinned: it was taken
    // already. True when the log took it, stored or counted.
    bool store(const char *name, const double *value, const char *raw, const char *unit, int64_t atUtcMs,
               int64_t monotonicMs);
    // Something waits to be sent (known in RAM).
    bool pending() const;
    // The batch buffer is given back while nothing can be sent (an update's download); batch() makes it again.
    void idle() { release(); }
    // The batch on the way, into the spool's body buffer (made when something waits, freed when the log is empty):
    // false when none can go now. latestMs: the board's valid clock now (NivaloReadingsLog::batch()).
    bool batch(NivaloLogBatch *out, int64_t latestMs);
    const char *body() const { return _body; }
    NivaloLogReceipt receipt(const char *stream, uint32_t through);
    NivaloLogSpool spool() const { return _log != nullptr ? _log->spool() : NivaloLogSpool(); }
    // A claim of deviceId while this spool runs (nivaloStartOverReadings()): its own log starts over.
    bool startOverFor(const char *deviceId);
    NivaloStoredSchedule &schedule() { return _schedule; }

    ~NivaloSpool();

    // A queued reading, as a record of the ring: this header, then its name, its unit and its text (none of them with
    // a NUL), each as long as the header says.
    struct QueuedHeader
    {
        // The identity's generation when offer() began.
        uint32_t generation;
        int64_t atMs;
        uint8_t dated;
        uint8_t raw;
        uint8_t nameLength;
        uint8_t unitLength;
        uint16_t textLength;
    };

private:
    bool thinned(const char *name, int64_t monotonicMs);
    void release();

    // Made at the first begin(): the partition and its log.
    // begin()'s console, also for readings the log refused (service()), and how many it refused since the start.
    Say _say = nullptr;
    void *_sayContext = nullptr;
    uint32_t _refusedTotal = 0U;
    NivaloLogFlash *_flash = nullptr;
    NivaloLogFlash *_testFlash = nullptr;
    NivaloReadingsLog *_log = nullptr;
    NivaloRecordRing<QueueBytes, QueueRecords> _queue;
    std::atomic<uint32_t> _keepSeconds{DefaultKeepSeconds};
    std::atomic<bool> _usable{false};
    // One higher at every change of identity (after _usable is false, before the log changes).
    std::atomic<uint32_t> _generation{0U};
    bool _begun = false;
    char _deviceId[37] = {0};
    char *_body = nullptr;
    NivaloStoredSchedule _schedule;
    // Thinning, on the sketch's task only: the last time each of up to 16 names was kept.
    struct Kept
    {
        uint32_t hash = 0U;
        int64_t atMs = 0;
        bool used = false;
    };
    Kept _kept[16];
};

// A new identity (a claim, a reset of the identity): its readings log starts over, at the same place as the
// catalog record (NivaloDeviceStore::initializeIdentity(), which defines it). Set by NivaloSpool.cpp on a board;
// NULL on the host and the virtual board.
extern bool (*nivaloStartOverReadings)(const char *deviceId);

#endif
