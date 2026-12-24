#include "NivaloSleep.h"

namespace
{
int64_t later(int64_t a, int64_t b)
{
    return a > b ? a : b;
}
} // namespace

bool NivaloSleep::idle(const NivaloSleepFacts &facts) const
{
    // What was reported before the poll goes before it, and so do the stored readings, for at most a minute after
    // the connection's first welcome.
    const bool storedFirst = facts.storedWaiting && facts.firstWelcomeAtMs >= 0 &&
                             facts.nowMs - facts.firstWelcomeAtMs < StoredDrainMs;
    return !facts.busy && !facts.resultUnsent && !facts.writingSet && !facts.readingsUnsent && !storedFirst;
}

void NivaloSleep::begin(int64_t nowMs, uint32_t wakesWithoutWifi)
{
    _begunAtMs = nowMs;
    _wakesWithoutWifi = wakesWithoutWifi;
}

NivaloSleep::Limited NivaloSleep::request(uint32_t seconds, int64_t nowMs)
{
    Limited limited = AS_ASKED;
    if (seconds != 0U && seconds < MinimumSeconds)
    {
        seconds = MinimumSeconds;
        limited = RAISED;
    }
    else if (seconds > MaximumSeconds)
    {
        seconds = MaximumSeconds;
        limited = LOWERED;
    }
    if (seconds != 0U && _seconds == 0U)
    {
        // A new request: its wait for Nivalo counts from here, not from each repeated call.
        _requestedAtMs = nowMs;
    }
    if (seconds != _seconds)
    {
        // A new value counts from its own call; the same value again keeps the rhythm.
        _setAtMs = nowMs;
    }
    _seconds = seconds;
    return limited;
}

int64_t NivaloSleep::wakeAtMs(int64_t nowMs) const
{
    const int64_t planned = _setAtMs + (int64_t)_seconds * 1000LL;
    return planned - nowMs >= ShortestSleepMs ? planned : nowMs + ShortestSleepMs;
}

int64_t NivaloSleep::timerBefore(const NivaloSleepFacts &facts) const
{
    // The text's only limit: at the clock's worst the sleep lasts timer * (1 + error) and still ends before backBy.
    // The time the next start needs was given when backBy was chosen. A trusted clock that moved on since the poll
    // leaves less room than the monotonic one: then that counts.
    int64_t room = _backByAtMs - facts.nowMs;
    if (facts.clockValid && _backByUtcMs - facts.utcMs < room)
    {
        room = _backByUtcMs - facts.utcMs;
    }
    if (room <= 0)
    {
        return 0;
    }
    int64_t timer = room * 1000LL / (1000LL + (int64_t)ClockErrorPermille);
    const int64_t planned = wakeAtMs(facts.nowMs) - facts.nowMs;
    if (planned < timer)
    {
        timer = planned;
    }
    return timer > 0 ? timer : 0;
}

void NivaloSleep::clearPoll()
{
    _phase = IDLE;
    _q = 0U;
    _sentAtMs = -1;
}

NivaloSleep::Action NivaloSleep::goWithout(const NivaloSleepFacts &facts)
{
    clearPoll();
    _endBackByUtcMs = 0;
    _timerMs = wakeAtMs(facts.nowMs) - facts.nowMs;
    return facts.connected ? END_AND_SLEEP : SLEEP_SILENT;
}

