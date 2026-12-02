#ifndef NIVALO_CLI_SESSION_H
#define NIVALO_CLI_SESSION_H

// The setup protocol on every serial stream the board offers (README, "Setup over USB"): UART0 and,
// on an ESP32-S2, S3 or C3 built with USB CDC on boot, the chip's own USB as well. Without Arduino,
// so the host tests run it on streams that interleave, stall or disappear (NivaloProvisioning.cpp is
// the device's use).
//
// - Each stream has its own frame buffer, deadline (NivaloCliFrame) and byte budget per pass, and
//   the streams take turns, so a partial frame on one never takes bytes from another, and a busy
//   stream can't starve the other.
// - A read-only request (identify, info) is answered on the stream it came from, at once.
// - One mutation (provision, claim, setup code) at a time across every stream. While one is held (a
//   claim answers once it is done, a provision waits for the identity gate) or the board is about to
//   restart, another is refused with {"ok":false} on its own stream before its handler runs, so
//   nothing reads or writes NVS for it.
// - A held mutation's reply goes to the stream and request ID that started it. A held provision also
//   stops its own stream being read until it is answered, as before; the other stream is still read.
// - Replies are NivaloCliReplyWriter frames. On the SDK's own streams a reply is written in pieces
//   the stream has room for and given up after WriteDeadlineMs, so a host that stops reading, or a
//   cable pulled out, costs at most that and never stalls the service loop. A stream the sketch
//   passes in (NivaloProvisioningConfig::cliSerial) is written as before, in one write.
//
// Port: int available(), int read(), int availableForWrite(), size_t write(const uint8_t *, size_t).
// Clock: uint32_t nowMs() and void wait() (lets other tasks run for a tick).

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
    if (strcmp(schema, NivaloCliIdentifySchema) == 0 || strcmp(schema, NivaloCliInfoSchema) == 0)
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
                                          NivaloCliClaimSchema, NivaloCliSetupCodeSchema};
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
    // Bytes read from one stream per poll(), as before with one.
    static const size_t BytesPerPass = 256U;
    // The longest a reply may take on one of the SDK's streams. 256 bytes leave a UART at 115200
    // baud in 22 ms; USB takes them at once while the host reads.
    static const uint32_t WriteDeadlineMs = 250U;
    // The request a handler is given is parsed into a document of this size (as before).
    static const size_t RequestDocumentBytes = 4096U;

    explicit NivaloCliSession(size_t maximumLength = NivaloCliProvisioningPolicy::MaximumLineLength,
                              uint32_t frameTimeoutMs = NivaloCliProvisioningPolicy::FrameTimeoutMs)
        : _frames{NivaloCliFrame(maximumLength, frameTimeoutMs), NivaloCliFrame(maximumLength, frameTimeoutMs)}
    {
    }
    NivaloCliSession(const NivaloCliSession &) = delete;
    NivaloCliSession &operator=(const NivaloCliSession &) = delete;

    // A stream and its frame buffer (the maximum length and a NUL). bounded: one of the SDK's own
    // streams, whose replies go out in pieces within WriteDeadlineMs; false for a stream the sketch
    // passed in. False when there is no room, an argument is NULL, or the stream is already added.
    bool add(Port *port, char *buffer, bool bounded)
    {
        if (port == NULL || buffer == NULL || _count == Capacity) return false;
        for (size_t index = 0U; index < _count; ++index)
            if (_streams[index].port == port) return false;
        _streams[_count].port = port;
        _streams[_count].buffer = buffer;
        _streams[_count].bounded = bounded;
        _frames[_count].reset(buffer);
        ++_count;
        return true;
    }
    size_t count() const { return _count; }
    Port *port(size_t stream) const { return stream < _count ? _streams[stream].port : NULL; }
    Clock &clock() { return _clock; }

    // Reads what each stream has (at most BytesPerPass each, the streams in turn) and hands every
    // complete request to handler:
    //   void cliRequestStarted(size_t stream)        a '{' arrived: the console stops writing there
    //   void cliRead(size_t stream, const char *schema, const char *requestId, JsonObject request)
    //   void cliMutate(size_t stream, const char *schema, const char *requestId, JsonObject request)
    // A request that isn't a JSON object with a known schema and a valid requestId is dropped, as
    // before. A mutation while busy() is refused here, and its handler is not called.
    template <typename Handler>
    void poll(Handler &handler)
    {
        for (size_t turn = 0U; turn < _count; ++turn) serviceStream((_next + turn) % _count, handler);
        if (_count > 0U) _next = (_next + 1U) % _count;
    }

    // A reply on stream, as one NivaloCliReplyWriter frame. False when it was not all written.
    bool reply(size_t stream, JsonVariantConst response)
    {
        if (stream >= _count) return false;
        Stream_ &target = _streams[stream];
        if (!target.bounded) return NivaloCliReplyWriter::write(*target.port, response);
        BoundedPort bounded(*target.port, _clock);
        return NivaloCliReplyWriter::write(bounded, response);
    }
    // The reply every refusal is: {"schema","requestId","ok"}.
    bool replyHead(size_t stream, const char *schema, const char *requestId, bool ok)
    {
        StaticJsonDocument<192> response;
        nivaloCliReplyHead(response.to<JsonObject>(), schema, requestId, ok);
        return reply(stream, response);
    }

    // A mutation is held, or the board is about to restart: every other mutation is refused.
    bool busy() const { return _held || _closed; }
    // The mutation that request started on stream answers later: from now on the session is busy,
    // and its reply goes to that stream and request ID (replyToHolder()). pauseStream: nothing more
    // is read from that stream until release(). kind is the caller's, returned by heldKind(). False,
    // with nothing held, when busy or the arguments are not valid.
    bool hold(size_t stream, const char *requestId, int kind, bool pauseStream)
    {
        if (busy() || stream >= _count || requestId == NULL ||
            !NivaloCliProvisioningPolicy::isRequestId(requestId, strlen(requestId)))
            return false;
        memcpy(_heldRequestId, requestId, strlen(requestId) + 1U);
        _held = true;
        _holder = stream;
        _heldKind = kind;
        _paused = pauseStream;
        return true;
    }
    bool held() const { return _held; }
    int heldKind() const { return _held ? _heldKind : 0; }
    size_t holder() const { return _holder; }
    const char *heldRequestId() const { return _held ? _heldRequestId : NULL; }
    bool replyToHolder(JsonVariantConst response) { return _held && reply(_holder, response); }
    // The held mutation is over: its request ID is wiped and its stream read again.
    void release()
    {
        volatile char *wipe = _heldRequestId;
        for (size_t index = 0U; index < sizeof(_heldRequestId); ++index) wipe[index] = '\0';
        _held = false;
        _paused = false;
        _heldKind = 0;
    }
    // The board restarts shortly: every later mutation is refused.
    void closeMutations() { _closed = true; }
    bool paused(size_t stream) const { return _held && _paused && stream == _holder; }

