// The virtual board itself (NivaloVirtualBoard.h): its clock, its pin table, the board channel that carries
// serial output, pin states and restarts out of the sandbox, restarts, and the service task's idle wait.
#include <NivaloVirtualBoard.h>

#include "../../check/CheckInputs.h"
#include "../../check/CheckMode.h"
#include "../../check/CheckPins.h"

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

#include <sys/time.h>
#include <time.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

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
// Answers to inputs waiting to go, beyond which the reader's records wait in the socket: the reader sends one input at
// a time, so only a reader that doesn't take what the board writes gets here.
const size_t AnswersMax = 16U;
const char SerialLimitNotice[] = "\r\n[serial output limit reached (8 MiB); the rest isn't shown]\r\n";

const std::chrono::steady_clock::time_point &startTime()
{
    static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    return start;
}

// The run's memory: one page that nivalo-virtual-init shares with every start of the program (NIVALO_VIRTUAL_RUN_FD),
// all zero when the run begins; a program started without init has a page of its own. The serial budget is at its
// start, the inputs' memory (nivaloVirtualRunMemory()) from RunInputsOffset on.
const size_t RunPageBytes = 4096U;
const size_t RunInputsOffset = 64U;

// The run's serial budget, shared with every other start of the program; a program started without init counts on
// its own. The notice is pending, for the run, from the first output the limit holds back until a reader has taken
// it, whichever start that is.
struct RunBudget
{
    std::atomic<uint64_t> serialBytes;
    std::atomic<uint32_t> serialCut;
    std::atomic<uint32_t> noticeDelivered;
};
static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2, "the run budget is shared between processes");
static_assert(sizeof(RunBudget) <= RunInputsOffset, "the run budget stays before the inputs' memory");

// False when init passed a page that couldn't be mapped: the channel says so once.
bool runBudgetShared = true;

uint8_t *runPage()
{
    static uint8_t *page = []() -> uint8_t * {
        const char *descriptor = getenv("NIVALO_VIRTUAL_RUN_FD");
        if (descriptor != NULL && descriptor[0] != '\0')
        {
            void *shared = mmap(NULL, RunPageBytes, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(descriptor), 0);
            if (shared != MAP_FAILED) return static_cast<uint8_t *>(shared);
            runBudgetShared = false;
        }
        uint8_t *own = new uint8_t[RunPageBytes]();
        new (own) RunBudget();
        return own;
    }();
    return page;
}

RunBudget &runBudget() { return *reinterpret_cast<RunBudget *>(runPage()); }

// A pin as the chip holds it: its input and output enables, open drain, pulls, the output latch a digital write
// sets, and what drives it through the GPIO matrix (the GPIO's own latch, an LEDC channel, or the kit's RGB LED
// driver). What it shows (mode, value, PWM bits) follows from those (show()). As on the board, the latch drives the
// pin only while it is an output routed to the GPIO; it is applied when the pin becomes one.
struct Pin
{
    Pin()
        : input(false), output(false), openDrain(false), analog(false), pull(0U), latch(0U), channel(-1), duty(0U),
          dutyBits(0U), led(false), ledOn(false), outsideLevel(-1), outsideMillivolts(-1),
          mode(NIVALO_VIRTUAL_PIN_UNSET), value(0U), pwmBits(0U), dirty(false)
    {
    }

    bool input;
    bool output;
    bool openDrain;
    bool analog;
    uint8_t pull; // 0 none, 1 up, 2 down
    uint32_t latch;
    int channel; // the LEDC channel routed to the pin, or -1
    uint32_t duty;
    uint8_t dutyBits;
    bool led;
    bool ledOn;
    // What drives it from outside (nivaloVirtualPinOutside()): a level (0, 1) and a voltage in millivolts, -1 for none.
    int8_t outsideLevel;
    int32_t outsideMillivolts;
    // What it shows.
    NivaloVirtualPinMode mode;
    uint32_t value;
    uint8_t pwmBits;
    bool dirty;
};

