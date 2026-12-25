#ifndef NIVALO_KEPT_CLOCK_H
#define NIVALO_KEPT_CLOCK_H

// The clock a board keeps through its own sleep (#171; protocol 19.2 step 2). Right before the SDK's own deep sleep
// the board writes into RTC memory UTC and the RTC clock at that moment (which runs on through a deep sleep, with the
// slow clock's error), how far off that UTC may be, which firmware runs, and a checksum. The next start takes it
// once: after a deep sleep of the SDK's own, with the same firmware and a sound record, UTC goes on by what the RTC
// clock counted, and what it may be off grows by NivaloSleep::ClockErrorPermille of that time. It dates the stored
// readings of a start that ends in the SDK's own sleep without network time, and nothing else: it is never a valid
// clock (section 9), so sentAt, backBy, deadlines and TLS wait for network time from this start. Arduino-free: the
// device gives it the RTC clock (NivaloDeviceSleep.cpp); the host tests run several starts on their own clocks.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "NivaloJournal.h"
#include "NivaloSleep.h"

// RTC memory's copy. Plain data: RTC memory keeps it through a deep sleep only, never through a power cut, a reset
// or a crash (those start with it zero).
struct NivaloKeptClockRecord
{
    uint32_t magic;
    // CRC-32 of the bytes from firmware on.
    uint32_t crc;
    // The running image's first 8 bytes of its ELF SHA-256.
    uint8_t firmware[8];
    // UTC at rtcUs, and how far off it may be: 0 after network time in that start.
    int64_t utcMs;
    uint64_t rtcUs;
    int64_t offMs;
    // How long the clock has gone without network time, for the console.
    int64_t keptMs;
};

class NivaloKeptClock
{
public:
    static const uint32_t Magic = 0x4E4B434CUL;
    // A kept clock dates stored readings only while it may be off by at most this much (19.2 step 2).
    static const int64_t MostOffMs = 5LL * 60LL * 1000LL;

    // At the start, before anything else reads it: what RTC memory holds, and RTC memory cleared, so the record is
    // used once (a later wake from a sleep of the sketch's own finds none).
    static NivaloKeptClockRecord takeFrom(NivaloKeptClockRecord &memory)
    {
        const NivaloKeptClockRecord taken = memory;
        memset(&memory, 0, sizeof(memory));
        return taken;
    }

    // Once a start: what takeFrom() returned, whether this start is the wake from a deep sleep, and this firmware.
    void take(const NivaloKeptClockRecord &record, bool wokeFromDeepSleep, const uint8_t firmware[8])
    {
        _record = record;
        _kept = wokeFromDeepSleep && record.magic == Magic && record.crc == checksum(record) && record.rtcUs != 0U &&
                record.offMs >= 0 && record.keptMs >= 0 && memcmp(record.firmware, firmware, 8U) == 0;
    }
    bool kept() const { return _kept && !_networkSeen; }
    bool networkSeen() const { return _networkSeen; }

    // UTC now by the kept clock, how far off it may be and how long it went without network time: false without one.
    bool read(uint64_t rtcUs, int64_t *utcMs, int64_t *offMs, int64_t *keptMs) const
    {
        if (!kept() || rtcUs == 0U || rtcUs < _record.rtcUs) return false;
        const int64_t elapsedMs = (int64_t)((rtcUs - _record.rtcUs) / 1000ULL);
        *utcMs = _record.utcMs + elapsedMs;
        // The error on measured time: a clock slow by p per mille measured only 1000 - p of what went by, so the
        // bound is p / (1000 - p) of what it measured, rounded up.
        const int64_t p = (int64_t)NivaloSleep::ClockErrorPermille;
        *offMs = _record.offMs + (elapsedMs * p + (1000 - p) - 1) / (1000 - p);
        *keptMs = _record.keptMs + elapsedMs;
        return true;
    }

    // The first trusted network time of this start (utcMs at rtcUs). The kept clock goes; true only when there was
    // one, with how far it was off (ahead above 0) and how long it went without network time, for the console.
    bool networkTime(int64_t utcMs, uint64_t rtcUs, int64_t *offByMs, int64_t *keptMs, int64_t *boundMs)
    {
        if (_networkSeen) return false;
        int64_t kept = 0;
        const bool had = read(rtcUs, &kept, boundMs, keptMs);
        _networkSeen = true;
        if (had) *offByMs = kept - utcMs;
        return had;
    }

    // The last look before the SDK's own deep sleep, after the last question and the drain: one reading of the clock
    // (clockValid, utcMs at rtcUs) decides both what dates this start's stored readings and what RTC memory keeps.
    struct Look
    {
        // The readings settle with utcMs as their clock: network time's, else the kept clock's (only without network
        // time in this start) while it may be off by at most five minutes; with neither, dates is false and they wait
        // as before.
        bool dates = false;
        int64_t utcMs = 0;
        NivaloKeptClockRecord record = {};
    };
    Look lastLook(bool clockValid, int64_t utcMs, uint64_t rtcUs, const uint8_t firmware[8]) const
    {
        Look look;
        look.record = keep(clockValid, utcMs, rtcUs, firmware);
        if (clockValid)
        {
            look.dates = true;
            look.utcMs = utcMs;
        }
        else
        {
            int64_t offMs = 0;
            int64_t keptMs = 0;
            look.dates = read(rtcUs, &look.utcMs, &offMs, &keptMs) && offMs <= MostOffMs;
        }
        return look;
    }

    // RTC memory's record right before the SDK's own deep sleep: with a valid clock (network time in this start), its
    // UTC, off by 0; without one, the kept clock carried on, its bound grown; else none.
    NivaloKeptClockRecord keep(bool clockValid, int64_t utcMs, uint64_t rtcUs, const uint8_t firmware[8]) const
    {
        NivaloKeptClockRecord record;
        memset(&record, 0, sizeof(record));
        if (rtcUs == 0U) return record;
        if (clockValid)
        {
            record.utcMs = utcMs;
        }
        else if (!read(rtcUs, &record.utcMs, &record.offMs, &record.keptMs))
        {
            return record;
        }
        record.rtcUs = rtcUs;
        memcpy(record.firmware, firmware, 8U);
        record.magic = Magic;
        record.crc = checksum(record);
        return record;
    }

private:
    static uint32_t checksum(const NivaloKeptClockRecord &record)
    {
        const size_t from = offsetof(NivaloKeptClockRecord, firmware);
        return nivaloCrc32(reinterpret_cast<const uint8_t *>(&record) + from, sizeof(record) - from);
    }

    NivaloKeptClockRecord _record = {};
    bool _kept = false;
    bool _networkSeen = false;
};

#endif
