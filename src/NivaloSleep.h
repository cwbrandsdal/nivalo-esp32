#ifndef NIVALO_SLEEP_H
#define NIVALO_SLEEP_H

// Sleep (specs/cloud-mqtt-v1.1.md section 8.5, v1.2): when a board whose sketch asked to sleep (Nivalo.sleepFor())
// may go, what it tells Nivalo first, and how long it sleeps. A sleep is a deep sleep with a timer, and the program
// starts over at the wake. The next start is due the interval after the call that set it: the same value again
// keeps that rhythm, another value counts from its own call. Every wait for Nivalo ends: a minute after the latest of
// the request, the start and the last message from the server, the board goes, with a plain end when it has a
// connection and silently without one; only its own work (a function or an update) holds it longer. Arduino-free:
// the device's service task drives it once per pass (NivaloDevice::serviceSleep()), and the host tests drive it
// directly.

#include <stdint.h>

#include "NivaloDownlink.h"

// What the device knows at one pass.
struct NivaloSleepFacts
{
    // Monotonic ms since this start (the wake, after a sleep).
    int64_t nowMs = 0;
    // A claimed board (it has its device identity) with no setup a person opened: without both it never sleeps.
    bool claimed = false;
    bool setupOpen = false;
    // The access point a claimed board opens by itself while its saved network stays away has a station joined:
    // somebody is changing the network, so it stays. Without a station that access point doesn't hold it.
    bool outageAccessPointJoined = false;
    // The clock of section 9: only with it does a board ask for a sleep (8.5 item 1).
    bool clockValid = false;
    int64_t utcMs = 0;
    // The present connection: established, welcomed (18.2), and with sleep among its welcome's features.
    bool connected = false;
    bool welcomed = false;
    bool sleepAgreed = false;
    // A poll of this connection is open (NivaloPoller::open()): the sleep's poll waits for its answer (18.2 step 4).
    bool pollOpen = false;
    // This pass took the connection's first welcome: no sleep poll in it, so what follows a first welcome (the
    // snapshot of the variables, the stored batches) goes first. firstWelcomeAtMs: when it came, -1 before it.
    bool firstWelcomeThisPass = false;
    int64_t firstWelcomeAtMs = -1;
    // The connection's welcome agreed store and readings are stored or a batch is on the way (19.2): they go first,
    // batch after batch while receipts come, for at most StoredDrainMs after the first welcome.
    bool storedWaiting = false;
    // Busy (10.4): a function or an update running or claimed, or an operation waiting in the inbox.
    bool busy = false;
    // A terminal result isn't published yet. Kept in the journal, it goes out after the next birth, so it holds only
    // a board that is online.
    bool resultUnsent = false;
    // A set is on its way to the sketch (20.4): checked, written, not yet copied by the sketch and taken. The sleep
    // poll waits for it, so that poll reports it; like every wait for Nivalo, for at most the minute.
    bool writingSet = false;
    // Readings or events the sketch reported aren't handed to the connection yet, or a stored batch is on the way
    // without its receipt (19.2): what was reported before the poll goes before it.
    bool readingsUnsent = false;
    // On trial (11.5): it never sleeps.
    bool onTrial = false;
    // The station has had an address at some point of this start (a Wi-Fi join).
    bool wifiJoined = false;
    // The sketch's request as its own task has it now (the starter API's Nivalo.sleepFor()): a cancellation that
    // comes after this pass took the request is seen by the last look.
    bool stillAsked = true;
};

// What the starter API's service tells the device of a sleep, each pass (NivaloDevice::sleepContext()).
struct NivaloSleepContext
{
    // It has a device identity; a person opened setup; a station joined the access point the board opened by itself.
    bool claimed = false;
    bool setupOpen = false;
    bool outageAccessPointJoined = false;
    // What the sketch reported before it asked isn't delivered yet (NivaloReporter::sleepHeld()), read at the
    // decision, after the pass took its welcome: firstWelcome is the connection's first welcome (a count of
    // welcomes, 0 before it).
    bool (*readingsHeld)(void *context, uint32_t firstWelcome) = nullptr;
    // The sketch's request as its task has it at this moment (Nivalo.sleepFor()).
    bool (*stillAsked)(void *context) = nullptr;
    // Once the end is out, right before the radio goes off: what the sketch's outbox couldn't deliver, its readings to
    // the store (section 19.2 step 1), so also what it posted while the board said goodbye.
    void (*beforeSleep)(void *context) = nullptr;
    void *hookContext = nullptr;
    // For the console's line before a sleep (ms since this start, -1: not yet): the Wi-Fi join and network time.
    int64_t wifiJoinedMs = -1;
    int64_t timeValidMs = -1;
};

