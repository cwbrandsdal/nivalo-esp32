#ifndef NIVALO_SLEEP_H
#define NIVALO_SLEEP_H

// Sleep (specs/cloud-mqtt-v1.1.md section 8.5, v1.2): when a board whose sketch asked to sleep (Nivalo.sleepFor())
// may go, what it tells Nivalo first, and how long it sleeps. A sleep is a deep sleep with a timer, and the program
// starts over at the wake: the interval counts from this start, so the next start is due at this one plus the
// interval, whatever the time awake took. Arduino-free: the device's service task drives it once per pass
// (NivaloDevice::serviceSleep()), and the host tests drive it directly.

#include <stdint.h>

#include "NivaloDownlink.h"

// What the device knows at one pass.
struct NivaloSleepFacts
{
    // Monotonic ms since this start (the wake, after a sleep).
    int64_t nowMs = 0;
    // A claimed board (it has its device identity) with no setup open: without both it never sleeps.
    bool claimed = false;
    bool setupOpen = false;
    // The clock of section 9: only with it does a board ask for a sleep (8.5 item 1).
    bool clockValid = false;
    int64_t utcMs = 0;
    // The present connection: established, welcomed (18.2), and with sleep among its welcome's features.
    bool connected = false;
    bool welcomed = false;
    bool sleepAgreed = false;
    // A poll of this connection is open (NivaloPoller::open()): the sleep's poll waits for its answer (18.2 step 4).
    bool pollOpen = false;
    // Busy (10.4): a function or an update running or claimed.
    bool busy = false;
    // A terminal result isn't published yet. Kept in the journal, it goes out after the next birth, so it holds only
    // a board that is online.
    bool resultUnsent = false;
    // A set is being written (20.4).
    bool writingSet = false;
    // Readings or events the sketch reported aren't handed to the connection yet, or a stored batch is on the way
    // without its receipt (19.2): what was reported before the poll goes before it.
    bool readingsUnsent = false;
    // On trial (11.5): it never sleeps.
    bool onTrial = false;
};

class NivaloSleep
{
public:
    // Sleepable intervals (8.5 item 1's backBy range).
    static const uint32_t MinimumSeconds = 5U;
    static const uint32_t MaximumSeconds = 7U * 24U * 3600U;
    // No welcome for the sleep poll this long after its first send: the board goes all the same (8.5 item 4).
    static const int64_t AnswerWaitMs = 15000;
    // After wait (or none): the board polls again once this has passed without a downlink (8.5 item 3).
    static const int64_t QuietMs = 5000;
    // A claimed board without a welcomed connection this long after the call (or the device's start, if later)
    // sleeps without a word: a battery isn't emptied because a router is off.
    static const int64_t OfflineAfterMs = 60000;
    // The next start must reach Nivalo before backBy: backBy is the planned wake plus what the start needs from its
    // wake to its birth at the server (Wi-Fi, network time, TLS and MQTT: a few seconds in ordinary use, bench figures
    // to come), plus the slow clock's error over the sleep (a few percent, uncalibrated RC oscillator).
    static const int64_t JoinAllowanceMs = 20000;
    static const uint32_t ClockErrorPermille = 50U;
    // The shortest timer: a start that took longer than its interval sleeps this long, so the board never wakes at
    // once again.
    static const int64_t ShortestSleepMs = 5000;

    // The device's start (Nivalo.begin()) at nowMs: a request made before it counts its minute from here.
    void begin(int64_t nowMs);

    enum Limited
    {
        AS_ASKED = 0,
        // Below MinimumSeconds or above MaximumSeconds: limited to it (the device says so once).
        RAISED,
        LOWERED
    };
    // The sketch's call at nowMs. 0 takes the request back; anything else is the interval, in seconds, from this
    // start to the next. The latest call counts; calling again with the same value changes nothing.
    Limited request(uint32_t seconds, int64_t nowMs);
    uint32_t requestedSeconds() const { return _seconds; }

    enum Action
    {
        // Awake: nothing to do now.
        STAY = 0,
        // Ask for a poll (NivaloPoller::ask()); the next new one carries pollBackByMs(). Report it with polled().
        POLL,
        // Publish the retained graceful end, with endBackByMs() unless that is 0, disconnect, and sleep timerMs().
        END_AND_SLEEP,
        // No connection to tell: store what wasn't sent, then sleep timerMs() without a word.
        SLEEP_SILENT,
        // This connection's grant wasn't used (the request was taken back, the board became busy, or backBy came
        // too close): the granted connection gets no more answers (8.5 item 5), so the board starts a new one.
        RECONNECT
    };
    Action decide(const NivaloSleepFacts &facts);

    // The poll decide() asked for went out first at nowMs as q, with pollBackByMs(): it is the sleep poll now.
    void polled(uint32_t q, int64_t nowMs);
    // A welcome the poller took (NivaloPoller::take()) at nowMs. Only one for the sleep poll counts here.
    void welcomed(const NivaloWelcome &welcome, int64_t nowMs);
    // Any message from the server on this connection at nowMs (a welcome, a command, a set, a receipt).
    void downlink(int64_t nowMs);
    // The connection ended: a sleep poll and a grant end with it.
    void connectionEnded();

    // After POLL: the poll's backBy (UTC ms, whole seconds), 0 when none is asked.
    int64_t pollBackByMs() const { return _phase == ASKED ? _backByUtcMs : 0; }
    // After END_AND_SLEEP: the end's backBy (UTC ms), 0 for an end without one (sleep isn't agreed).
    int64_t endBackByMs() const { return _endBackByUtcMs; }
    // After END_AND_SLEEP or SLEEP_SILENT: how long the timer runs, in ms.
    int64_t timerMs() const { return _timerMs; }

private:
    enum Phase
    {
        // No sleep poll.
        IDLE = 0,
        // A sleep poll is asked for, not sent yet.
        ASKED,
        // The sleep poll is open.
        OPEN,
        // Its welcome said wait, none or anything but this sleep: the board stays, and asks again once quiet.
        ANSWERED,
        // Its welcome granted this sleep.
        GRANTED
    };

    // When the next start is due (monotonic ms of this start): the interval from the start, or ShortestSleepMs from
    // now when that has passed.
    int64_t wakeAtMs(int64_t nowMs) const;
    // The timer for a sleep beginning at nowMs that must end in time for backBy (monotonic _backByAtMs): the planned
    // wake, and never later than the join allowance and the clock's error allow. Below 1 s: too close, 0.
    int64_t timerBefore(int64_t nowMs) const;
    void clearPoll();

    uint32_t _seconds = 0U;
    int64_t _requestedAtMs = 0;
    int64_t _begunAtMs = -1;
    Phase _phase = IDLE;
    uint32_t _q = 0U;
    int64_t _openedAtMs = 0;
    int64_t _answeredAtMs = 0;
    int64_t _lastDownlinkMs = 0;
    // The sleep poll's backBy: as sent (UTC ms) and as the monotonic time it stands for at this start.
    int64_t _backByUtcMs = 0;
    int64_t _backByAtMs = 0;
    int64_t _endBackByUtcMs = 0;
    int64_t _timerMs = 0;
};

#endif
