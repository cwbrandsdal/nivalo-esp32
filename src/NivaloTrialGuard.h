#ifndef NIVALO_TRIAL_GUARD_H
#define NIVALO_TRIAL_GUARD_H

// Updates on trial (specs/cloud-mqtt-v1.1.md section 11.5, v1.2): what a new version must show before it is
// confirmed, for the boot whose image the boot loader holds unconfirmed. Confirmed when, before the deadline
// and in the present connection, a welcome was counted and the sketch's own check said yes (asked in this
// connection), or, without a check, loop() was seen running over 10 s of it. Back when the check says no or
// the deadline passes. The executor makes the records durable (NivaloExecutor::confirmTrial()); a watchdog the
// sketch can't stop guards the deadline (NivaloTrial.cpp). Arduino-free; the host tests drive it.

#include <stdint.h>

// What the sketch's check answers (Nivalo.onTrial(), NivaloTrial in Nivalo.h).
enum NivaloTrialAnswer : uint8_t
{
    NIVALO_TRIAL_NOT_YET = 0,
    NIVALO_TRIAL_GOOD = 1,
    NIVALO_TRIAL_GO_BACK = 2
};

class NivaloTrialGuard
{
public:
    // From program start, by the monotonic timer.
    static const int64_t DeadlineMs = 300000;
    // The sketch's loop, without a check of its own, must be seen running over this much of the connection.
    static const int64_t LoopSpanMs = 10000;

    enum Decision
    {
        WAIT = 0,
        CONFIRM,
        GO_BACK
    };

    // This boot's image is unconfirmed: its trial runs. hasCheck: the sketch registered its own check.
    void begin(bool hasCheck);
    bool active() const { return _active; }
    // Decided: confirmed, or going back.
    void end() { _active = false; }
    bool hasCheck() const { return _hasCheck; }

    // A new connection, once its birth is out: what an earlier one showed doesn't count, and the check is
    // asked again.
    void connected();
    void disconnected() { _connected = false; }
    // A welcome counted for the present connection's open poll.
    void welcomed();
    // The sketch's loop made progress at atMs (monotonic): its own call, never elapsed time.
    void loopSeen(int64_t atMs);
    // The question the SDK asks the sketch's check now: the present connection's number in this trial (1 for
    // its first), or 0 when there is none to ask (no check, not connected, or answered yes already).
    uint32_t question() const;
    // An answer to question: one to another question (an earlier connection's) is dropped, yes or no.
    void answer(uint32_t question, NivaloTrialAnswer answer);

    Decision decide(int64_t nowMs) const;
    // For GO_BACK: NIVALO_REASON_SELF_CHECK when the check said no or the time ran out after a welcome in the
    // trial, NIVALO_REASON_NO_SERVER when it ran out without one (NivaloJournal.h).
    uint8_t reason() const;

private:
    bool _active = false;
    bool _hasCheck = false;
    bool _connected = false;
    uint32_t _connection = 0U;
    bool _welcomedNow = false;
    bool _welcomedEver = false;
    NivaloTrialAnswer _answer = NIVALO_TRIAL_NOT_YET;
    bool _saidNo = false;
    bool _loopSeen = false;
    int64_t _firstLoopMs = 0;
    int64_t _lastLoopMs = 0;
};

#endif