// The wakes in a row that had no Wi-Fi join, kept in RTC memory through the SDK's own sleep, beside the kept clock
// (NivaloDeviceSleep.cpp). A power cut, a start that isn't the wake from a deep sleep or a value that doesn't check
// counts as none.
struct NivaloWifiMisses
{
    static const uint32_t Magic = 0x4E574D53UL;
    uint32_t magic;
    uint32_t count;
    uint32_t check;

    // What RTC memory keeps through the sleep after a start that came after `before` such wakes: none after a join,
    // one more after a start without.
    static NivaloWifiMisses after(uint32_t before, bool joined)
    {
        const uint32_t count = joined ? 0U : (before == 0xFFFFFFFFUL ? before : before + 1U);
        const NivaloWifiMisses record = {Magic, count, ~count ^ Magic};
        return record;
    }
    // What a start takes of it.
    uint32_t taken(bool wokeFromDeepSleep) const
    {
        return wokeFromDeepSleep && magic == Magic && check == (~count ^ Magic) ? count : 0U;
    }
};

// The start has a sleep request (Nivalo.sleepFor(), NivaloDevice::sleepFor()), or woke from the SDK's own sleep: only
// then does provisioning join with the kept channel and access point and look up the broker's address early.
bool nivaloSleepInUse();
void nivaloNoteSleepRequest();
// What this start took of NivaloWifiMisses: the wakes in a row before it without a Wi-Fi join (0 on the virtual board).
uint32_t nivaloWakesWithoutWifi();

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
    // Every wait for Nivalo ends this long after the latest of the request, the start and the last message from the
    // server: a battery isn't emptied because a router is off or the server away.
    static const int64_t GiveUpAfterMs = 60000;
    // From the second wake in a row without Wi-Fi, a wake with no join this long after the same latest goes back to
    // sleep: a join to a known network takes 1 to 3 s, a full scan about 3 s. The first such wake has its minute, and
    // so has every wake that joined.
    static const int64_t NoWifiGiveUpMs = 10000;
    // And every eighth wake in a row without Wi-Fi (the 1st, 9th, 17th...): a network that takes longer than 10 s to
    // join (a weak signal, a slow DHCP, a lower transmit power) is joined again within at most eight wakes.
    static const uint32_t NoWifiFullWakeEvery = 8U;
    // backBy, as the poll asks for it: the planned wake, plus what the next start needs from its wake to its birth at
    // the server (Wi-Fi, network time, TLS and MQTT: a few seconds in ordinary use; the bench measures it), plus the
    // slow clock's error over the sleep. The error stays at 5 % until the bench has measured the RC clock's real one
    // over an hour (then twice that, at most 5 %); the timer never runs past backBy at that error.
    static const int64_t JoinAllowanceMs = 20000;
    static const uint32_t ClockErrorPermille = 50U;
    // The shortest timer: a start that took longer than its interval sleeps this long, so the board never wakes at
    // once again.
    static const int64_t ShortestSleepMs = 5000;
    // Stored readings hold the sleep poll for at most this long after the connection's first welcome; the rest waits
    // in flash for the next start.
    static const int64_t StoredDrainMs = 60000;

    // The start (Nivalo.begin(), or NivaloDevice::begin() for the device used directly) at nowMs: a request made
    // before it waits for Nivalo from here.
    // wakesWithoutWifi: the wakes in a row before this start that had no Wi-Fi join (nivaloWakesWithoutWifi()).
    void begin(int64_t nowMs, uint32_t wakesWithoutWifi = 0U);
    bool begun() const { return _begunAtMs >= 0; }
    uint32_t wakesWithoutWifi() const { return _wakesWithoutWifi; }
    // The last decide() let the board go after NoWifiGiveUpMs without a join: the console says so.
    bool gaveUpWithoutWifi() const { return _gaveUpWithoutWifi; }

    enum Limited
    {
        AS_ASKED = 0,
        // Below MinimumSeconds or above MaximumSeconds: limited to it (the device says so once).
        RAISED,
        LOWERED
    };
    // The sketch's call at nowMs. 0 takes the request back; anything else is the interval, in seconds, from this call
    // to the next start. The latest call counts; calling again with the same value changes nothing.
    Limited request(uint32_t seconds, int64_t nowMs);
    uint32_t requestedSeconds() const { return _seconds; }
    // A request, or a sleep poll still out: only then is there anything to decide (no work per pass otherwise).
    bool engaged() const { return _seconds != 0U || _phase != IDLE; }
    // The sleep poll's grant is in: the board goes, and the welcome that brought it starts no snapshot of the
    // variables (12.6).
    bool granted() const { return _phase == GRANTED; }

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
    // The last look, right before the end (NivaloDevice::sleepNow()), at what decided chose: the request is still
    // there, no operation in the inbox or running, no set on its way, and backBy ahead by the monotonic clock and by
    // the present UTC. decided, with the timer for now; or RECONNECT for a granted or polled connection that can't
    // be used, STAY otherwise.
    Action lastLook(const NivaloSleepFacts &facts, Action decided);

    // The poll decide() asked for went out as q at nowMs; sent: the socket took it (publish() was true). Its 15 s
    // count from the first send the socket took, a repeat included (sent()); never sent, the minute's plain end.
    void polled(uint32_t q, int64_t nowMs, bool sent);
    void sent(int64_t nowMs);
    // A welcome the poller took (NivaloPoller::take()) at nowMs. Only one for the sleep poll counts here.
    void welcomed(const NivaloWelcome &welcome, int64_t nowMs);
    // The board's own work went on at nowMs (decide() sees it as busy; the device also says it when an operation that
    // ran inside its pass, an update's download, returns): the minute counts again from the last of it.
    void workSeen(int64_t nowMs);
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

    // When the next start is due (monotonic ms of this start): the interval after the call that set it, or
    // ShortestSleepMs from now when that has passed.
    int64_t wakeAtMs(int64_t nowMs) const;
    // The timer for a sleep beginning now that must end before backBy at the clock's worst, by the monotonic clock
    // and (when valid) by the present UTC, whichever leaves less room: the planned wake, or less. 0 once backBy is
    // here.
    int64_t timerBefore(const NivaloSleepFacts &facts) const;
    // Nothing of the board's own is left, and nothing that goes first after a welcome (8.5 item 1).
    bool idle(const NivaloSleepFacts &facts) const;
    // Going without the server's grant: a plain end with a connection, silently without one.
    Action goWithout(const NivaloSleepFacts &facts);
    void clearPoll();

    uint32_t _seconds = 0U;
    // The first call of this request (from 0 to a value), and the call that set its present value.
    int64_t _requestedAtMs = 0;
    int64_t _setAtMs = 0;
    int64_t _begunAtMs = -1;
    Phase _phase = IDLE;
    uint32_t _q = 0U;
    // The first send of the sleep poll the socket took, -1 before it.
    int64_t _sentAtMs = -1;
    int64_t _answeredAtMs = 0;
    // The work of this connection's last welcome, and when it came (8.5 item 3; also where sleep isn't agreed).
    NivaloWork _lastWork = NIVALO_WORK_NONE;
    int64_t _lastWorkAtMs = -1;
    // The last message from the server, on any connection of this start; -1 before the first.
    int64_t _lastDownlinkMs = -1;
    // The last pass with the board's own work, -1 before it.
    int64_t _lastWorkMs = -1;
    // The sleep poll's backBy: as sent (UTC ms) and as the monotonic time it stands for at this start.
    int64_t _backByUtcMs = 0;
    int64_t _backByAtMs = 0;
    int64_t _endBackByUtcMs = 0;
    int64_t _timerMs = 0;
    uint32_t _wakesWithoutWifi = 0U;
    bool _gaveUpWithoutWifi = false;
};

#endif