NivaloSleep::Action NivaloSleep::decide(const NivaloSleepFacts &facts)
{
    const int64_t now = facts.nowMs;
    _gaveUpWithoutWifi = false;
    // Never asleep where a person needs it awake, on trial, or before the start.
    const bool never = !facts.claimed || facts.setupOpen || facts.outageAccessPointJoined || facts.onTrial ||
                       _begunAtMs < 0;
    // The board's own work, a function or an update (or one waiting to be taken): it holds the board however long it
    // takes, and the minute counts again from its end.
    const bool ownWork = facts.busy;
    if (ownWork)
    {
        workSeen(now);
    }
    if (_phase == GRANTED)
    {
        // Only that answer lets the board go (8.5 item 2), and only if it is still so: asked for, nothing begun since
        // the poll, and backBy not here yet by either clock. What the sketch reported since the poll goes before the
        // end.
        const int64_t timer = timerBefore(facts);
        const bool go = _seconds != 0U && !never && facts.connected && !ownWork && !facts.writingSet && timer > 0;
        clearPoll();
        if (!go)
        {
            return facts.connected ? RECONNECT : STAY;
        }
        _endBackByUtcMs = _backByUtcMs;
        _timerMs = timer;
        return END_AND_SLEEP;
    }
    if (_seconds == 0U || never)
    {
        // An open sleep poll stays known: should its grant still come, the board starts a new connection.
        if (_phase != OPEN)
        {
            clearPoll();
        }
        return STAY;
    }
    const bool online = facts.connected && facts.welcomed;
    if (online && facts.sleepAgreed)
    {
        if (_phase == OPEN)
        {
            // Sent: no welcome within 15 s of the first send the socket took, and the end with backBy tells the sleep
            // all the same (8.5 item 4); once backBy is here, the board stays, in a new connection. Never sent: the
            // server can't have answered, and only the minute's plain end below lets the board go.
            if (_sentAtMs >= 0)
            {
                if (now - _sentAtMs < AnswerWaitMs || ownWork)
                {
                    return STAY;
                }
                const int64_t timer = timerBefore(facts);
                clearPoll();
                if (timer == 0)
                {
                    return RECONNECT;
                }
                _endBackByUtcMs = _backByUtcMs;
                _timerMs = timer;
                return END_AND_SLEEP;
            }
        }
        // After wait, or no sleep granted, the board handles what comes and asks again once 5 s have passed without a
        // downlink (8.5 item 3): until that poll goes, every message (a set, the answer to the poll that reports it)
        // starts the 5 s again.
        else if (_phase == ANSWERED && now - later(_answeredAtMs, _lastDownlinkMs) < QuietMs)
        {
            return STAY;
        }
        else if (facts.clockValid && !facts.pollOpen && !facts.firstWelcomeThisPass && idle(facts))
        {
            // backBy: the planned wake, the join allowance and the clock's error over the sleep, up to a whole
            // second, and never more than 7 days after the poll's sentAt (read after this, so the floor keeps it
            // within).
            const int64_t sleepMs = wakeAtMs(now) - now;
            int64_t backBy = facts.utcMs + sleepMs + JoinAllowanceMs + sleepMs * (int64_t)ClockErrorPermille / 1000LL;
            backBy = (backBy + 999LL) / 1000LL * 1000LL;
            const int64_t latest = (facts.utcMs + (int64_t)MaximumSeconds * 1000LL) / 1000LL * 1000LL;
            if (backBy > latest)
            {
                backBy = latest;
            }
            _backByUtcMs = backBy;
            _backByAtMs = now + (backBy - facts.utcMs);
            _phase = ASKED;
            return POLL;
        }
        // Not possible now: asked again once it is (after wait, still once quiet).
        else if (_phase == ASKED)
        {
            clearPoll();
        }
    }
    else if (online && !facts.pollOpen && !facts.firstWelcomeThisPass && idle(facts) &&
             (_lastWork == NIVALO_WORK_NONE || now - later(_lastWorkAtMs, _lastDownlinkMs) >= QuietMs))
    {
        // This connection's server doesn't take sleep: the board may still sleep, and is offline to it, as in v1.1.
        // A welcome that said wait keeps it until 5 s have passed without a message, as 8.5 item 3 does.
        return goWithout(facts);
    }
    // Nothing lets the board go yet. Every wait for Nivalo ends a minute after the latest of the request, the start
    // and the last message from the server (no Wi-Fi, no network time, a server away, a poll the socket never took, a
    // receipt or a set that doesn't get done); only the board's own work holds it longer. A set not reported by then
    // comes again at the next wake. From the second wake in a row without Wi-Fi, 10 s while there is no join, but for
    // every eighth.
    const int64_t from = later(later(later(_requestedAtMs, _begunAtMs), _lastDownlinkMs), _lastWorkMs);
    const bool noWifiAgain = _wakesWithoutWifi % NoWifiFullWakeEvery != 0U && !facts.wifiJoined;
    if (now - from < (noWifiAgain ? NoWifiGiveUpMs : GiveUpAfterMs) || ownWork)
    {
        return STAY;
    }
    _gaveUpWithoutWifi = noWifiAgain;
    return goWithout(facts);
}

NivaloSleep::Action NivaloSleep::lastLook(const NivaloSleepFacts &facts, Action decided)
{
    const bool never = !facts.claimed || facts.setupOpen || facts.outageAccessPointJoined || facts.onTrial;
    const bool clear = _seconds != 0U && facts.stillAsked && !never && !facts.busy;
    // A join seen now takes the short give-up back: the wake has its minute (decide()).
    if (decided == SLEEP_SILENT && _gaveUpWithoutWifi && facts.wifiJoined)
    {
        _gaveUpWithoutWifi = false;
        return STAY;
    }
    if (decided == END_AND_SLEEP && _endBackByUtcMs != 0)
    {
        // The end will name backBy: the connection was granted or polled, and can't be used once it can't be kept. A
        // set waiting for the sketch or for its report holds only this end: the minute's plain end and the silent
        // sleep go with it (decide()), as the writing is over by then and the server sends the set again at the
        // next wake.
        const int64_t timer = timerBefore(facts);
        if (!clear || facts.writingSet || timer == 0)
        {
            return RECONNECT;
        }
        _timerMs = timer;
        return END_AND_SLEEP;
    }
    if (decided != END_AND_SLEEP && decided != SLEEP_SILENT)
    {
        return STAY;
    }
    if (!clear)
    {
        return STAY;
    }
    _timerMs = wakeAtMs(facts.nowMs) - facts.nowMs;
    return decided;
}

void NivaloSleep::polled(uint32_t q, int64_t nowMs, bool sent)
{
    if (_phase != ASKED)
    {
        return;
    }
    _phase = OPEN;
    _q = q;
    _sentAtMs = sent ? nowMs : -1;
}

void NivaloSleep::sent(int64_t nowMs)
{
    if (_phase == OPEN && _sentAtMs < 0)
    {
        _sentAtMs = nowMs;
    }
}

void NivaloSleep::welcomed(const NivaloWelcome &welcome, int64_t nowMs)
{
    downlink(nowMs);
    // What the connection's last welcome said, also where sleep isn't agreed.
    _lastWork = welcome.work;
    _lastWorkAtMs = nowMs;
    if (_phase != OPEN || welcome.q != _q)
    {
        return;
    }
    _answeredAtMs = nowMs;
    // Only sleep with this poll's backBy lets the board go; wait, a work value it doesn't know (parsed as wait), none
    // and any other backBy keep it.
    _phase = welcome.work == NIVALO_WORK_SLEEP && welcome.backByMs == _backByUtcMs ? GRANTED : ANSWERED;
}

void NivaloSleep::downlink(int64_t nowMs)
{
    _lastDownlinkMs = nowMs;
}

void NivaloSleep::workSeen(int64_t nowMs)
{
    _lastWorkMs = later(_lastWorkMs, nowMs);
}

void NivaloSleep::connectionEnded()
{
    clearPoll();
    _lastWork = NIVALO_WORK_NONE;
    _lastWorkAtMs = -1;
}
