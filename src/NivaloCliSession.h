#ifndef NIVALO_CLI_SESSION_H
#define NIVALO_CLI_SESSION_H

// The setup protocol on every serial stream the board offers (README, "Setup over USB"): UART0 and,
// on an ESP32-S2, S3 or C3 built with USB CDC on boot (or an S2 with NIVALO_SDK_USB_CDC), the chip's own
// USB as well. Without Arduino,
// so the host tests run it on streams that interleave, stall or disappear (NivaloProvisioning.cpp is
// the device's use).
//
// - Each stream has its own frame buffer, deadline (NivaloCliFrame) and byte budget per pass, and
//   the streams take turns, so a partial frame on one never takes bytes from another, and a busy
//   stream can't starve the other.
// - A read-only request (identify, info, wifi-scan) is answered on the stream it came from, at once,
//   whatever else is going on (a Wi-Fi scan is refused while a change holds the board).
// - One change at a time across every stream and the board's own setup page: while one is held (a
//   USB claim answers once it is done, a provision waits for the identity gate, the setup page's
//   claim or Wi-Fi change runs) or the board is about to restart, another USB mutation is answered
//   {"ok":false,"reason":"busy"} on its own stream before its handler runs, so nothing reads or writes
//   NVS for it. Every stream, the holder's included, goes on being read.
// - A held mutation's reply goes to the stream and request ID that started it.
// - A stream that takes no changes (refuseChanges(): the S2's USB when its receive queue can't hold a
//   whole request, NivaloSerialPorts.h) answers reads as ever and every mutation {"ok":false} with
//   its reason, before its handler runs.
// - Replies are NivaloCliReplyWriter frames. On the SDK's own streams a frame is queued and written
//   in pieces the stream has room for, a little on every poll(). Each frame has its own absolute
//   deadline, WriteDeadlineMs after it was queued: nothing of it is written after that, and a frame
//   queued later never extends it. A stream that queues what it is given (the S2's TinyUSB writer)
//   gets the deadline with each write (add()'s deadlineHint). Nothing here ever waits for a host,
//   so a stalled USB host never holds up UART0, Wi-Fi or the sketch. A stream the sketch passes in
//   (NivaloProvisioningConfig::cliSerial) that is none of the SDK's is written as before, in one write.
// - A request longer than the frame limit is refused {"ok":false} when its schema and request ID are
//   among its first bytes, and counted (takeOversizedRequests()), never handed to a handler.
// - A frame with anything after its JSON object but whitespace (a request cut off before its line
//   end, completed by the next request's, #111) runs neither: it is refused {"ok":false,"reason":
//   "invalid"} with the first object's schema and request ID, never handed to a handler.
//
// Port: int available(), int read(), int availableForWrite(), size_t write(const uint8_t *, size_t).
// Clock: uint32_t nowMs() and void wait() (lets other tasks run for a tick; only drain() calls it).

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "NivaloCliFrame.h"
#include "NivaloCliProvisioningPolicy.h"
#include "NivaloCliReply.h"

enum NivaloCliRequestKind
{
    NIVALO_CLI_REQUEST_UNKNOWN,
    // Changes nothing: answered at once, on any stream, whatever else is going on.
    NIVALO_CLI_REQUEST_READ,
    // Provision, claim and setup code: one at a time.
    NIVALO_CLI_REQUEST_MUTATION
};

inline NivaloCliRequestKind nivaloCliRequestKind(const char *schema)
{
    if (schema == NULL) return NIVALO_CLI_REQUEST_UNKNOWN;
    // A Wi-Fi scan changes nothing stored: it is answered at once, and refused while a change holds
    // the board (NivaloProvisioning::handleCliRead()).
    if (strcmp(schema, NivaloCliIdentifySchema) == 0 || strcmp(schema, NivaloCliInfoSchema) == 0 ||
        strcmp(schema, NivaloCliWifiScanSchema) == 0)
        return NIVALO_CLI_REQUEST_READ;
    if (strcmp(schema, NivaloCliProvisionSchema) == 0 || strcmp(schema, NivaloCliClaimSchema) == 0 ||
        strcmp(schema, NivaloCliSetupCodeSchema) == 0)
        return NIVALO_CLI_REQUEST_MUTATION;
    return NIVALO_CLI_REQUEST_UNKNOWN;
}