private:
    struct Stream_
    {
        Port *port = NULL;
        char *buffer = NULL;
        bool bounded = false;
    };

    // A port as NivaloCliReplyWriter writes to it: all of a frame within WriteDeadlineMs, in pieces
    // the port says it has room for. What it returns is what the port took.
    class BoundedPort
    {
    public:
        BoundedPort(Port &port, Clock &clock) : _port(port), _clock(clock) {}
        size_t write(const uint8_t *data, size_t length)
        {
            size_t written = 0U;
            const uint32_t started = _clock.nowMs();
            while (written < length)
            {
                const int room = _port.availableForWrite();
                if (room > 0)
                {
                    const size_t piece = (size_t)room < length - written ? (size_t)room : length - written;
                    size_t taken = _port.write(data + written, piece);
                    if (taken > piece) taken = piece;
                    written += taken;
                    if (taken == piece) continue;
                }
                if ((uint32_t)(_clock.nowMs() - started) >= WriteDeadlineMs) break;
                _clock.wait();
            }
            return written;
        }

    private:
        Port &_port;
        Clock &_clock;
    };

    template <typename Handler>
    void serviceStream(size_t stream, Handler &handler)
    {
        Stream_ &source = _streams[stream];
        NivaloCliFrame &frame = _frames[stream];
        // A partial frame past its deadline is wiped, also on a paused stream.
        frame.expire(_clock.nowMs(), source.buffer);
        if (paused(stream)) return;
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
                // A held provision stops its stream here; the rest waits in the port.
                if (paused(stream)) return;
            }
            else if (result == NIVALO_CLI_FRAME_DROPPED)
                frame.reset(source.buffer);
        }
    }

    template <typename Handler>
    void dispatch(size_t stream, char *line, size_t length, Handler &handler)
    {
        DynamicJsonDocument request(RequestDocumentBytes);
        if (deserializeJson(request, line, length) != DeserializationError::Ok || !request.is<JsonObject>()) return;
        JsonObject root = request.as<JsonObject>();
        const char *schema = root["schema"].as<const char *>();
        const char *requestId = root["requestId"].as<const char *>();
        if (schema == NULL || requestId == NULL ||
            !NivaloCliProvisioningPolicy::isRequestId(requestId, strlen(requestId)))
            return;
        switch (nivaloCliRequestKind(schema))
        {
        case NIVALO_CLI_REQUEST_READ:
            handler.cliRead(stream, nivaloCliReplySchema(schema), requestId, root);
            break;
        case NIVALO_CLI_REQUEST_MUTATION:
            if (busy())
                (void)replyHead(stream, nivaloCliReplySchema(schema), requestId, false);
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
    bool _paused = false;
    bool _closed = false;
    size_t _holder = 0U;
    int _heldKind = 0;
    // 32 hex digits (isRequestId()) and a NUL.
    char _heldRequestId[33] = {0};
};

#endif
