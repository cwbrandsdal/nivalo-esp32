// CLI replies (NivaloCliReply) on a port that may take less than it is given: the deadline holds
// whatever each write accepts, and a reply cut short never has anything appended to its line: the
// next reply (or console line) on that port starts with a line end, so the host's line reader sees
// the next frame whole.

#include "NivaloCliReply.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

struct Clock
{
    uint32_t ms = 0U;
    uint32_t now() const { return ms; }
    void wait() { ms += 1U; }
};

// Takes at most perWrite bytes per call and costs costMs per call.
struct Port
{
    Clock &clock;
    size_t perWrite;
    uint32_t costMs;
    std::string wire;
    int writes = 0;

    Port(Clock &source, size_t bytes, uint32_t cost) : clock(source), perWrite(bytes), costMs(cost) {}
    size_t write(const uint8_t *data, size_t length)
    {
        writes++;
        clock.ms += costMs;
        const size_t taken = length < perWrite ? length : perWrite;
        wire.append(reinterpret_cast<const char *>(data), taken);
        return taken;
    }
};

// frame[0] spare, then the JSON and '\n', as NivaloProvisioning::writeCliFrame() builds it.
size_t frame(char *buffer, const char *json)
{
    const size_t length = strlen(json);
    memcpy(buffer + 1, json, length);
    buffer[length + 1U] = '\n';
    return length + 2U;
}

const char First[] = "{\"schema\":\"nivalo.cli.claim.v1\",\"requestId\":\"0123456789abcdef0123456789abcdef\",\"ok\":true}";
const char Second[] = "{\"schema\":\"nivalo.cli.identify.v1\",\"requestId\":\"fedcba9876543210fedcba9876543210\",\"ok\":true}";
} // namespace

int main()
{
    NivaloOpenLine openLine;
    const int portIdentity = 1;
    const int otherIdentity = 2;
    char buffer[256];

    {
        // A port that takes everything: the reply, nothing before it, nothing owed.
        Clock clock;
        Port port(clock, 1024U, 0U);
        require(NivaloCliReply::write(port, &portIdentity, openLine, false, buffer, frame(buffer, First), clock, 100U) &&
                    port.wire == std::string(First) + "\n" && !openLine.open(&portIdentity),
                "whole reply not written as one line");
    }
    {
        // A console line was cut on this port: the reply starts with the line end.
        Clock clock;
        Port port(clock, 1024U, 0U);
        require(NivaloCliReply::write(port, &portIdentity, openLine, true, buffer, frame(buffer, First), clock, 100U) &&
                    port.wire == std::string("\n") + First + "\n",
                "reply after a cut console line does not start on a line of its own");
    }
    {
        // A slow writer that always takes something: the deadline holds on every partial write,
        // then the line is owed, and the next reply on this port starts with it.
        Clock clock;
        Port slow(clock, 8U, 12U);
        require(!NivaloCliReply::write(slow, &portIdentity, openLine, false, buffer, frame(buffer, First), clock, 100U),
                "a reply that could not finish reported success");
        require(clock.ms < 100U + 12U, "the deadline was overrun by a slow writer");
        require(slow.wire.size() < sizeof(First) && openLine.open(&portIdentity) && !openLine.open(&otherIdentity),
                "a cut reply did not leave its line open on its own port");

        Port fast(clock, 1024U, 0U);
        require(NivaloCliReply::write(fast, &portIdentity, openLine, false, buffer, frame(buffer, Second), clock, 100U),
                "the next reply failed");
        const std::string wire = slow.wire + fast.wire;
        const size_t lineEnd = wire.find('\n');
        require(lineEnd == slow.wire.size() && wire.substr(lineEnd + 1U) == std::string(Second) + "\n" &&
                    !openLine.open(&portIdentity),
                "the next reply joined the unfinished one");
    }
    {
        // A port that takes nothing: bounded, and the owed line end stays owed, also when the
        // reply was itself to start with one.
        Clock clock;
        Port stalled(clock, 0U, 0U);
        require(!NivaloCliReply::write(stalled, &portIdentity, openLine, true, buffer, frame(buffer, First), clock, 100U) &&
                    clock.ms >= 100U && clock.ms < 102U && stalled.wire.empty() && openLine.open(&portIdentity),
                "a stalled port was waited on without bound, or the line end was dropped");
        // Another port's reply is not touched by it.
        Port other(clock, 1024U, 0U);
        require(NivaloCliReply::write(other, &otherIdentity, openLine, false, buffer, frame(buffer, Second), clock, 100U) &&
                    other.wire == std::string(Second) + "\n" && openLine.open(&portIdentity),
                "a line owed on one port changed another");
        // The console takes the owed line end once.
        require(openLine.take(&portIdentity) && !openLine.take(&portIdentity), "the owed line end was not taken once");
    }
    std::cout << "CLI replies: ok\n";
    return 0;
}