// The reply schema for a request schema: the SDK's own constant, never the request's bytes.
inline const char *nivaloCliReplySchema(const char *schema)
{
    static const char *const Schemas[] = {NivaloCliIdentifySchema, NivaloCliInfoSchema, NivaloCliProvisionSchema,
                                          NivaloCliClaimSchema, NivaloCliSetupCodeSchema, NivaloCliWifiScanSchema};
    for (size_t index = 0U; schema != NULL && index < sizeof(Schemas) / sizeof(Schemas[0]); ++index)
        if (strcmp(schema, Schemas[index]) == 0) return Schemas[index];
    return NULL;
}

template <typename Port, typename Clock>
class NivaloCliSession
{
public:
    // UART0 and the chip's USB.
    static const size_t Capacity = 2U;
    // Bytes read from one stream per poll().
    static const size_t BytesPerPass = 256U;
    // How long a queued reply may take to leave on one of the SDK's streams before the rest is
    // dropped. 256 bytes leave a UART at 115200 baud in 22 ms; USB takes them at once while the host
    // reads.
    static const uint32_t WriteDeadlineMs = 250U;
    // Queued replies per stream.
    static const size_t TxFrames = 2U;
    // Told the absolute deadline of the bytes it is about to be given (a stream that queues them).
    typedef void (*DeadlineHint)(Port *port, uint32_t deadlineMs);
    // The request a handler is given is parsed into a document of this size.
    static const size_t RequestDocumentBytes = 4096U;
    // hold()'s stream for a change that no stream started (the setup page, a claim resumed at boot).
    static const size_t NoStream = (size_t)-1;

    explicit NivaloCliSession(size_t maximumLength = NivaloCliProvisioningPolicy::MaximumLineLength,
                              uint32_t frameTimeoutMs = NivaloCliProvisioningPolicy::FrameTimeoutMs)
        : _frames{NivaloCliFrame(maximumLength, frameTimeoutMs), NivaloCliFrame(maximumLength, frameTimeoutMs)}
    {
    }
    NivaloCliSession(const NivaloCliSession &) = delete;
    NivaloCliSession &operator=(const NivaloCliSession &) = delete;

    // A stream and its frame buffer (the maximum length and a NUL). bounded: one of the SDK's own
    // streams, whose replies are queued and written as it takes them; false for a stream of the
    // sketch's, written in one write. False when there is no room, an argument is NULL, or the
    // stream or the buffer is already added.
    bool add(Port *port, char *buffer, bool bounded, DeadlineHint deadlineHint = NULL)
    {
        if (port == NULL || buffer == NULL || _count == Capacity) return false;
        for (size_t index = 0U; index < _count; ++index)
            if (_streams[index].port == port || _streams[index].buffer == buffer) return false;
        Stream_ &added = _streams[_count];
        added.port = port;
        added.buffer = buffer;
        added.bounded = bounded;
        added.deadlineHint = deadlineHint;
        added.queued = 0U;
        _frames[_count].reset(buffer);
        ++_count;
        return true;
    }
    // Back to no streams, nothing held and nothing queued, every partial frame and queued reply
    // wiped: before a configuration is applied again.
    void reset()
    {
        for (size_t index = 0U; index < _count; ++index)
        {
            _frames[index].reset(_streams[index].buffer);
            dropTx(_streams[index]);
            _streams[index] = Stream_();
        }
        _count = 0U;
        _next = 0U;
        release();
        _closed = false;
    }
    size_t count() const { return _count; }
    Port *port(size_t stream) const { return stream < _count ? _streams[stream].port : NULL; }
    Clock &clock() { return _clock; }

    // Sends what each stream takes of its queued replies, then reads what each has (at most
    // BytesPerPass each, the streams in turn) and hands every complete request to handler:
    //   void cliRequestStarted(size_t stream)        a '{' arrived: the console stops writing there
    //   void cliRead(size_t stream, const char *schema, const char *requestId, JsonObject request)
    //   void cliMutate(size_t stream, const char *schema, const char *requestId, JsonObject request)
    // A request that isn't a JSON object with a known schema and a valid requestId is dropped; one with
    // anything after its object but whitespace is refused (dispatch()). A mutation while busy() is
    // refused here, and its handler is not called. Never waits.
    template <typename Handler>
    void poll(Handler &handler)
    {
        pump();
        for (size_t turn = 0U; turn < _count; ++turn) serviceStream((_next + turn) % _count, handler);
        if (_count > 0U) _next = (_next + 1U) % _count;
    }

