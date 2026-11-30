#ifndef NIVALO_HANDOFF_H
#define NIVALO_HANDOFF_H

// The one-slot handoff of a claimed generic invocation from the task that owns the executor (the
// Nivalo service, Nivalo.cpp) to the task that runs its handler (the sketch's loop()). Without
// Arduino, so the host tests run it, also on two real threads.
//
// Exactly one task at a time touches the executor, the clock it reads, the prepared arguments and
// the invocation. The slot's state says which:
// - IDLE or SERVICE: the service owns them (nothing is offered, or it is in its pass);
// - OFFERED: an invocation waits and neither task touches anything. One compare-and-swap decides
//   what comes next: the sketch takes the invocation, or the service starts its next pass;
// - TAKEN: the sketch owns them. It takes the final fresh clock reading and, only when that
//   permits the effect, calls the handler, back to back. The service parks: it touches nothing;
// - RETURNED: the sketch is done; the service owns them again and records the result.
// So the reading that authorises an effect is taken on the handler's task immediately before the
// handler, after every service step of the invocation. A waiting invocation is withdrawn (expired,
// clock_unsynced) only during a service pass, while the sketch cannot take it; once taken, it is
// never timed out as a no-effect failure, and never offered again.
//
// A handler that returns PENDING leaves its invocation open. The sketch completes it later, once,
// with outcome and message as one record (complete()); the service applies the record while the
// token is still the executor's active invocation. An early completion (made before the handler
// returned PENDING) waits for that; one made by a handler that then returned a result is dropped.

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

class NivaloHandoff
{
public:
    NivaloHandoff() {}
    NivaloHandoff(const NivaloHandoff &) = delete;
    NivaloHandoff &operator=(const NivaloHandoff &) = delete;

    // Before either task uses it: invocations of executor are handed off from now on.
    void attach(NivaloExecutor &executor);

    // --- The service's task ---------------------------------------------------------------------
    // First thing in a pass: records the result of an invocation the sketch returned. False while
    // the sketch holds an invocation: then touch nothing the executor, the clock or the arguments
    // use in this pass, and don't call endService().
    bool beginService();
    // Last thing in a pass beginService() allowed: an invocation the executor offered becomes
    // takeable, unless a fresh reading refuses it now; then it is withdrawn and its refusal
    // recorded.
    void endService();
    // In a pass: the next completion the sketch queued. Apply it only when completionApplies().
    bool takeCompletion(NivaloHandoffCompletion *completion);
    // The completion belongs to the executor's active invocation, whose handler has returned
    // PENDING. Anything else (a stale token, a handler that returned a result) is dropped.
    bool completionApplies(const NivaloHandoffCompletion &completion) const;

    // --- The sketch's task ------------------------------------------------------------------------
    // Takes the offered invocation, if any, and runs its final check and, only when that passes,
    // its handler. Never waits. True when it took one.
    bool runOffered();
    // The invocation's token while its handler runs; 0 otherwise.
    uint32_t callToken() const { return _inCall ? _callToken : 0U; }
    // The terminal outcome of invocation token, whose handler is returning or has returned PENDING:
    // once, and only for the last invocation this task ran. message is NULL or 1-95 bytes of text
    // (anything else is left out). False for 0, a stale or repeated token, PENDING, or a full
    // mailbox.
    bool complete(uint32_t token, NivaloFunctionOutcome outcome, const char *message);

private:
    enum State
    {
        IDLE = 0,
        SERVICE,
        OFFERED,
        TAKEN,
        RETURNED
    };
    // What the sketch returns: the handler's outcome, or the final reading's refusal.
    struct Returned
    {
        bool invoked = false;
        NivaloFunctionOutcome outcome = NIVALO_FUNCTION_FAILED;
        NivaloResult refusal;
        bool deferred = false;
    };

    NivaloExecutor *_executor = NULL;
    std::atomic<uint8_t> _state{IDLE};
    // Written by the sketch while it holds the slot, read by the service after RETURNED.
    Returned _returned;
    // The sketch's own: the last invocation it ran, while it may still be completed.
    uint32_t _callToken = 0U;
    bool _inCall = false;
    NivaloMailbox<NivaloHandoffCompletion, 2U> _completions;
};

#endif
