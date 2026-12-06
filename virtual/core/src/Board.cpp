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
// The pin table: the chip's GPIOs. Only pins that exist (nivaloVirtualPinExists) are ever set.
const int PinCount = SOC_GPIO_PIN_COUNT;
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
// (NIVALO_VIRTUAL_RUN_FD); a program started without init counts on its own. The notice is pending, for the run,
// from the first output the limit holds back until a reader has taken it, whichever start that is.
struct RunBudget
{
    std::atomic<uint64_t> serialBytes;
    std::atomic<uint32_t> serialCut;
    std::atomic<uint32_t> noticeDelivered;
};
static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2, "the run budget is shared between processes");

// False when init passed a budget that couldn't be mapped: the channel says so once.
bool runBudgetShared = true;

RunBudget &runBudget()
{
    static RunBudget *budget = []() -> RunBudget * {
        const char *descriptor = getenv("NIVALO_VIRTUAL_RUN_FD");
        if (descriptor != NULL && descriptor[0] != '\0')
        {
            void *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(descriptor), 0);
            if (shared != MAP_FAILED) return static_cast<RunBudget *>(shared);
            runBudgetShared = false;
        }
        return new RunBudget();
    }();
    return *budget;
}

// A pin: its mode, the level it shows (driven, pulled or sampled), and the output latch a digital write sets.
// As on the board, the latch drives the pin only while it is an output; it is applied when the pin becomes one.
struct Pin
{
    Pin() : mode(NIVALO_VIRTUAL_PIN_UNSET), value(0U), latch(0U), pwmBits(0U), dirty(false) {}

    NivaloVirtualPinMode mode;
    uint32_t value;
    uint32_t latch;
    uint8_t pwmBits;
    bool dirty;
};

class BoardChannel
{
public:
    BoardChannel()
        : _socketMode(false), _fd(-1), _dropped(0U), _snapshotNeeded(false), _restartReason(NULL), _restartSent(false),
          _writerIdle(false), _pinSlotScheduled(false)
    {
        _wake[0] = _wake[1] = -1;
        const char *path = getenv("NIVALO_VIRTUAL_BOARD_SOCKET");
        if (path != NULL && path[0] != '\0' && pipe2(_wake, O_NONBLOCK | O_CLOEXEC) == 0)
        {
            _path = path;
            _socketMode = true;
            std::thread([this]() { writerLoop(); }).detach();
        }
    }