    // Sends what each stream takes of its queued replies now; drops what is past its deadline.
    void pump()
    {
        for (size_t index = 0U; index < _count; ++index) pumpStream(_streams[index]);
    }
    // Nothing queued on any stream.
    bool idle() const
    {
        for (size_t index = 0U; index < _count; ++index)
            if (_streams[index].queued > 0U) return false;
        return true;
    }
    // Before a restart: pumps until nothing is queued or untilMs (an absolute nowMs() time) passes.
    void drain(uint32_t untilMs)
    {
        for (pump(); !idle() && (int32_t)(untilMs - _clock.nowMs()) > 0; pump()) _clock.wait();
    }
    // Replies dropped or cut short since the last call (for one console line).
    uint32_t takeCutReplies()
    {
        const uint32_t cut = _cut;
        _cut = 0U;
        return cut;
    }
    // Requests over the frame limit since the last call (for one console line).
    uint32_t takeOversizedRequests()
    {
        const uint32_t oversized = _oversized;
        _oversized = 0U;
        return oversized;
    }
    // The identify reply's device ID hint: a USB provision would be admitted only while nothing else
    // holds the gate, so a busy session advertises none (journalDeviceId otherwise).
    const char *provisionableDeviceId(const char *journalDeviceId) const { return busy() ? NULL : journalDeviceId; }

    // A reply on stream, as one NivaloCliReplyWriter frame: queued on the SDK's streams (true when it
    // fits a frame), written at once on the sketch's (true when the stream took all of it).
    bool reply(size_t stream, JsonVariantConst response)
    {
        if (stream >= _count) return false;
        Stream_ &target = _streams[stream];
        if (!target.bounded) return NivaloCliReplyWriter::write(*target.port, response);
        // Two frames queue; a third makes room by dropping the oldest, which then counts as cut (the
        // new frame's leading "\n" ends whatever of it the host got).
        if (target.queued == TxFrames) dropHead(target);
        TxFrame &slot = target.tx[(target.head + target.queued) % TxFrames];
        slot.length = 0U;
        if (!NivaloCliReplyWriter::write(slot, response)) return false;
        slot.sent = 0U;
        slot.deadline = _clock.nowMs() + WriteDeadlineMs;
        ++target.queued;
        target.replied = true;
        pumpStream(target);
        return true;
    }
    // Nothing of stream's replies is queued here any more (its port may still hold them).
    bool streamIdle(size_t stream) const { return stream >= _count || _streams[stream].queued == 0U; }
    // Whether stream got a reply since the last call (NivaloProvisioning pumps it out before going on).
    bool takeReplied(size_t stream)
    {
        if (stream >= _count || !_streams[stream].replied) return false;
        _streams[stream].replied = false;
        return true;
    }
    // The reply every refusal is: {"schema","requestId","ok"}.
    bool replyHead(size_t stream, const char *schema, const char *requestId, bool ok)
    {
        StaticJsonDocument<192> response;
        nivaloCliReplyHead(response.to<JsonObject>(), schema, requestId, ok);
        return reply(stream, response);
    }

    // A refusal with its reason (a constant, referenced): {"schema","requestId","ok":false,"reason"}.
    bool replyRefusal(size_t stream, const char *schema, const char *requestId, const char *reason)
    {
        StaticJsonDocument<192> response;
        nivaloCliReplyHead(response.to<JsonObject>(), schema, requestId, false);
        response["reason"] = reason;
        return reply(stream, response);
    }

    // From now on stream refuses every change, with reason (a constant, referenced). False for no
    // such stream or no reason.
    bool refuseChanges(size_t stream, const char *reason)
    {
        if (stream >= _count || reason == NULL) return false;
        _streams[stream].changesRefused = reason;
        return true;
    }
    // Why stream refuses changes, or NULL when it takes them.
    const char *changesRefused(size_t stream) const { return stream < _count ? _streams[stream].changesRefused : NULL; }