void show(Pin &pin)
{
    pin.pwmBits = 0U;
    if (pin.output && pin.channel >= 0)
    {
        pin.mode = NIVALO_VIRTUAL_PIN_PWM;
        pin.value = pin.duty;
        pin.pwmBits = pin.dutyBits;
    }
    else if (pin.output && pin.led)
    {
        pin.mode = NIVALO_VIRTUAL_PIN_OUTPUT;
        pin.value = pin.ledOn ? 1U : 0U;
    }
    else if (pin.output)
    {
        pin.mode = pin.openDrain ? NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN : NIVALO_VIRTUAL_PIN_OUTPUT;
        // An open-drain output with its latch HIGH releases the pad: what drives it from outside decides the level,
        // else its pull, and the latch stays for a later mode change.
        if (pin.openDrain && pin.latch != 0U)
            pin.value = pin.outsideLevel >= 0 ? (uint32_t)pin.outsideLevel : (pin.pull == 1U ? 1U : 0U);
        else pin.value = pin.latch;
    }
    else if (pin.analog)
    {
        pin.mode = NIVALO_VIRTUAL_PIN_ANALOG;
        pin.value = 0U;
    }
    else if (pin.input)
    {
        // An input reads its pull, unless something outside drives it (a checks file, an input).
        pin.mode = pin.pull == 1U ? NIVALO_VIRTUAL_PIN_INPUT_PULLUP
                                  : (pin.pull == 2U ? NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN : NIVALO_VIRTUAL_PIN_INPUT);
        if (pin.outsideLevel >= 0) pin.value = (uint32_t)pin.outsideLevel;
        else pin.value = pin.pull == 1U ? 1U : 0U;
    }
    else
    {
        pin.mode = NIVALO_VIRTUAL_PIN_UNSET;
        pin.value = 0U;
    }
}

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

    // Changes pins in place, under one lock, so two calls on one pin never undo each other: apply(number, pin) for
    // each pin from first to last. A pin whose shown state changed gets a record.
    template <typename Apply> void change(int first, int last, Apply apply)
    {
        std::vector<int> changed;
        {
            std::lock_guard<std::mutex> guard(_lock);
            bool any = false;
            for (int number = first; number <= last; ++number)
            {
                Pin &pin = _pins[number];
                const NivaloVirtualPinMode mode = pin.mode;
                const uint32_t value = pin.value;
                const uint8_t bits = pin.pwmBits;
                apply(number, pin);
                show(pin);
                if (pin.mode == mode && pin.value == value && pin.pwmBits == bits) continue;
                pin.dirty = true;
                any = true;
                changed.push_back(number);
                if (!_socketMode)
                {
                    fprintf(stderr, "[pin] GPIO%d %s %u\n", number, modeName(pin.mode), (unsigned)pin.value);
                }
            }
            // A pin slot already scheduled sends this change too; the writer sleeps until then.
            if (any && _socketMode && !_pinSlotScheduled) wakeWriter();
        }
        // Every change, before the channel's 20 ms coalescing: the checker sees each one at its time, and so do the
        // sensors on a pin (a DHT22's start signal), in a device run on the board's clock.
        for (int number : changed)
        {
            const Pin state = read(number);
            if (nivaloCheckMode()) nivaloCheckPinShown(number, state.mode, state.value);
            else
                nivaloCheckPinsShown(number, state.mode == NIVALO_VIRTUAL_PIN_OUTPUT && state.value == 0U,
                                     nivaloVirtualMicros());
        }
    }

    // A check result: one 'C' record, never dropped; without a socket, a "check" line on stderr.
    void result(const std::string &json)
    {
        if (!_socketMode)
        {
            fprintf(stderr, "check %s\n", json.c_str());
            (void)fflush(stderr);
            return;
        }
        std::lock_guard<std::mutex> guard(_lock);
        _results.push_back(json);
        wakeWriter();
    }

    // Before a check's program ends: what is queued gets up to waitMs to leave (a reader may connect late). False when
    // check results are still queued then.
    bool flush(uint64_t waitMs)
    {
        if (!_socketMode)
        {
            (void)fflush(stdout);
            (void)fflush(stderr);
            return true;
        }
        for (uint64_t waited = 0U; waited < waitMs; waited += 10U)
        {
            {
                std::lock_guard<std::mutex> guard(_lock);
                wakeWriter();
                if (_results.empty() && _resultsInFlight == 0U && _serial.empty() && dirtyCount() == 0U) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::lock_guard<std::mutex> guard(_lock);
        return _results.empty() && _resultsInFlight == 0U;
    }

    Pin read(int number)
    {
        std::lock_guard<std::mutex> guard(_lock);
        return _pins[number];
    }

    // Opens the channel (main() calls it before setup()), so a reader gets this start's snapshot and any pending
    // notice even from a sketch that stays quiet.
    void start() {}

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
        // A new connection's records start afresh; answers still waiting go on it.
        _inHeader = 0U;
        _inPayload.clear();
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
        // What the reader sends is read at the next round's start (readInputs()), where the end of its stream is a
        // disconnect too.
        if ((fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) disconnect();
    }

    // What the reader sent (NivaloVirtualBoard.h, "Inputs"), read without waiting: each 'I' record is answered by an
    // 'O' queued for the batch, every other kind is skipped. A record may come in pieces. Nothing is read while
    // AnswersMax answers wait. False when the reader went away.
    bool readInputs()
    {
        for (int round = 0; round < 16; ++round)
        {
            {
                std::lock_guard<std::mutex> guard(_lock);
                if (_answers.size() >= AnswersMax) return true;
            }
            uint8_t bytes[512];
            const ssize_t n = recv(_fd, bytes, sizeof(bytes), MSG_DONTWAIT);
            if (n == 0) return false;
            if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
            for (ssize_t i = 0; i < n; ++i) take(bytes[i]);
        }
        return true;
    }

    void take(uint8_t byte)
    {
        if (_inHeader < 3U)
        {
            _header[_inHeader++] = byte;
            if (_inHeader < 3U) return;
            _inLength = (size_t)_header[1] | ((size_t)_header[2] << 8);
            _inRead = 0U;
            _inPayload.clear();
            if (_inLength == 0U) received();
            return;
        }
        if (_header[0] == 'I') _inPayload.push_back((char)byte);
        if (++_inRead == _inLength) received();
    }

    // A whole record: an input gets its answer (or none, NivaloVirtualBoard.h); the next record's header follows.
    void received()
    {
        _inHeader = 0U;
        if (_header[0] != 'I') return;
        std::string answer =
            nivaloInputsReceive(reinterpret_cast<const uint8_t *>(_inPayload.data()), _inPayload.size());
        _inPayload.clear();
        if (answer.empty()) return;
        std::lock_guard<std::mutex> guard(_lock);
        _answers.push_back(std::move(answer));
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
                    // The retry waits its full 200 ms: nothing wakes it (the writer isn't marked idle), and what
                    // changes meanwhile is kept for the snapshot that follows the connect.
                    waitForWork(200);
                    continue;
                }
                std::lock_guard<std::mutex> guard(_lock);
                _snapshotNeeded = true;
            }
            if (!readInputs())
            {
                disconnect();
                continue;
            }
            std::string batch;
            bool restartIncluded = false;
            bool noticeIncluded = false;
            bool budgetNoteIncluded = false;
            int waitMs = -1;
            RunBudget &budget = runBudget();
            {
                std::lock_guard<std::mutex> guard(_lock);
                // Answers to inputs first: never dropped, and ahead of everything else.
                _answersInFlight = 0U;
                for (const std::string &each : _answers)
                {
                    appendRecord(batch, 'O', each.data(), each.size());
                    ++_answersInFlight;
                }
                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
                const bool pinsDue = now - lastPins >= PinInterval;
                const size_t dirty = dirtyCount();
                const bool pinsPending = _snapshotNeeded || dirty > 0U;
                if (pinsPending && pinsDue)
                {
                    // One record per slot: a pin, or a snapshot when several changed (at most 50 records a second).
                    if (_snapshotNeeded || dirty > 1U)
                    {
                        // Every pin the sketch set up; a pin that left the table (reset) is covered by its absence.
                        std::string snapshot;
                        uint8_t count = 0;
                        for (int i = 0; i < PinCount; ++i)
                        {
                            _pins[i].dirty = false;
                            if (_pins[i].mode == NIVALO_VIRTUAL_PIN_UNSET || count >= SnapshotPinsMax) continue;
                            appendPin(snapshot, i, _pins[i]);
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
                    budgetNoteIncluded = true;
                }
                _resultsInFlight = 0U;
                for (const std::string &each : _results)
                {
                    if (batch.size() > 32U * 1024U) break;
                    appendRecord(batch, 'C', each.data(), each.size());
                    ++_resultsInFlight;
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
            {
                std::lock_guard<std::mutex> guard(_lock);
                for (size_t sent = 0U; sent < _resultsInFlight && !_results.empty(); ++sent) _results.pop_front();
                _resultsInFlight = 0U;
                for (size_t sent = 0U; sent < _answersInFlight && !_answers.empty(); ++sent) _answers.pop_front();
                _answersInFlight = 0U;
            }
            if (noticeIncluded) budget.noticeDelivered.store(1U);
            if (budgetNoteIncluded) _budgetReported = true;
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
    std::deque<std::string> _results;
    size_t _resultsInFlight = 0U;
    // Answers to inputs ('O' payloads), and the record coming in: only the writer's thread reads and parses.
    std::deque<std::string> _answers;
    size_t _answersInFlight = 0U;
    uint8_t _header[3] = {0U, 0U, 0U};
    size_t _inHeader = 0U;
    size_t _inLength = 0U;
    size_t _inRead = 0U;
    std::string _inPayload;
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

namespace
{
std::atomic<uint64_t> clockAdvanceUs{0U};
}

uint64_t nivaloVirtualMicros()
{
    if (nivaloCheckMode()) return nivaloCheckNow();
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                           startTime())
               .count() +
           clockAdvanceUs.load();
}

void nivaloVirtualAdvanceClockForTest(uint64_t us)
{
    clockAdvanceUs.fetch_add(us);
}

void nivaloVirtualSerialWrite(const uint8_t *data, size_t length)
{
    if (data != NULL && length > 0U) channel().serial(data, length);
}

namespace
{
// A GPIO the sketch may use. The C6's GPIO24 to GPIO30 are its module's flash and the flash's supply (on no header of
// the ESP32-C6-DevKitC-1): the sketch's calls refuse them as GPIOs the chip doesn't have. ESP-IDF's masks
// (soc_caps.h, driver/gpio.h) keep them, as the chip's own do.
bool sketchPin(int pin)
{
#if defined(CONFIG_IDF_TARGET_ESP32C6)
    return pin < 24 || pin > 30;
#else
    (void)pin;
    return true;
#endif
}
} // namespace

bool nivaloVirtualPinExists(int pin)
{
    return pin >= 0 && pin < SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_GPIO(pin) && sketchPin(pin);
}

bool nivaloVirtualPinCanOutput(int pin)
{
    return pin >= 0 && pin < SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_OUTPUT_GPIO(pin) && sketchPin(pin);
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

void nivaloVirtualBoardStart() { channel().start(); }

void nivaloVirtualPinConfigure(int pin, unsigned flags)
{
    if (!nivaloVirtualPinExists(pin)) return;
    channel().change(pin, pin, [flags](int, Pin &state) {
        state.input = (flags & NIVALO_VIRTUAL_PIN_CONFIG_INPUT) != 0U;
        state.output = (flags & NIVALO_VIRTUAL_PIN_CONFIG_OUTPUT) != 0U;
        state.openDrain = (flags & NIVALO_VIRTUAL_PIN_CONFIG_OPEN_DRAIN) != 0U;
        state.analog = (flags & NIVALO_VIRTUAL_PIN_CONFIG_ANALOG) != 0U;
        state.pull = (flags & NIVALO_VIRTUAL_PIN_CONFIG_PULLUP) != 0U
                         ? 1U
                         : ((flags & NIVALO_VIRTUAL_PIN_CONFIG_PULLDOWN) != 0U ? 2U : 0U);
        // gpio_config routes the pin to the GPIO: no LEDC channel or LED driver drives it after.
        state.channel = -1;
        state.led = false;
    });
}

void nivaloVirtualPinDirection(int pin, bool input, bool output, bool openDrain)
{
    if (!nivaloVirtualPinExists(pin)) return;
    channel().change(pin, pin, [input, output, openDrain](int, Pin &state) {
        // gpio_set_direction: the enables and open drain change, the pulls stay; an output enable routes the GPIO.
        state.input = input;
        state.output = output;
        state.openDrain = openDrain;
        state.analog = false;
        state.channel = -1;
        state.led = false;
    });
}

void nivaloVirtualPinWrite(int pin, uint32_t value)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    channel().change(pin, pin, [value](int, Pin &state) { state.latch = value != 0U ? 1U : 0U; });
}

void nivaloVirtualPwmAttach(int pin, int ledcChannel, uint32_t duty, uint8_t bits)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    channel().change(pin, pin, [ledcChannel, duty, bits](int, Pin &state) {
        // ledc_channel_config: the pin becomes a plain output (input and open drain off) driven by the channel.
        state.input = false;
        state.output = true;
        state.openDrain = false;
        state.analog = false;
        state.led = false;
        state.channel = ledcChannel;
        state.duty = duty;
        state.dutyBits = bits;
    });
}

void nivaloVirtualPwmShow(int ledcChannel, uint32_t duty, uint8_t bits)
{
    channel().change(0, SOC_GPIO_PIN_COUNT - 1, [ledcChannel, duty, bits](int, Pin &state) {
        if (state.channel != ledcChannel) return;
        state.duty = duty;
        state.dutyBits = bits;
    });
}

void nivaloVirtualPwmDetach(int pin)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    // pinMatrixOutDetach: the GPIO drives the pin again, with its latch; its enables stay as the channel left them.
    channel().change(pin, pin, [](int, Pin &state) { state.channel = -1; });
}

void nivaloVirtualLedWrite(int pin, bool on)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    channel().change(pin, pin, [on](int, Pin &state) {
        state.output = true;
        state.analog = false;
        state.channel = -1;
        state.led = true;
        state.ledOn = on;
    });
}

int nivaloVirtualPinRead(int pin)
{
    if (!nivaloVirtualPinExists(pin)) return 0;
    const Pin state = channel().read(pin);
    // With its input disabled a pin reads 0, as ESP-IDF documents.
    if (!state.input) return 0;
    // A sensor of the file (a check's, a device run's wiring) answers on its pin, wherever the board doesn't drive the
    // line itself.
    int level = 0;
    const bool released = !state.output || (state.openDrain && state.latch != 0U);
    if (released && nivaloCheckPinsLevel(pin, &level, nivaloCheckMode() ? nivaloCheckTime() : nivaloVirtualMicros()))
        return level;
    return state.value != 0U ? 1 : 0;
}

uint16_t nivaloVirtualAnalogMillivolts(int pin)
{
    if (!nivaloVirtualPinExists(pin)) return 0U;
    // The voltage from outside (a checks file, an input); otherwise a fixed, documented mid-scale reading (README,
    // "Virtual board").
    uint16_t millivolts = 1650U;
    (void)nivaloVirtualPinMillivolts(pin, &millivolts);
    return millivolts;
}

bool nivaloVirtualPinOutside(int pin, NivaloVirtualOutside what, uint16_t millivolts, bool refuseOutput)
{
    if (!nivaloVirtualPinExists(pin)) return false;
    bool refused = false;
    // In one step with what the sketch does to the pin: an output it makes later is shown as it drives it.
    channel().change(pin, pin, [what, millivolts, refuseOutput, &refused](int, Pin &state) {
        if (refuseOutput && state.output)
        {
            refused = true;
            return;
        }
        switch (what)
        {
        case NIVALO_VIRTUAL_OUTSIDE_LOW: state.outsideLevel = 0; break;
        case NIVALO_VIRTUAL_OUTSIDE_HIGH: state.outsideLevel = 1; break;
        case NIVALO_VIRTUAL_OUTSIDE_MILLIVOLTS: state.outsideMillivolts = millivolts; break;
        case NIVALO_VIRTUAL_OUTSIDE_RELEASE:
            state.outsideLevel = -1;
            state.outsideMillivolts = -1;
            break;
        }
    });
    return !refused;
}

bool nivaloVirtualPinDriven(int pin, bool *high)
{
    if (!nivaloVirtualPinExists(pin)) return false;
    const Pin state = channel().read(pin);
    if (state.outsideLevel < 0) return false;
    *high = state.outsideLevel == 1;
    return true;
}

bool nivaloVirtualPinMillivolts(int pin, uint16_t *millivolts)
{
    if (!nivaloVirtualPinExists(pin)) return false;
    const Pin state = channel().read(pin);
    if (state.outsideMillivolts < 0) return false;
    *millivolts = (uint16_t)state.outsideMillivolts;
    return true;
}

uint8_t *nivaloVirtualRunMemory(size_t *length)
{
    *length = RunPageBytes - RunInputsOffset;
    return runPage() + RunInputsOffset;
}

void nivaloVirtualCheckResult(const std::string &json) { channel().result(json); }
bool nivaloVirtualChannelFlush(uint64_t waitMs) { return channel().flush(waitMs); }

[[noreturn]] void nivaloVirtualExit(int code, const char *reason)
{
    // A check ends where the board would restart (or its store is gone).
    if (nivaloCheckMode()) nivaloCheckRestart(reason);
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
    if (nivaloCheckMode())
    {
        nivaloCheckWake();
        return;
    }
    std::call_once(wakeOnce, makeWakePipe);
    if (wakePipe[1] >= 0)
    {
        const char byte = 1;
        (void)!write(wakePipe[1], &byte, 1);
    }
}

void nivaloServiceIdle(uint32_t maxMs)
{
    if (nivaloCheckMode())
    {
        nivaloCheckIdle((uint64_t)maxMs * 1000U);
        return;
    }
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

// The time of day the program's own code reads (virtual/NivaloVirtual.cmake wraps time() and gettimeofday()): in check
// mode the sketch's clock from 2026-01-01T00:00:00Z, otherwise the host's.
extern "C" time_t __real_time(time_t *out);
extern "C" int __real_gettimeofday(struct timeval *tv, void *tz);

extern "C" time_t __wrap_time(time_t *out)
{
    if (!nivaloCheckMode()) return __real_time(out);
    const time_t now = (time_t)((NivaloCheckEpochUs + (int64_t)nivaloCheckNow()) / 1000000LL);
    if (out != NULL) *out = now;
    return now;
}

extern "C" int __wrap_gettimeofday(struct timeval *tv, void *tz)
{
    if (!nivaloCheckMode()) return __real_gettimeofday(tv, tz);
    if (tv != NULL)
    {
        const int64_t us = NivaloCheckEpochUs + (int64_t)nivaloCheckNow();
        tv->tv_sec = (time_t)(us / 1000000LL);
        tv->tv_usec = (suseconds_t)(us % 1000000LL);
    }
    return 0;
}
