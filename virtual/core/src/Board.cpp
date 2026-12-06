// The virtual board itself (NivaloVirtualBoard.h): its clock, its pin table, the board channel that carries
// serial output, pin states and restarts out of the sandbox, restarts, and the service task's idle wait.
#include <NivaloVirtualBoard.h>

#include <Arduino.h>
#include <pins_arduino.h>
#include <soc/soc_caps.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace
{
// Every pin the chip has, and the kits' RGB LED (LED_BUILTIN is SOC_GPIO_PIN_COUNT + its pin on the S2, S3
// and C3 presets' variants).
const int PinCount = SOC_GPIO_PIN_COUNT + 64;
// Serial waiting for the reader at most; beyond it serial is dropped (and counted), pins never are.
const size_t SerialQueueBytes = 64U * 1024U;
// Serial a program writes in all, then one marker and nothing more.
const uint64_t SerialLimitBytes = 8ULL * 1024ULL * 1024ULL;
// Pin records at most every 20 ms (50 a second), the latest value per pin winning.
const auto PinInterval = std::chrono::milliseconds(20);
const size_t RecordPayloadMax = 1024U;

const std::chrono::steady_clock::time_point &startTime()
{
    static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    return start;
}

struct Pin
{
    NivaloVirtualPinMode mode = NIVALO_VIRTUAL_PIN_UNSET;
    uint16_t value = 0U;
    uint8_t pwmBits = 0U;
    bool dirty = false;
};

class BoardChannel
{
public:
    BoardChannel()
    {
        const char *path = getenv("NIVALO_VIRTUAL_BOARD_SOCKET");
        if (path != NULL && path[0] != '\0')
        {
            _path = path;
            _socketMode = true;
            std::thread([this]() { writerLoop(); }).detach();
        }
    }

    void serial(const uint8_t *data, size_t length)
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (_serialTotal >= SerialLimitBytes) return;
        if (_serialTotal + length > SerialLimitBytes)
        {
            length = (size_t)(SerialLimitBytes - _serialTotal);
            _serialCut = true;
        }
        _serialTotal += length;
        if (!_socketMode)
        {
            (void)fwrite(data, 1, length, stdout);
            (void)fflush(stdout);
            if (_serialCut) fputs("\n[serial] output limit reached (8 MiB); the rest isn't shown\n", stdout);
            return;
        }
        const size_t room = _serial.size() < SerialQueueBytes ? SerialQueueBytes - _serial.size() : 0U;
        const size_t taken = length < room ? length : room;
        _serial.append(reinterpret_cast<const char *>(data), taken);
        if (taken < length)
        {
            _dropped += (uint32_t)(length - taken);
            _snapshotNeeded = true;
        }
        _changed.notify_one();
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
        _changed.notify_one();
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
            _changed.notify_one();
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
        out.push_back((char)(state.value & 0xffU));
        out.push_back((char)(state.value >> 8));
        out.push_back((char)state.pwmBits);
    }

    bool connectSocket()
    {
        const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        sockaddr_un address = {};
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

    // The one thread that writes to the socket; the sketch only queues, so it never waits for the reader.
    void writerLoop()
    {
        auto lastPins = std::chrono::steady_clock::now() - PinInterval;
        for (;;)
        {
            if (_fd < 0)
            {
                if (!connectSocket())
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    continue;
                }
                std::lock_guard<std::mutex> guard(_lock);
                _snapshotNeeded = true;
            }
            std::string batch;
            bool restartIncluded = false;
            {
                std::unique_lock<std::mutex> lock(_lock);
                _changed.wait_for(lock, PinInterval, [this]() {
                    return !_serial.empty() || _snapshotNeeded || _restartReason != NULL || anyDirty();
                });
                const auto now = std::chrono::steady_clock::now();
                const bool pinsDue = now - lastPins >= PinInterval;
                if (_snapshotNeeded && pinsDue)
                {
                    std::string snapshot;
                    uint8_t count = 0;
                    for (int i = 0; i < PinCount && count < 48U; ++i)
                    {
                        if (_pins[i].mode == NIVALO_VIRTUAL_PIN_UNSET) continue;
                        appendPin(snapshot, i, _pins[i]);
                        _pins[i].dirty = false;
                        ++count;
                    }
                    snapshot.insert(snapshot.begin(), (char)count);
                    appendRecord(batch, 'N', snapshot.data(), snapshot.size());
                    _snapshotNeeded = false;
                    lastPins = now;
                }
                else if (pinsDue && anyDirty())
                {
                    for (int i = 0; i < PinCount; ++i)
                    {
                        if (!_pins[i].dirty) continue;
                        std::string record;
                        appendPin(record, i, _pins[i]);
                        appendRecord(batch, 'P', record.data(), record.size());
                        _pins[i].dirty = false;
                    }
                    lastPins = now;
                }
                while (!_serial.empty() && batch.size() < 16U * 1024U)
                {
                    const size_t take = _serial.size() < RecordPayloadMax ? _serial.size() : RecordPayloadMax;
                    appendRecord(batch, 'S', _serial.data(), take);
                    _serial.erase(0, take);
                }
                if (_serialCut && _serial.empty() && !_cutReported)
                {
                    static const char Notice[] = "\r\n[serial output limit reached (8 MiB); the rest isn't shown]\r\n";
                    appendRecord(batch, 'S', Notice, sizeof(Notice) - 1U);
                    _cutReported = true;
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
            }
            if (batch.empty()) continue;
            if (!sendAll(batch))
            {
                close(_fd);
                _fd = -1;
                std::lock_guard<std::mutex> guard(_lock);
                _snapshotNeeded = true;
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
    std::condition_variable _changed;
    std::string _path;
    bool _socketMode = false;
    int _fd = -1;
    Pin _pins[PinCount];
    std::string _serial;
    uint64_t _serialTotal = 0U;
    bool _serialCut = false;
    bool _cutReported = false;
    uint32_t _dropped = 0U;
    bool _snapshotNeeded = false;
    const char *_restartReason = NULL;
    bool _restartSent = false;
};

BoardChannel &channel()
{
    static BoardChannel *board = new BoardChannel();
    return *board;
}

bool validPin(int pin) { return pin >= 0 && pin < PinCount; }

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

void nivaloVirtualPinMode(int pin, NivaloVirtualPinMode mode)
{
    if (!validPin(pin)) return;
    Pin state = channel().read(pin);
    state.mode = mode;
    state.pwmBits = 0U;
    if (mode == NIVALO_VIRTUAL_PIN_INPUT_PULLUP) state.value = 1U;
    else if (mode == NIVALO_VIRTUAL_PIN_INPUT || mode == NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN) state.value = 0U;
    channel().pin(pin, state);
}

void nivaloVirtualPinWrite(int pin, uint16_t value, uint8_t pwmBits)
{
    if (!validPin(pin)) return;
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
    if (!validPin(pin)) return 0;
    const Pin state = channel().read(pin);
    if (state.mode == NIVALO_VIRTUAL_PIN_PWM) return state.value != 0U ? 1 : 0;
    return state.value != 0U ? 1 : 0;
}

uint16_t nivaloVirtualAnalogMillivolts(int pin)
{
    // A fixed, documented mid-scale reading until the editor can set one (README, "Virtual board").
    return validPin(pin) ? 1650U : 0U;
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
    if (wakePipe[0] >= 0) fds[count++] = {wakePipe[0], POLLIN, 0};
    const int broker = nivaloVirtualBrokerSocket.load(std::memory_order_acquire);
    if (broker >= 0) fds[count++] = {broker, POLLIN, 0};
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