    // A change is held, or the board is about to restart: every USB mutation is refused.
    bool busy() const { return _held || _closed; }
    // The change that request started on stream answers later: from now on the session is busy, and
    // its reply goes to that stream and request ID (replyToHolder()). With stream NoStream (and any
    // requestId) a change no stream started, which answers nobody. kind is the caller's, returned by
    // heldKind(). False, with nothing held, when busy or the arguments are not valid.
    bool hold(size_t stream, const char *requestId, int kind)
    {
        if (busy()) return false;
        if (stream == NoStream)
        {
            _heldRequestId[0] = '\0';
        }
        else
        {
            if (stream >= _count || requestId == NULL ||
                !NivaloCliProvisioningPolicy::isRequestId(requestId, strlen(requestId)))
                return false;
            memcpy(_heldRequestId, requestId, strlen(requestId) + 1U);
        }
        _held = true;
        _holder = stream;
        _heldKind = kind;
        return true;
    }
    bool held() const { return _held; }
    int heldKind() const { return _held ? _heldKind : 0; }
    // The holder's stream, or NoStream for a change no stream started (or nothing held).
    size_t holder() const { return _held ? _holder : NoStream; }
    const char *heldRequestId() const { return _held && _holder != NoStream ? _heldRequestId : NULL; }
    bool replyToHolder(JsonVariantConst response) { return _held && _holder != NoStream && reply(_holder, response); }
    // The held change is over: its request ID is wiped.
    void release()
    {
        volatile char *wipe = _heldRequestId;
        for (size_t index = 0U; index < sizeof(_heldRequestId); ++index) wipe[index] = '\0';
        _held = false;
        _holder = NoStream;
        _heldKind = 0;
    }
    // The board restarts shortly: every later mutation is refused.
    void closeMutations() { _closed = true; }

private:
    // One queued frame, as NivaloCliReplyWriter writes it, with its own deadline.
    struct TxFrame
    {
        uint8_t bytes[NivaloCliReplyWriter::Capacity];
        size_t length = 0U;
        size_t sent = 0U;
        uint32_t deadline = 0U;
        size_t write(const uint8_t *data, size_t size)
        {
            if (size > sizeof(bytes) - length) return 0U;
            memcpy(bytes + length, data, size);
            length += size;
            return size;
        }
    };

    struct Stream_
    {
        Port *port = NULL;
        char *buffer = NULL;
        bool bounded = false;
        DeadlineHint deadlineHint = NULL;
        const char *changesRefused = NULL;
        TxFrame tx[TxFrames];
        size_t head = 0U;
        size_t queued = 0U;
        bool replied = false;
    };

    // The oldest queued frame goes, wiped; counted as cut unless all of it was sent.
    void dropHead(Stream_ &stream)
    {
        TxFrame &frame = stream.tx[stream.head];
        if (frame.sent < frame.length) ++_cut;
        volatile uint8_t *wipe = frame.bytes;
        for (size_t index = 0U; index < frame.length; ++index) wipe[index] = 0U;
        frame.length = frame.sent = 0U;
        stream.head = (stream.head + 1U) % TxFrames;
        --stream.queued;
    }
    void dropTx(Stream_ &stream)
    {
        while (stream.queued > 0U) dropHead(stream);
        stream.head = 0U;
    }

    // Writes what the stream takes of its frames, oldest first. A frame past its deadline is dropped
    // before anything more of it is written.
    void pumpStream(Stream_ &stream)
    {
        while (stream.queued > 0U)
        {
            TxFrame &frame = stream.tx[stream.head];
            if ((int32_t)(_clock.nowMs() - frame.deadline) >= 0)
            {
                dropHead(stream);
                continue;
            }
            const int room = stream.port->availableForWrite();
            const size_t left = frame.length - frame.sent;
            const size_t piece = room <= 0 ? 0U : ((size_t)room < left ? (size_t)room : left);
            if (piece == 0U) break;
            if (stream.deadlineHint != NULL) stream.deadlineHint(stream.port, frame.deadline);
            size_t taken = stream.port->write(frame.bytes + frame.sent, piece);
            if (taken > piece) taken = piece;
            frame.sent += taken;
            if (frame.sent == frame.length)
                dropHead(stream);
            else if (taken == 0U)
                break;
        }
    }

