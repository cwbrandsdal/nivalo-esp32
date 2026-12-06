// The virtual board itself (NivaloVirtualBoard.h): its clock, its pin table, the board channel that carries
// serial output, pin states and restarts out of the sandbox, restarts, and the service task's idle wait.
#include <NivaloVirtualBoard.h>

#include <Arduino.h>
#include <driver/gpio.h>
#include <pins_arduino.h>
#include <soc/soc_caps.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

namespace
{
// The pin table's index space: the chip's GPIOs, and the kits' RGB LED, which the S2, S3 and C3 variants
// number SOC_GPIO_PIN_COUNT + its GPIO. Only pins that exist (nivaloVirtualPinExists) are ever set.
const int PinCount = SOC_GPIO_PIN_COUNT + 64;
// Serial waiting for the reader at most; beyond it serial is dropped (and counted), pins never are.
const size_t SerialQueueBytes = 64U * 1024U;
// Serial a run writes in all, across restarts; then one marker and nothing more.
const uint64_t SerialLimitBytes = 8ULL * 1024ULL * 1024ULL;
// Pin records at most every 20 ms (50 a second), the latest value per pin winning.
const auto PinInterval = std::chrono::milliseconds(20);
const size_t RecordPayloadMax = 1024U;
const size_t SnapshotPinsMax = 48U;
const char SerialLimitNotice[] = "\r\n[serial output limit reached (8 MiB); the rest isn't shown]\r\n";

const std::chrono::steady_clock::time_point &startTime()
{
    static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    return start;
}

// The run's serial budget, shared with every other start of the program through nivalo-virtual-init's memory
// (NIVALO_VIRTUAL_RUN_FD); a program started without init counts on its own.
struct RunBudget
{
    std::atomic<uint64_t> serialBytes;
    std::atomic<uint32_t> serialCut;
};
static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2, "the run budget is shared between processes");

RunBudget &runBudget()
{
    static RunBudget *budget = []() -> RunBudget * {
        const char *descriptor = getenv("NIVALO_VIRTUAL_RUN_FD");
        if (descriptor != NULL && descriptor[0] != '\0')
        {
            void *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(descriptor), 0);
            if (shared != MAP_FAILED) return static_cast<RunBudget *>(shared);
        }
        return new RunBudget();
    }();
    return *budget;
}

struct Pin
{
    Pin() : mode(NIVALO_VIRTUAL_PIN_UNSET), value(0U), pwmBits(0U), dirty(false) {}

    NivaloVirtualPinMode mode;
    uint32_t value;
    uint8_t pwmBits;
    bool dirty;
};

class BoardChannel
{
public:
    BoardChannel()
        : _socketMode(false), _fd(-1), _dropped(0U), _snapshotNeeded(false), _noticePending(false),
          _restartReason(NULL), _restartSent(false), _writerIdle(false)
    {
        _wake[0] = _wake[1] = -1;
        // A crash's restart, which only the next start can report (nivalo-virtual-init passes it on).
        const char *cause = getenv("NIVALO_VIRTUAL_RESTART_CAUSE");
        if (cause != NULL && cause[0] != '\0') _startCause.assign(cause, strnlen(cause, 128U));
        const char *path = getenv("NIVALO_VIRTUAL_BOARD_SOCKET");
        if (path != NULL && path[0] != '\0' && pipe2(_wake, O_NONBLOCK | O_CLOEXEC) == 0)
        {
            _path = path;
            _socketMode = true;
            if (!_startCause.empty()) _restartReason = _startCause.c_str();
            std::thread([this]() { writerLoop(); }).detach();
        }
        else if (!_startCause.empty())
        {
            fprintf(stderr, "[restart] %s\n", _startCause.c_str());
        }
    }

