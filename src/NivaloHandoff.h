#ifndef NIVALO_HANDOFF_H
#define NIVALO_HANDOFF_H

// The one-slot handoff of a claimed generic invocation from the task that owns the executor (the
// Nivalo service, Nivalo.cpp) to the task that runs its handler (the sketch's loop()). Without
// Arduino, so the host tests run it, also on two real threads.
//
// The service never holds the slot: it goes on with its normal work (the MQTT loop and keepalive,
// USB identification and CLI replies) while an invocation is offered, and it only starts no new
// one, because the executor is busy. The claim, the prepared arguments and the armed handler stay
// as they were offered until the invocation is resolved (NivaloExecutor::handOffInvocations()). The
// deadline is shared under the clock lock (NivaloSystemClock.h): the sketch's final check folds
// what is queued, reads the time and decides in one critical section, then calls the handler. The
// sketch keeps what the handler returns for the service, which alone records it in the invocation
// and the journal.
//
// A handler must return quickly; work that takes longer returns PENDING and completes later. The
// sketch starts a one-shot timer (NivaloHandoffTimer) for HandlerBudgetMs when it takes an
// invocation and stops it as soon as the handler returns, PENDING included. If it fires first,
// its callback, on a task of its own and independent of the service's passes, finds the
// invocation overdue (handlerOverdue()) and restarts the board.
//
// The slot's state:
// - IDLE: nothing is offered;
// - OFFERED: an invocation waits and may be taken at any moment. One compare-and-swap decides who
//   has it: the sketch, to run it, or the service, to withdraw it once its deadline has passed;
//   the loser leaves it alone;
// - TAKEN: the sketch takes the final fresh clock reading and, only when that permits the effect,
//   calls the handler, back to back;
// - RETURNED: the sketch is done; the service records the result;
// - WITHDRAWING: the service records the refusal of an invocation the sketch did not take.
// So the reading that authorises an effect is taken on the handler's task immediately before the
// handler. An invocation is withdrawn (expired, clock_unsynced) only while nobody has taken it;
// once taken, it is never timed out as a no-effect failure, and never offered again.
//
// A handler that returns PENDING leaves its invocation open. The sketch completes it later, once,
// with outcome and message as one record (complete()); the service applies the record while the
// token is still the executor's active invocation. An early completion (made before the handler
// returned PENDING) waits for that; one made by a handler that then returned a result is dropped.
//
// OTA phases (execution model, step 4) reach the sketch's OTA callback the same way, in order:
// one callback per sketch pass, a phase before any invocation offered after it (runOffered() takes
// nothing while a phase waits), under the same handler budget. STARTING is waited for: nothing is
// downloaded until the callback has run (its outputs latched safe), while the service goes on
// with its session and rechecks the job's deadline. RESTARTING is waited for a short while;
// FAILED, which comes after the job has ended, is not. A phase the sketch runs late is still run,
// in its place: a late safe latch is harmless.

#include <stdint.h>

#include <atomic>

#include "NivaloExecutor.h"
#include "NivaloMailbox.h"
#include "NivaloWire.h"

struct NivaloHandoffCompletion
{
    uint32_t token;
    NivaloFunctionOutcome outcome;
    // The terminal ACK's message: 1-95 bytes of text, or empty for none.
    char message[NivaloV11::MaxAckMessageBytes + 1U];
};

// What the service does while it waits for an OTA phase (NivaloHandoff::handOffPhase()), inside the
// executor's OTA step.
class NivaloHandoffWait
{
public:
    virtual ~NivaloHandoffWait() {}
    // A fresh reading against the job's deadline (NivaloExecutor::deadlinePermits()).
    virtual bool permitted() = 0;
    // The service's own work between looks for phase, then a yield to the sketch's task. For
    // STARTING: the watchdog, the session and answers to duplicates, as during a download. For
    // RESTARTING: the watchdog only, so nothing (a reconnect) holds the restart.
    virtual void service(NivaloOtaPhase phase) = 0;
    virtual uint32_t nowMs() = 0;
};

// The one-shot timer that bounds a handler (on the board an esp_timer, whose callback runs on the
// esp_timer task). When it fires, its callback calls NivaloHandoff::handlerOverdue().
class NivaloHandoffTimer
{
public:
    virtual ~NivaloHandoffTimer() {}
    // The sketch's task: (re)starts it to fire once after ms, or stops it.
    virtual void start(uint32_t ms) = 0;
    virtual void stop() = 0;
    // Any task: milliseconds of the monotonic clock the timer runs on.
    virtual uint32_t nowMs() = 0;
};

class NivaloHandoff
{
public:
    static const uint32_t HandlerBudgetMs = 30000U;
    // How long a restart waits for the sketch to hear RESTARTING (its outputs are safe since
    // STARTING either way).
    static const uint32_t RestartingWaitMs = 2000U;

    NivaloHandoff() {}
    NivaloHandoff(const NivaloHandoff &) = delete;
    NivaloHandoff &operator=(const NivaloHandoff &) = delete;

    // Before either task uses it: invocations of executor are handed off from now on.
    void attach(NivaloExecutor &executor);
    // Before either task uses it: the handler timer. Without one, handlers are not bounded.
    void useTimer(NivaloHandoffTimer &timer) { _timer = &timer; }