    void serial(const uint8_t *data, size_t length)
    {
        RunBudget &budget = runBudget();
        const uint64_t before = budget.serialBytes.fetch_add(length);
        const size_t allowed =
            before >= SerialLimitBytes ? 0U : (size_t)std::min<uint64_t>(length, SerialLimitBytes - before);
        // The first output the limit holds back, in this start or any other, makes the run's one notice pending.
        if (allowed < length) budget.serialCut.store(1U);
        std::lock_guard<std::mutex> guard(_lock);
        if (!_socketMode)
        {
            if (allowed > 0U) (void)fwrite(data, 1, allowed, stdout);
            if (allowed < length && budget.noticeDelivered.exchange(1U) == 0U) fputs(SerialLimitNotice, stdout);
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
        wakeWriter();
    }

    // Stores a pin's state; shown is false for a change nobody can see (an output latch while the pin isn't an
    // output), which updates the table without a record.
    void pin(int number, const Pin &state, bool shown)
    {
        std::lock_guard<std::mutex> guard(_lock);
        const bool wasDirty = _pins[number].dirty;
        _pins[number] = state;
        _pins[number].dirty = wasDirty || shown;
        if (!shown) return;
        if (!_socketMode)
        {
            fprintf(stderr, "[pin] GPIO%d %s %u\n", number, modeName(state.mode), (unsigned)state.value);
            return;
        }
        // A pin slot already scheduled sends this change too; the writer sleeps until then.
        if (!_pinSlotScheduled) wakeWriter();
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
            _pinSlotScheduled = false;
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
            bool noticeIncluded = false;
            int waitMs = -1;
            RunBudget &budget = runBudget();
            {
                std::lock_guard<std::mutex> guard(_lock);
                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
                const bool pinsDue = now - lastPins >= PinInterval;
                const size_t dirty = dirtyCount();
                const bool pinsPending = _snapshotNeeded || dirty > 0U;
                if (pinsPending && pinsDue)
                {
                    // One record per slot: a pin, or a snapshot when several changed (at most 50 records a second).
                    if (_snapshotNeeded || dirty > 1U)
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
                    // The next pin slot: sleep until then unless serial or a restart arrives first.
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
                if (_serial.empty() && budget.serialCut.load() != 0U && budget.noticeDelivered.load() == 0U)
                {
                    appendRecord(batch, 'S', SerialLimitNotice, sizeof(SerialLimitNotice) - 1U);
                    noticeIncluded = true;
                }
                if (!runBudgetShared && !_budgetReported)
                {
                    static const char Note[] =
                        "[virtual board] the run's serial budget couldn't be shared: this start counts its own\r\n";
                    appendRecord(batch, 'S', Note, sizeof(Note) - 1U);
                    _budgetReported = true;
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
                if (batch.empty())
                {
                    _writerIdle = true;
                    _pinSlotScheduled = waitMs > 0;
                }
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
            if (noticeIncluded) budget.noticeDelivered.store(1U);
            if (restartIncluded)
            {
                std::lock_guard<std::mutex> guard(_lock);
                _restartSent = true;
            }
        }
    }

    size_t dirtyCount() const
    {
        size_t count = 0U;
        for (int i = 0; i < PinCount; ++i)
        {
            if (_pins[i].dirty) ++count;
        }
        return count;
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
    const char *_restartReason;
    bool _restartSent;
    bool _writerIdle;
    // The writer sleeps until a pin slot it has scheduled; pin changes meanwhile don't wake it.
    bool _pinSlotScheduled;
    bool _budgetReported = false;
};

BoardChannel &channel()
{
    static BoardChannel *board = new BoardChannel();
    return *board;
}

// Pins the chip refused, each reported once (a sketch writing in a loop would otherwise flood its serial).
std::mutex refusedLock;
bool refusedReported[256] = {false};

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

bool nivaloVirtualPinExists(int pin) { return pin >= 0 && pin < SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_GPIO(pin); }

bool nivaloVirtualPinCanOutput(int pin)
{
    return pin >= 0 && pin < SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_OUTPUT_GPIO(pin);
}

void nivaloVirtualPinRefused(int pin, const char *call, const char *why)
{
    {
        std::lock_guard<std::mutex> guard(refusedLock);
        const int slot = pin & 0xff;
        if (refusedReported[slot]) return;
        refusedReported[slot] = true;
    }
    char line[160];
    const int length = snprintf(line, sizeof(line), "[virtual board] %s(%d): %s; ignored\r\n", call, pin, why);
    if (length > 0) nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
}

namespace
{
bool driven(NivaloVirtualPinMode mode)
{
    return mode == NIVALO_VIRTUAL_PIN_OUTPUT || mode == NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN;
}
} // namespace

void nivaloVirtualPinMode(int pin, NivaloVirtualPinMode mode)
{
    if (!nivaloVirtualPinExists(pin)) return;
    Pin state = channel().read(pin);
    state.mode = mode;
    state.pwmBits = 0U;
    // An output drives its latch; an input shows its pull (nothing outside drives it until the editor can).
    if (driven(mode)) state.value = state.latch;
    else state.value = mode == NIVALO_VIRTUAL_PIN_INPUT_PULLUP ? 1U : 0U;
    channel().pin(pin, state, true);
}

void nivaloVirtualPinWrite(int pin, uint32_t value)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    Pin state = channel().read(pin);
    state.latch = value != 0U ? 1U : 0U;
    // The latch drives the pin only while it is a plain output (not an input, nor routed to a PWM channel).
    const bool shown = driven(state.mode) && state.value != state.latch;
    if (driven(state.mode)) state.value = state.latch;
    channel().pin(pin, state, shown);
}

void nivaloVirtualPinPwm(int pin, uint32_t duty, uint8_t bits)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    Pin state = channel().read(pin);
    const bool shown = state.mode != NIVALO_VIRTUAL_PIN_PWM || state.value != duty || state.pwmBits != bits;
    state.mode = NIVALO_VIRTUAL_PIN_PWM;
    state.value = duty;
    state.pwmBits = bits;
    channel().pin(pin, state, shown);
}

void nivaloVirtualLedWrite(int pin, bool on)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    Pin state = channel().read(pin);
    const bool shown = state.mode != NIVALO_VIRTUAL_PIN_OUTPUT || state.value != (on ? 1U : 0U);
    state.mode = NIVALO_VIRTUAL_PIN_OUTPUT;
    state.value = on ? 1U : 0U;
    state.pwmBits = 0U;
    channel().pin(pin, state, shown);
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