    void serial(const uint8_t *data, size_t length)
    {
        RunBudget &budget = runBudget();
        const uint64_t before = budget.serialBytes.fetch_add(length);
        const size_t allowed =
            before >= SerialLimitBytes ? 0U : (size_t)std::min<uint64_t>(length, SerialLimitBytes - before);
        // The first output the limit holds back, in this start or any other, gets the run's one marker.
        const bool notice = allowed < length && budget.serialCut.exchange(1U) == 0U;
        std::lock_guard<std::mutex> guard(_lock);
        if (!_socketMode)
        {
            if (allowed > 0U) (void)fwrite(data, 1, allowed, stdout);
            if (notice) fputs(SerialLimitNotice, stdout);
            (void)fflush(stdout);
            return;
        }
        const size_t room = _serial.size() < SerialQueueBytes ? SerialQueueBytes - _serial.size() : 0U;
        const size_t taken = allowed < room ? allowed : room;
        _serial.append(reinterpret_cast<const char *>(data), taken);
        if (taken < allowed)
        {
            _dropped += (uint32_t)(allowed - taken);
            _snapshotNeeded = true;
        }
        if (notice) _noticePending = true;
        wakeWriter();
    }

    void pin(int number, const Pin &state)
    {
        std::lock_guard<std::mutex> guard(_lock);
        _pins[number] = state;
        _pins[number].dirty = true;
        if (!_socketMode)
        {
            fprintf(stderr, "[pin] GPIO%d %s %u\n", number, modeName(state.mode), (unsigned)state.value);
            return;
        }
        wakeWriter();
    }

    Pin read(int number)
    {
        std::lock_guard<std::mutex> guard(_lock);
        return _pins[number];
    }