    // --- The service's task ---------------------------------------------------------------------
    // Once per pass; never waits and never blocks. Records the result of an invocation the sketch
    // returned, or withdraws an offered one whose deadline has passed (a fresh reading), unless the
    // sketch takes it first.
    void service();
    // The next completion the sketch queued; none while an invocation is offered or held, so an
    // early one waits until the handler's PENDING is recorded. Apply it only when
    // completionApplies().
    bool takeCompletion(NivaloHandoffCompletion *completion);
    // The completion belongs to the executor's active invocation, whose handler has returned
    // PENDING. Anything else (a stale token, a handler that returned a result) is dropped.
    bool completionApplies(const NivaloHandoffCompletion &completion) const;
    // Before the device's MQTT identity changes (USB provisioning): records a returned invocation
    // and withdraws an offered one (it never ran: failed, handler_failed), so the sketch can never
    // take an offer of the previous identity. True once nothing is offered or running; until then
    // the change waits for the running handler, which returns or hits its budget.
    bool readyForIdentityChange();
    // Before an OTA job is claimed (NivaloExecutorPlatform::roomForOtaPhases()): the mailbox holds
    // both of its phases, STARTING and the one that ends it. Only this task posts, so they stay
    // reserved until the job reports them: no phase is ever dropped.
    bool roomForOtaJob() const { return _phases.room(2U); }
    // Inside the executor's OTA step (NivaloExecutorPlatform::otaPhase()): hands phase to the
    // sketch's OTA callback, after any phase before it.
    // - STARTING: true once the sketch has run it; until then wait.service() between looks. False,
    //   at once, when wait.permitted() fails: the job can no longer be activated, so nothing may be
    //   downloaded.
    // - RESTARTING: waits up to RestartingWaitMs.
    // - FAILED: not waited for (the job has ended, and wait.service() must not run).
    // Room for every phase of a job was reserved before its claim (roomForOtaJob()).
    bool handOffPhase(NivaloOtaPhase phase, NivaloHandoffWait &wait);
    // Once, the first time the sketch called Nivalo.loop() from inside one of its callbacks (which
    // did nothing): for a console line.
    bool takeReentryNotice();

    // --- The timer's callback --------------------------------------------------------------------
    // True, once, when the invocation the sketch is running has been running for HandlerBudgetMs
    // since it was taken: restart the board. A late or stale call (the handler returned, or the
    // timer was started again for a later invocation) is false.
    bool handlerOverdue();

    // --- The sketch's task ------------------------------------------------------------------------
    // Both do nothing (false) when called from inside a callback either of them or runGuarded() runs (a
    // handler, an OTA callback or the trial's check that calls Nivalo.loop()), so one callback never replaces
    // another's budget.
    // Runs the oldest OTA phase not yet run, if any, through callback (NULL: none registered),
    // under the handler budget. Never waits. True when it ran one.
    bool runPhase(void (*callback)(NivaloOtaPhase phase));
    // Takes the offered invocation, if any and no OTA phase waits, starts the handler timer, and
    // runs its final check and, only when that passes, its handler; the timer stops when that
    // returns. Never waits. True when it took one.
    bool runOffered();
    // The invocation's token while its handler runs; 0 otherwise.
    uint32_t callToken() const { return _inCall ? _callToken : 0U; }
    // A handler or OTA callback is running (a nested Nivalo.loop() does nothing).
    bool insideCallback() const { return _inCallback; }
    // Runs run(context), the sketch's other code that Nivalo.loop() calls (the check of updates on trial), as a
    // callback: Nivalo.loop() inside it does nothing. False, and run isn't called, from inside a callback.
    bool runGuarded(void (*run)(void *context), void *context);
    // The terminal outcome of invocation token, whose handler is returning or has returned PENDING:
    // once, and only for the last invocation this task ran. message is NULL or 1-95 bytes of text
    // (anything else is left out). False for 0, a stale or repeated token, PENDING, or a full
    // mailbox.
    bool complete(uint32_t token, NivaloFunctionOutcome outcome, const char *message);

private:
    enum State
    {
        IDLE = 0,
        OFFERED,
        TAKEN,
        RETURNED,
        WITHDRAWING
    };
    // What the sketch returns: the handler's outcome, or the final reading's refusal.
    struct Returned
    {
        bool invoked = false;
        NivaloFunctionOutcome outcome = NIVALO_FUNCTION_FAILED;
        NivaloResult refusal;
        bool deferred = false;
    };

    // The executor's offer callback, on the service's task: the invocation is takeable from now on.
    static void offered(void *context);
    void armBudget(uint32_t token);
    void disarmBudget(uint32_t token);

    NivaloExecutor *_executor = NULL;
    NivaloHandoffTimer *_timer = NULL;
    // The invocation the timer runs for (0: none), and when it was taken. Written by the sketch,
    // which stores the time first; the callback claims the token with a compare-and-swap.
    std::atomic<uint32_t> _budgetToken{0U};
    std::atomic<uint32_t> _budgetSinceMs{0U};
    std::atomic<uint8_t> _state{IDLE};
    // Written by the sketch while it holds the slot, read by the service after RETURNED.
    Returned _returned;
    // The sketch's own: the last invocation it ran (its token until another runs), whether its
    // handler is running, and whether its completion was taken already (or it returned a result).
    uint32_t _callToken = 0U;
    bool _inCall = false;
    bool _completionAdmitted = false;
    NivaloMailbox<NivaloHandoffCompletion, 2U> _completions;
    // OTA phases for the sketch, numbered by the service from 1; the last number the sketch has run.
    struct Phase
    {
        NivaloOtaPhase phase;
        uint32_t number;
    };
    NivaloMailbox<Phase, 4U> _phases;
    uint32_t _phasesNumbered = 0U;
    std::atomic<uint32_t> _phaseDone{0U};
    // The sketch's own: one of its callbacks is running. A nested Nivalo.loop() sets reentered,
    // which the service reports once.
    bool _inCallback = false;
    std::atomic<bool> _reentered{false};
    bool _reentryReported = false;
};

#endif
