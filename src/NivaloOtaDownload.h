#ifndef NIVALO_OTA_DOWNLOAD_H
#define NIVALO_OTA_DOWNLOAD_H

// An update's download, alone (#172): once the update is claimed and its acceptance has reached the broker, the
// board ends its MQTT connection (a graceful `end`, DISCONNECT) and downloads with no other secure connection
// open, so an update never needs more memory than the board's own connection. A try that couldn't start or broke
// off is tried again from the start, up to three more times, 5, 15 and 45 s apart, while the update's deadline
// allows it; a wrong image or a refusal (HTTP 4xx) never. Then the result: a verified image restarts the board as
// before; anything else connects again and reports the result there. Arduino-free: the device drives it
// (NivaloDevice::serviceDownload()), the host tests run it on a clock of their own.

#include <stddef.h>
#include <stdint.h>

#include "NivaloExecutor.h"

// Why a try failed.
enum NivaloDownloadFailure : uint8_t
{
    NIVALO_DOWNLOAD_FAILURE_NONE = 0,
    // Worth another try: no connection (DNS, TCP, TLS), a transfer that broke off or stalled, a server error
    // (HTTP 5xx), no memory for the connection (nivaloTlsShortOfMemory()) or the transfer.
    NIVALO_DOWNLOAD_FAILURE_CONNECTION,
    NIVALO_DOWNLOAD_FAILURE_TRANSFER,
    NIVALO_DOWNLOAD_FAILURE_SERVER,
    NIVALO_DOWNLOAD_FAILURE_MEMORY,
    // For good: the server refused it (HTTP 4xx, or an answer that isn't the image), the image is wrong (size,
    // SHA-256, identity, chip, layout), the URL or the update slot can't be used.
    NIVALO_DOWNLOAD_FAILURE_REFUSED,
    NIVALO_DOWNLOAD_FAILURE_IMAGE,
    NIVALO_DOWNLOAD_FAILURE_SLOT
};

inline bool nivaloDownloadRetryable(NivaloDownloadFailure why)
{
    return why == NIVALO_DOWNLOAD_FAILURE_CONNECTION || why == NIVALO_DOWNLOAD_FAILURE_TRANSFER ||
           why == NIVALO_DOWNLOAD_FAILURE_SERVER || why == NIVALO_DOWNLOAD_FAILURE_MEMORY;
}

// One try's transfer of the image body, Arduino-free (NivaloDevice::downloadFirmware() gives it the stream, the
// update slot and the clock): each failure is set where it happens, which decides whether the download is tried
// again. A stream that stalls, closes or ends short may be; a write into the slot that fails is the slot's, for good.
class NivaloImageTransfer
{
public:
    class Port
    {
    public:
        virtual ~Port() {}
        // Bytes ready now: 0 none yet, below 0 the connection has closed.
        virtual int available() = 0;
        virtual int read(uint8_t *data, size_t length) = 0;
        // Into the digest, the descriptor scanner and the update slot: false when one of them failed.
        virtual bool write(const uint8_t *data, size_t length) = 0;
        // The image header's first 16 bytes: false when they name another chip.
        virtual bool forThisChip(const uint8_t header[16]) = 0;
        // Every serviceMs: the board's own service, then false when the update could no longer be activated.
        virtual bool service() = 0;
        virtual uint32_t nowMs() = 0;
        // Nothing to read yet: a moment for the rest of the board.
        virtual void idle() = 0;
        virtual void progress(uint32_t received) { (void)received; }
    };
    struct Result
    {
        NivaloDownloadFailure why = NIVALO_DOWNLOAD_FAILURE_NONE;
        // The deadline or the clock stopped it.
        bool aborted = false;
        bool otherChip = false;
        uint32_t received = 0U;
        // Every byte arrived and went into the slot; the digest and identity are checked after.
        bool complete() const { return !aborted && why == NIVALO_DOWNLOAD_FAILURE_NONE; }
    };
    static Result run(Port &port, uint32_t sizeBytes, uint8_t *chunk, size_t chunkBytes, uint32_t idleTimeoutMs,
                      uint32_t serviceMs);
};