    void restart(const char *reason)
    {
        if (!_socketMode)
        {
            fprintf(stderr, "[restart] %s\n", reason);
            (void)fflush(stdout);
            return;
        }
        {
            std::lock_guard<std::mutex> guard(_lock);
            _restartReason = reason;
            _restartSent = false;
            wakeWriter();
        }
        // A moment for the reader to take what is pending, the reason last.
        for (int waited = 0; waited < 300; waited += 10)
        {
            {
                std::lock_guard<std::mutex> guard(_lock);
                if (_restartSent) return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

private:
    static const char *modeName(NivaloVirtualPinMode mode)
    {
        switch (mode)
        {
        case NIVALO_VIRTUAL_PIN_INPUT: return "INPUT";
        case NIVALO_VIRTUAL_PIN_INPUT_PULLUP: return "INPUT_PULLUP";
        case NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN: return "INPUT_PULLDOWN";
        case NIVALO_VIRTUAL_PIN_OUTPUT: return "OUTPUT";
        case NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN: return "OUTPUT_OPEN_DRAIN";
        case NIVALO_VIRTUAL_PIN_PWM: return "PWM";
        case NIVALO_VIRTUAL_PIN_ANALOG: return "ANALOG";
        case NIVALO_VIRTUAL_PIN_UNSET: break;
        }
        return "UNSET";
    }

    static void appendRecord(std::string &out, char kind, const void *payload, size_t length)
    {
        out.push_back(kind);
        out.push_back((char)(length & 0xffU));
        out.push_back((char)((length >> 8) & 0xffU));
        out.append(static_cast<const char *>(payload), length);
    }

    static void appendPin(std::string &out, int number, const Pin &state)
    {
        out.push_back((char)number);
        out.push_back((char)state.mode);
        for (int shift = 0; shift < 32; shift += 8) out.push_back((char)((state.value >> shift) & 0xffU));
        out.push_back((char)state.pwmBits);
    }

    // Called with _lock held: wakes the writer if it is waiting, with one byte per wait at most.
    void wakeWriter()
    {
        if (!_writerIdle) return;
        _writerIdle = false;
        const char byte = 1;
        (void)!::write(_wake[1], &byte, 1);
    }

    bool connectSocket()
    {
        const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        sockaddr_un address;
        memset(&address, 0, sizeof(address));
        address.sun_family = AF_UNIX;
        if (_path.size() >= sizeof(address.sun_path))
        {
            close(fd);
            return false;
        }
        memcpy(address.sun_path, _path.c_str(), _path.size() + 1U);
        if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0)
        {
            close(fd);
            return false;
        }
        _fd = fd;
        return true;
    }

    void disconnect()
    {
        close(_fd);
        _fd = -1;
        std::lock_guard<std::mutex> guard(_lock);
        _snapshotNeeded = true;
    }

    bool sendAll(const std::string &data)
    {
        size_t sent = 0;
        while (sent < data.size())
        {
            const ssize_t n = send(_fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            sent += (size_t)n;
        }
        return true;
    }

    // Waits for new work (the wake pipe), for timeoutMs (-1: no limit), or for the reader to go away.
    void waitForWork(int timeoutMs)
    {
        pollfd fds[2];
        nfds_t count = 0;
        fds[count].fd = _wake[0];
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        ++count;
        if (_fd >= 0)
        {
            fds[count].fd = _fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            ++count;
        }
        (void)poll(fds, count, timeoutMs);
        char drain[64];
        while (::read(_wake[0], drain, sizeof(drain)) > 0)
        {
        }
        {
            std::lock_guard<std::mutex> guard(_lock);
            _writerIdle = false;
        }
        if (count < 2U || fds[1].revents == 0) return;
        if ((fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)
        {
            disconnect();
            return;
        }
        // The reader sends nothing the board uses yet; what it sends is read and discarded, and the end of its
        // stream is a disconnect.
        char discard[256];
        const ssize_t n = recv(_fd, discard, sizeof(discard), MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) disconnect();
    }

    // The one thread that writes to the socket; the sketch only queues, so it never waits for the reader.
    void writerLoop()
    {
        std::chrono::steady_clock::time_point lastPins = std::chrono::steady_clock::now() - PinInterval;
        for (;;)
        {
            if (_fd < 0)
            {
                if (!connectSocket())
                {
                    {
                        std::lock_guard<std::mutex> guard(_lock);
                        _writerIdle = true;
                    }
                    waitForWork(200);
                    continue;
                }
                std::lock_guard<std::mutex> guard(_lock);
                _snapshotNeeded = true;
            }
            std::string batch;
            bool restartIncluded = false;
            int waitMs = -1;
            {
                std::lock_guard<std::mutex> guard(_lock);
                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
                const bool pinsDue = now - lastPins >= PinInterval;
                const bool pinsPending = _snapshotNeeded || anyDirty();
                if (pinsPending && pinsDue)
                {
                    if (_snapshotNeeded)
                    {
                        std::string snapshot;
                        uint8_t count = 0;
                        for (int i = 0; i < PinCount && count < SnapshotPinsMax; ++i)
                        {
                            if (_pins[i].mode == NIVALO_VIRTUAL_PIN_UNSET) continue;
                            appendPin(snapshot, i, _pins[i]);
                            _pins[i].dirty = false;
                            ++count;
                        }
                        snapshot.insert(snapshot.begin(), (char)count);
                        appendRecord(batch, 'N', snapshot.data(), snapshot.size());
                        _snapshotNeeded = false;
                    }
                    else
                    {
                        for (int i = 0; i < PinCount; ++i)
                        {
                            if (!_pins[i].dirty) continue;
                            std::string record;
                            appendPin(record, i, _pins[i]);
                            appendRecord(batch, 'P', record.data(), record.size());
                            _pins[i].dirty = false;
                        }
                    }
                    lastPins = now;
                }
                else if (pinsPending)
                {
                    // The next pin slot: sleep until then unless other work arrives first.
                    const auto left =
                        std::chrono::duration_cast<std::chrono::milliseconds>(lastPins + PinInterval - now).count();
                    waitMs = left < 1 ? 1 : (int)left;
                }
                while (!_serial.empty() && batch.size() < 16U * 1024U)
                {
                    const size_t take = _serial.size() < RecordPayloadMax ? _serial.size() : RecordPayloadMax;
                    appendRecord(batch, 'S', _serial.data(), take);
                    _serial.erase(0, take);
                }
                if (_noticePending && _serial.empty())
                {
                    appendRecord(batch, 'S', SerialLimitNotice, sizeof(SerialLimitNotice) - 1U);
                    _noticePending = false;
                }
                if (_dropped != 0U)
                {
                    const uint32_t dropped = _dropped;
                    const uint8_t bytes[4] = {(uint8_t)dropped, (uint8_t)(dropped >> 8), (uint8_t)(dropped >> 16),
                                              (uint8_t)(dropped >> 24)};
                    appendRecord(batch, 'D', bytes, sizeof(bytes));
                    _dropped = 0U;
                }
                if (_restartReason != NULL && _serial.empty())
                {
                    const size_t length = strnlen(_restartReason, 256U);
                    appendRecord(batch, 'R', _restartReason, length);
                    _restartReason = NULL;
                    restartIncluded = true;
                }
                if (batch.empty()) _writerIdle = true;
            }
            if (batch.empty())
            {
                waitForWork(waitMs);
                continue;
            }
            if (!sendAll(batch))
            {
                disconnect();
                continue;
            }
            if (restartIncluded)
            {
                std::lock_guard<std::mutex> guard(_lock);
                _restartSent = true;
            }
        }
    }

    bool anyDirty() const
    {
        for (int i = 0; i < PinCount; ++i)
        {
            if (_pins[i].dirty) return true;
        }
        return false;
    }

    std::mutex _lock;
    std::string _path;
    bool _socketMode;
    int _fd;
    int _wake[2];
    Pin _pins[PinCount];
    std::string _serial;
    uint32_t _dropped;
    bool _snapshotNeeded;
    bool _noticePending;
    std::string _startCause;
    const char *_restartReason;
    bool _restartSent;
    bool _writerIdle;
};

BoardChannel &channel()
{
    static BoardChannel *board = new BoardChannel();
    return *board;
}

// Pins the chip refused, each reported once (a sketch writing in a loop would otherwise flood its serial).
std::mutex refusedLock;
bool refusedReported[PinCount] = {false};

// The service task's wake-ups: a pipe it polls together with the broker connection.
int wakePipe[2] = {-1, -1};
std::once_flag wakeOnce;
void makeWakePipe()
{
    if (pipe2(wakePipe, O_NONBLOCK | O_CLOEXEC) != 0)
    {
        wakePipe[0] = -1;
        wakePipe[1] = -1;
    }
}
} // namespace

// The broker connection's socket, or -1 (WiFiClientSecure sets it): its data wakes the service, and so do
// bytes it has already read but the service hasn't taken.
std::atomic<int> nivaloVirtualBrokerSocket{-1};
extern std::atomic<bool> nivaloVirtualBrokerBuffered;

uint64_t nivaloVirtualMicros()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                           startTime())
        .count();
}

void nivaloVirtualSerialWrite(const uint8_t *data, size_t length)
{
    if (data != NULL && length > 0U) channel().serial(data, length);
}

bool nivaloVirtualPinExists(int pin)
{
    if (pin >= 0 && pin < SOC_GPIO_PIN_COUNT) return GPIO_IS_VALID_GPIO(pin);
#if defined(RGB_BUILTIN)
    return pin == RGB_BUILTIN;
#else
    return false;
#endif
}

bool nivaloVirtualPinCanOutput(int pin)
{
    if (pin >= 0 && pin < SOC_GPIO_PIN_COUNT) return GPIO_IS_VALID_OUTPUT_GPIO(pin);
    return nivaloVirtualPinExists(pin);
}

void nivaloVirtualPinRefused(int pin, const char *call, const char *why)
{
    {
        std::lock_guard<std::mutex> guard(refusedLock);
        const int slot = pin >= 0 && pin < PinCount ? pin : PinCount - 1;
        if (refusedReported[slot]) return;
        refusedReported[slot] = true;
    }
    char line[160];
    const int length = snprintf(line, sizeof(line), "[virtual board] %s(%d): %s; ignored\r\n", call, pin, why);
    if (length > 0) nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
}

void nivaloVirtualPinMode(int pin, NivaloVirtualPinMode mode)
{
    if (!nivaloVirtualPinExists(pin)) return;
    Pin state = channel().read(pin);
    state.mode = mode;
    state.pwmBits = 0U;
    if (mode == NIVALO_VIRTUAL_PIN_INPUT_PULLUP) state.value = 1U;
    else if (mode == NIVALO_VIRTUAL_PIN_INPUT || mode == NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN) state.value = 0U;
    channel().pin(pin, state);
}

void nivaloVirtualPinWrite(int pin, uint32_t value, uint8_t pwmBits)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    Pin state = channel().read(pin);
    if (pwmBits > 0U)
    {
        state.mode = NIVALO_VIRTUAL_PIN_PWM;
    }
    else if (state.mode == NIVALO_VIRTUAL_PIN_UNSET || state.mode == NIVALO_VIRTUAL_PIN_PWM)
    {
        // As on the board: a write to a pin that wasn't set up drives it anyway once it is an output.
        state.mode = NIVALO_VIRTUAL_PIN_OUTPUT;
    }
    if (state.value == value && state.pwmBits == pwmBits && state.mode != NIVALO_VIRTUAL_PIN_UNSET &&
        !(state.mode == NIVALO_VIRTUAL_PIN_INPUT || state.mode == NIVALO_VIRTUAL_PIN_INPUT_PULLUP ||
          state.mode == NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN))
    {
        return;
    }
    state.value = value;
    state.pwmBits = pwmBits;
    channel().pin(pin, state);
}