    template <typename Handler>
    void serviceStream(size_t stream, Handler &handler)
    {
        Stream_ &source = _streams[stream];
        NivaloCliFrame &frame = _frames[stream];
        // A partial frame past its deadline is wiped.
        frame.expire(_clock.nowMs(), source.buffer);
        for (size_t taken = 0U; taken < BytesPerPass && source.port->available() > 0; ++taken)
        {
            const int next = source.port->read();
            if (next < 0) break;
            if (next == '{') handler.cliRequestStarted(stream);
            const NivaloCliFrameResult result = frame.push(static_cast<char>(next), _clock.nowMs(), source.buffer);
            if (result == NIVALO_CLI_FRAME_READY)
            {
                const size_t length = frame.length();
                source.buffer[length] = '\0';
                dispatch(stream, source.buffer, length, handler);
                frame.reset(source.buffer);
            }
            else if (result == NIVALO_CLI_FRAME_DROPPED)
            {
                if (frame.overflowed()) refuseOversized(stream, source.buffer, frame.length());
                frame.reset(source.buffer);
            }
        }
    }

    // A request over the frame limit: refused on its stream when its schema and request ID are among
    // the bytes kept (as both clients write them first), never handed to a handler.
    void refuseOversized(size_t stream, const char *kept, size_t length)
    {
        ++_oversized;
        char schema[40] = {0};
        char requestId[33] = {0};
        if (!member(kept, length, "\"schema\":\"", schema, sizeof(schema)) ||
            !member(kept, length, "\"requestId\":\"", requestId, sizeof(requestId)) ||
            !NivaloCliProvisioningPolicy::isRequestId(requestId, strlen(requestId)))
            return;
        const char *reply = nivaloCliReplySchema(schema);
        if (reply != NULL) (void)replyRefusal(stream, reply, requestId, NivaloClaimFailureInvalid);
    }
    // The plain string value after key in text: 1 to capacity - 1 characters up to the closing quote,
    // without escapes. The value is measured first and copied once, with its checked length.
    static bool member(const char *text, size_t length, const char *key, char *value, size_t capacity)
    {
        const size_t keyLength = strlen(key);
        for (size_t at = 0U; at + keyLength <= length; ++at)
        {
            if (memcmp(text + at, key, keyLength) != 0) continue;
            const char *start = text + at + keyLength;
            const char *end = static_cast<const char *>(memchr(start, '"', length - at - keyLength));
            if (end == NULL) return false;
            const size_t size = (size_t)(end - start);
            if (size == 0U || size >= capacity || memchr(start, '\\', size) != NULL) return false;
            memcpy(value, start, size);
            value[size] = '\0';
            return true;
        }
        return false;
    }

    // A frame's bytes for ArduinoJson, counted as it reads them (objectEnd()).
    struct CountingReader_
    {
        const char *at;
        const char *end;
        int read() { return at < end ? (int)(unsigned char)*at++ : -1; }
        size_t readBytes(char *buffer, size_t length)
        {
            size_t taken = 0U;
            while (taken < length && at < end) buffer[taken++] = *at++;
            return taken;
        }
    };
    // Where the value line starts with ends, as ArduinoJson skips it: after an object's closing brace,
    // the last byte ArduinoJson reads of it. A filter that keeps nothing skips the whole value, so
    // nothing of it (a code, a password) is copied anywhere. Only a boundary, not a validation: the
    // skip is more lenient than the parse (a member without a value passes it), so dispatch()'s parse
    // still decides whether line is a request. For an object that parse accepts, both stop at the
    // same brace. False when ArduinoJson can't skip a value from line's start.
    static bool objectEnd(const char *line, size_t length, size_t &end)
    {
        CountingReader_ reader = {line, line + length};
        StaticJsonDocument<16> nothing;
        if (deserializeJson(nothing, reader, DeserializationOption::Filter(JsonVariantConst())) != DeserializationError::Ok)
            return false;
        end = (size_t)(reader.at - line);
        return true;
    }
    // Only JSON whitespace: space, tab, line feed and carriage return.
    static bool blank(const char *text, size_t length)
    {
        for (size_t index = 0U; index < length; ++index)
            if (text[index] != ' ' && text[index] != '\t' && text[index] != '\n' && text[index] != '\r') return false;
        return true;
    }

