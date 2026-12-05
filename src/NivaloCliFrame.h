#ifndef NIVALO_CLI_FRAME_H
#define NIVALO_CLI_FRAME_H

#include <stddef.h>
#include <stdint.h>

enum NivaloCliFrameResult
{
    NIVALO_CLI_FRAME_NONE,
    NIVALO_CLI_FRAME_READY,
    NIVALO_CLI_FRAME_DROPPED,
    // The first byte past the maximum length (once per frame): the buffer holds the frame's first
    // maximumLength bytes, and the rest of it is discarded up to its line end or its deadline.
    NIVALO_CLI_FRAME_OVERFLOWED
};

class NivaloCliFrame
{
public:
    NivaloCliFrame(size_t maximumLength, uint32_t timeoutMs);
    NivaloCliFrameResult push(char character, uint32_t now, char *buffer);
    NivaloCliFrameResult expire(uint32_t now, char *buffer);
    void reset(char *buffer);
    // The rest of this frame is discarded up to its line end (DROPPED) or its deadline; what the
    // buffer holds of it is wiped now.
    void discard(char *buffer);
    size_t length() const { return _length; }
    bool discarding() const { return _discarding; }

private:
    size_t _maximumLength;
    uint32_t _timeoutMs;
    size_t _length = 0U;
    uint32_t _startedAt = 0U;
    bool _active = false;
    bool _discarding = false;
    bool _sawCarriageReturn = false;
};

#endif