int nivaloVirtualPinRead(int pin)
{
    if (!nivaloVirtualPinExists(pin)) return 0;
    const Pin state = channel().read(pin);
    return state.value != 0U ? 1 : 0;
}

uint16_t nivaloVirtualAnalogMillivolts(int pin)
{
    // A fixed, documented mid-scale reading until the editor can set one (README, "Virtual board").
    return nivaloVirtualPinExists(pin) ? 1650U : 0U;
}

[[noreturn]] void nivaloVirtualExit(int code, const char *reason)
{
    channel().restart(reason != NULL ? reason : "restart");
    (void)fflush(stdout);
    (void)fflush(stderr);
    _exit(code);
}

[[noreturn]] void nivaloVirtualRestart(const char *reason) { nivaloVirtualExit(NIVALO_VIRTUAL_EXIT_RESTART, reason); }

bool nivaloVirtualFirstStart()
{
    const char *value = getenv("NIVALO_VIRTUAL_FIRST_START");
    // A program started by hand (no init) is on its first start.
    return value == NULL || strcmp(value, "0") != 0;
}

void nivaloVirtualBoardStart()
{
    // The channel opens at start-up, so a crash's restart is reported even by a sketch that stays silent.
    (void)channel();
}

void nivaloServiceWake()
{
    std::call_once(wakeOnce, makeWakePipe);
    if (wakePipe[1] >= 0)
    {
        const char byte = 1;
        (void)!write(wakePipe[1], &byte, 1);
    }
}

void nivaloServiceIdle(uint32_t maxMs)
{
    std::call_once(wakeOnce, makeWakePipe);
    if (nivaloVirtualBrokerBuffered.load(std::memory_order_acquire)) return;
    pollfd fds[2];
    nfds_t count = 0;
    if (wakePipe[0] >= 0)
    {
        fds[count].fd = wakePipe[0];
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        ++count;
    }
    const int broker = nivaloVirtualBrokerSocket.load(std::memory_order_acquire);
    if (broker >= 0)
    {
        fds[count].fd = broker;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        ++count;
    }
    if (count == 0U)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(maxMs));
        return;
    }
    (void)poll(fds, count, (int)maxMs);
    if (wakePipe[0] >= 0)
    {
        char drain[64];
        while (read(wakePipe[0], drain, sizeof(drain)) > 0)
        {
        }
    }
}