    // A frame is one request: one JSON object, and nothing after it but whitespace. A frame with more
    // (a request cut off before its line end, completed by the next request's) runs nothing: it is
    // refused invalid with the first object's schema and request ID, the request it would have run.
    // The request after it gets no answer; sent again on its own, it runs. ArduinoJson parses
    // the request in place (its strings stay in the frame buffer, which is wiped after), so where the
    // object ends is read first, before the parse changes the buffer.
    template <typename Handler>
    void dispatch(size_t stream, char *line, size_t length, Handler &handler)
    {
        size_t end = 0U;
        if (!objectEnd(line, length, end)) return;
        const bool extra = !blank(line + end, length - end);
        DynamicJsonDocument request(RequestDocumentBytes);
        if (deserializeJson(request, line, length) != DeserializationError::Ok || !request.is<JsonObject>()) return;
        JsonObject root = request.as<JsonObject>();
        const char *schema = root["schema"].as<const char *>();
        const char *requestId = root["requestId"].as<const char *>();
        if (schema == NULL || requestId == NULL ||
            !NivaloCliProvisioningPolicy::isRequestId(requestId, strlen(requestId)))
            return;
        if (extra)
        {
            const char *replySchema = nivaloCliReplySchema(schema);
            if (replySchema != NULL) (void)replyRefusal(stream, replySchema, requestId, NivaloClaimFailureInvalid);
            return;
        }
        switch (nivaloCliRequestKind(schema))
        {
        case NIVALO_CLI_REQUEST_READ:
            handler.cliRead(stream, nivaloCliReplySchema(schema), requestId, root);
            break;
        case NIVALO_CLI_REQUEST_MUTATION:
            if (_streams[stream].changesRefused != NULL)
                (void)replyRefusal(stream, nivaloCliReplySchema(schema), requestId, _streams[stream].changesRefused);
            else if (busy())
                (void)replyRefusal(stream, nivaloCliReplySchema(schema), requestId, NivaloCliReasonBusy);
            else
                handler.cliMutate(stream, nivaloCliReplySchema(schema), requestId, root);
            break;
        case NIVALO_CLI_REQUEST_UNKNOWN:
        default:
            break;
        }
    }

    Clock _clock;
    Stream_ _streams[Capacity];
    NivaloCliFrame _frames[Capacity];
    size_t _count = 0U;
    size_t _next = 0U;
    bool _held = false;
    bool _closed = false;
    size_t _holder = NoStream;
    int _heldKind = 0;
    uint32_t _cut = 0U;
    uint32_t _oversized = 0U;
    // 32 hex digits (isRequestId()) and a NUL.
    char _heldRequestId[33] = {0};
};

// Frame buffers for the stock streams (NivaloProvisioning::begin()): streams[0] the chip's USB and
// streams[1] UART0 when there are two, else streams[0] alone. UART0's buffer is allocated first, so
// setup over UART0 never depends on the USB port's: when the USB port's can't be had it is left out,
// and UART0 moves to streams[0] with its buffer. buffers keeps each stream's buffer for it (a NULL
// one is allocated); allocate() returns a buffer or NULL. Returns how many streams have a buffer, in
// order; 0 when UART0 (or the only stream) has none.
template <typename Port, typename Allocate>
size_t nivaloCliStockBuffers(Port *(&streams)[2], char *(&buffers)[2], size_t count, Allocate allocate)
{
    if (count > 2U) return 0U;
    for (size_t index = count; index-- > 0U;)
        if (buffers[index] == NULL) buffers[index] = allocate();
    if (count == 0U) return 0U;
    if (buffers[count - 1U] == NULL) return 0U;
    if (count == 2U && buffers[0] == NULL)
    {
        streams[0] = streams[1];
        streams[1] = NULL;
        buffers[0] = buffers[1];
        buffers[1] = NULL;
        return 1U;
    }
    return count;
}
#endif