class NivaloOtaDownload
{
public:
    static const uint8_t MaxTries = 4U;
    // The waits after the first, second and third failed try.
    static uint32_t waitAfterTry(uint8_t tries) { return tries == 1U ? 5000U : (tries == 2U ? 15000U : 45000U); }
    // How long the acceptance may take to reach the broker (its ping answered) before the connection ends anyway:
    // the claim is in the journal, and a redelivery is answered `running`.
    static const uint32_t ConfirmMs = 10000U;
    static const size_t MessageBytes = 95U;

    enum Action
    {
        NOTHING = 0,
        // A PINGREQ behind the acceptance: its answer proves the broker has everything before it.
        SEND_PING,
        // A graceful `end`, DISCONNECT, and no new connection until the download is over.
        END_CONNECTION,
        // One try, from the start.
        TRY_NOW,
        // Over: connect again (unless the board restarts) and give the executor outcome() with message().
        COMPLETE
    };

    // What a pass needs of the board (NivaloDevice::serviceDownload()).
    class Host
    {
    public:
        virtual ~Host() {}
        virtual uint32_t nowMs() = 0;
        // A PINGREQ on the connection.
        virtual void sendPing() = 0;
        // The graceful end, DISCONNECT, the connection held down; what the connection agreed and asked ends with it
        // (the poller, a sleep poll, the trial's connection).
        virtual void endConnection() = 0;
        // One try, from the start: its outcome, why it failed and the HTTP status when the server answered one.
        virtual NivaloDownloadOutcome tryOnce(NivaloDownloadFailure *why, int *httpStatus) = 0;
        // The board's own work went on until nowMs (after every try, and at the end): a sleep's minute counts from
        // the last of it (NivaloSleep::workSeen()).
        virtual void worked(uint32_t nowMs) = 0;
        // A try failed and the next comes after waitMs: the console's line.
        virtual void retrying(NivaloDownloadFailure why, uint32_t waitMs) = 0;
        // Over: the connection comes back and the executor gets outcome with message (empty for none).
        virtual void complete(uint32_t token, NivaloDownloadOutcome outcome, const char *message) = 0;
    };
    // Each pass while active(): the next step on host. ackOut, lastInboundMs and permitted as for next().
    void pass(Host &host, bool ackOut, uint32_t lastInboundMs, bool permitted);

    // The executor's download with token, right after the claim and its acceptance.
    void start(uint32_t token, uint32_t nowMs)
    {
        *this = NivaloOtaDownload();
        _token = token;
        _step = CONFIRM;
        _sinceMs = nowMs;
    }
    bool active() const { return _step != IDLE; }
    // Under way from start() to COMPLETE, waits between tries included: the board's own work, for a sleep too.
    // Between start() and COMPLETE: the board has ended its connection for the download, or is about to.
    bool away() const { return _step == TRY || _step == WAIT || _step == OVER; }
    uint32_t token() const { return _token; }

