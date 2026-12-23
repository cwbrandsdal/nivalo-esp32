// Arduino's Stream, the part the SDK and common sketches use (Arduino-ESP32 4.0.0's), for the virtual board.
#ifndef Stream_h
#define Stream_h

#include <inttypes.h>

#include "Print.h"

class Stream : public Print
{
protected:
    unsigned long _timeout;
    unsigned long _startMillis;
    int timedRead();
    int timedPeek();
    int peekNextDigit();

public:
    virtual int available() = 0;
    virtual int read() = 0;
    virtual int peek() = 0;

    Stream() : _timeout(1000), _startMillis(0) {}
    virtual ~Stream() {}

    void setTimeout(unsigned long timeout) { _timeout = timeout; }
    unsigned long getTimeout(void) { return _timeout; }

    bool find(const char *target);
    bool find(uint8_t *target) { return find((char *)target); }
    bool find(const char *target, size_t length);
    bool find(char target);
    bool findUntil(const char *target, const char *terminator);
    bool findUntil(const char *target, size_t targetLen, const char *terminate, size_t termLen);

    long parseInt();
    float parseFloat();

    virtual size_t readBytes(char *buffer, size_t length);
    virtual size_t readBytes(uint8_t *buffer, size_t length) { return readBytes((char *)buffer, length); }
    size_t readBytesUntil(char terminator, char *buffer, size_t length);
    size_t readBytesUntil(char terminator, uint8_t *buffer, size_t length)
    {
        return readBytesUntil(terminator, (char *)buffer, length);
    }

    virtual String readString();
    String readStringUntil(char terminator);
};

#endif