    // What comes next, each pass. ackOut: the acceptance left the queue; lastInboundMs: when the broker was last
    // heard (its answer to the ping); permitted: NivaloExecutor::deadlinePermits(), read before a try is due.
    Action next(uint32_t nowMs, bool ackOut, uint32_t lastInboundMs, bool permitted)
    {
        switch (_step)
        {
        case CONFIRM:
            if (ackOut && !_pinged)
            {
                _pinged = true;
                _pingMs = nowMs;
                return SEND_PING;
            }
            if ((_pinged && (int32_t)(lastInboundMs - _pingMs) >= 0 && lastInboundMs != 0U) ||
                nowMs - _sinceMs >= ConfirmMs)
            {
                _step = ENDING;
                return END_CONNECTION;
            }
            return NOTHING;
        case ENDING:
            return NOTHING;
        case TRY:
            if (!permitted) return complete(NIVALO_DOWNLOAD_ABORTED);
            return TRY_NOW;
        case WAIT:
            if (!permitted) return complete(NIVALO_DOWNLOAD_ABORTED);
            if ((int32_t)(nowMs - _waitUntilMs) < 0) return NOTHING;
            _step = TRY;
            return TRY_NOW;
        case OVER:
            _step = IDLE;
            return COMPLETE;
        case IDLE:
        default:
            return NOTHING;
        }
    }
    // The connection has ended (END_CONNECTION done).
    void ended()
    {
        if (_step == ENDING) _step = TRY;
    }
    // A try (TRY_NOW) ended: its outcome, why it failed, and an HTTP status when the server answered one.
    void tried(uint32_t nowMs, NivaloDownloadOutcome outcome, NivaloDownloadFailure why, int httpStatus = 0)
    {
        if (_step != TRY) return;
        _tries++;
        _why = why;
        _httpStatus = httpStatus;
        if (outcome == NIVALO_DOWNLOAD_REJECTED && nivaloDownloadRetryable(why) && _tries < MaxTries)
        {
            _step = WAIT;
            _waitUntilMs = nowMs + waitAfterTry(_tries);
            return;
        }
        (void)complete(outcome);
    }
    // After a failed try that waits: how long, for the console.
    uint32_t waitMs() const { return _tries == 0U ? 0U : waitAfterTry(_tries); }
    uint8_t tries() const { return _tries; }
    NivaloDownloadFailure why() const { return _why; }
    int httpStatus() const { return _httpStatus; }
    // COMPLETE's outcome for the executor, and the result's message (empty for a verified image).
    NivaloDownloadOutcome outcome() const { return _outcome; }
    const char *message() const { return _message; }

    // Plain words for why, as the console and the result's message say it.
    static const char *describe(NivaloDownloadFailure why)
    {
        switch (why)
        {
        case NIVALO_DOWNLOAD_FAILURE_CONNECTION: return "no connection to the server";
        case NIVALO_DOWNLOAD_FAILURE_TRANSFER: return "the connection broke off";
        case NIVALO_DOWNLOAD_FAILURE_SERVER: return "the server failed";
        case NIVALO_DOWNLOAD_FAILURE_MEMORY: return "not enough free memory: the sketch and its libraries must use less";
        case NIVALO_DOWNLOAD_FAILURE_REFUSED: return "the server refused it";
        case NIVALO_DOWNLOAD_FAILURE_IMAGE: return "the image doesn't match the signed update";
        case NIVALO_DOWNLOAD_FAILURE_SLOT: return "the update slot couldn't be written";
        case NIVALO_DOWNLOAD_FAILURE_NONE:
        default: return "it failed";
        }
    }

private:
    enum Step : uint8_t
    {
        IDLE = 0,
        CONFIRM,
        ENDING,
        TRY,
        WAIT,
        OVER
    };

    Action complete(NivaloDownloadOutcome outcome)
    {
        _outcome = outcome;
        _message[0] = '\0';
        if (outcome != NIVALO_DOWNLOAD_VERIFIED) writeMessage();
        _step = OVER;
        // Reported at the next pass, so the device's own lines come first.
        return NOTHING;
    }

    void writeMessage();

    uint32_t _token = 0U;
    Step _step = IDLE;
    uint32_t _sinceMs = 0U;
    bool _pinged = false;
    uint32_t _pingMs = 0U;
    uint8_t _tries = 0U;
    uint32_t _waitUntilMs = 0U;
    NivaloDownloadFailure _why = NIVALO_DOWNLOAD_FAILURE_NONE;
    int _httpStatus = 0;
    NivaloDownloadOutcome _outcome = NIVALO_DOWNLOAD_REJECTED;
    char _message[MessageBytes + 1U] = {0};
};

#endif
