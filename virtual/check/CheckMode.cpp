// Check mode (CheckMode.h): the scheduler that runs the sketch's loop task, the SDK's service task and esp_timer's
// callbacks as coroutines on one thread at the sketch's time, and the wiring between them and the checker.
#include "CheckMode.h"

#include "CheckFile.h"
#include "CheckNivalo.h"
#include "CheckRun.h"
#include "CheckWire.h"

#include <Arduino.h>
#include <NivaloVirtualBoard.h>
#include <soc/soc_caps.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

// The virtual FreeRTOS's task records (FreeRTOS.cpp).
NivaloVirtualTask *nivaloVirtualTaskMake(const char *name, uint32_t stackDepth);
void nivaloVirtualTaskEnter(NivaloVirtualTask *task);
const char *nivaloVirtualTaskName(const NivaloVirtualTask *task);
// The virtual board's services at the sketch's time (EspServices.cpp, Board.cpp, Arduino.cpp).
uint64_t nivaloVirtualTimersNextDue();
void nivaloVirtualTimersRunDue(uint64_t now);
void nivaloVirtualWatchdogCheck(uint64_t now);
bool nivaloVirtualPinHasAdc(int pin);
void nivaloVirtualPinRefresh(int pin);
void nivaloVirtualCheckResult(const std::string &json);
void nivaloVirtualChannelFlush();

namespace
{
const uint64_t RealLimitMs = 120000U;
const uint64_t RoundLimit = 1000000U;
// A round of loop() that took none of the sketch's time: the next comes this much later.
const uint64_t PollQuantumUs = 10000U;
// Reads of the clock in one turn without a wait, after which each read moves it on 1 ms: a sketch that waits for
// time in a loop of its own (while (millis() < t) {}) still gets there.
const uint32_t SpinReads = 1000U;
const size_t StackBytes = 1024U * 1024U;

struct Coroutine
{
    ucontext_t context;
    void *stack = nullptr;
    NivaloVirtualTask *task = nullptr;
    void (*code)(void *) = nullptr;
    void *parameters = nullptr;
    uint64_t wakeAt = 0U;
    bool idle = false;  // waits in nivaloCheckIdle(): a wake ends it early
    bool woken = false;
    bool ended = false;
    bool timers = false; // esp_timer's task
};

int modeKnown = -1;
std::atomic<uint64_t> clockUs{0U};
uint32_t readsThisTurn = 0U;
std::vector<Coroutine *> coroutines;
Coroutine *running = nullptr;
Coroutine *starting = nullptr;
size_t lastPicked = 0U;
ucontext_t schedulerContext;
NivaloVirtualTask *loopTaskRecord = nullptr;
std::recursive_mutex runLock;
nivalo_check::Run *run = nullptr;
std::map<int, bool> driven;
std::map<int, uint16_t> millivolts;
uint64_t rounds = 0U;
std::chrono::steady_clock::time_point realStart;
std::atomic<bool> ending{false};

std::string format(const char *pattern, ...) __attribute__((format(printf, 1, 2)));
std::string format(const char *pattern, ...)
{
    char text[512];
    va_list arguments;
    va_start(arguments, pattern);
    vsnprintf(text, sizeof(text), pattern, arguments);
    va_end(arguments);
    return text;
}

const char *chipName()
{
#if defined(NIVALO_VIRTUAL_CHIP_ESP32S2)
    return "ESP32-S2";
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32S3)
    return "ESP32-S3";
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32C3)
    return "ESP32-C3";
#else
    return "ESP32";
#endif
}

// The program ends with every result on its way out.
[[noreturn]] void endProgram()
{
    ending.store(true);
    nivaloVirtualChannelFlush();
    (void)fflush(stdout);
    (void)fflush(stderr);
    _exit(0);
}

void stopRun(const char *state, const std::string &seen)
{
    std::lock_guard<std::recursive_mutex> guard(runLock);
    if (run != nullptr) run->stop(state, seen, clockUs.load());
}

[[noreturn]] void trampoline()
{
    Coroutine *self = starting;
    starting = nullptr;
    self->code(self->parameters);
    // A FreeRTOS task never returns; the board would stop here.
    nivaloVirtualRestart("a task returned from its function");
}

Coroutine *makeCoroutine(NivaloVirtualTask *task, void (*code)(void *), void *parameters)
{
    Coroutine *made = new Coroutine();
    made->stack = mmap(NULL, StackBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (made->stack == MAP_FAILED)
    {
        delete made;
        return nullptr;
    }
    // A guard page at the stack's end: an overflow stops the program instead of writing past it.
    (void)mprotect(made->stack, 4096U, PROT_NONE);
    made->task = task;
    made->code = code;
    made->parameters = parameters;
    made->wakeAt = clockUs.load();
    getcontext(&made->context);
    made->context.uc_stack.ss_sp = made->stack;
    made->context.uc_stack.ss_size = StackBytes;
    made->context.uc_link = nullptr;
    makecontext(&made->context, reinterpret_cast<void (*)()>(trampoline), 0);
    coroutines.push_back(made);
    return made;
}

void switchTo(Coroutine *next)
{
    running = next;
    readsThisTurn = 0U;
    nivaloVirtualTaskEnter(next->task);
    swapcontext(&schedulerContext, &next->context);
    running = nullptr;
    nivaloVirtualTaskEnter(loopTaskRecord);
}

void yieldToScheduler()
{
    Coroutine *self = running;
    swapcontext(&self->context, &schedulerContext);
}

bool ready(const Coroutine *each, uint64_t now)
{
    if (each->ended) return false;
    if (each->idle && each->woken) return true;
    return each->wakeAt <= now;
}

Coroutine *pick(uint64_t now)
{
    const size_t count = coroutines.size();
    for (size_t step = 1U; step <= count; ++step)
    {
        const size_t index = (lastPicked + step) % count;
        if (ready(coroutines[index], now))
        {
            lastPicked = index;
            return coroutines[index];
        }
    }
    return nullptr;
}

void loopTask(void *)
{
    setup();
    for (;;)
    {
        const uint64_t started = clockUs.load();
        loop();
        if (++rounds >= RoundLimit)
        {
            stopRun("notFinished", "the check ran out of rounds of loop() (1,000,000)");
            endProgram();
        }
        nivaloCheckSleep(clockUs.load() == started ? PollQuantumUs : 0U);
    }
}

void timerTask(void *)
{
    for (;;)
    {
        nivaloVirtualTimersRunDue(clockUs.load());
        running->wakeAt = nivaloVirtualTimersNextDue();
        yieldToScheduler();
    }
}

// The real-time limit, kept by a thread of its own: a sketch stuck in a loop that never waits doesn't stop it.
void realTimeGuard()
{
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (ending.load()) return;
        const uint64_t elapsed = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - realStart)
                                     .count();
        if (elapsed < RealLimitMs) continue;
        stopRun("notFinished", "the check ran out of time (120 s)");
        endProgram();
    }
}

// No socket can be opened by this thread, which runs the sketch and the SDK (the board channel's writer, started
// before, keeps its own connection): every socket() fails with EPERM.
bool forbidSockets()
{
#if defined(__x86_64__)
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socketpair, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
    };
    struct sock_fprog program = {(unsigned short)(sizeof(filter) / sizeof(filter[0])), filter};
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0;
#else
    return false;
#endif
}

bool readFile(const char *path, std::string *text)
{
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    char buffer[4096];
    size_t got = 0U;
    while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0U)
    {
        text->append(buffer, got);
        if (text->size() > 1024U * 1024U) break;
    }
    fclose(file);
    return true;
}

void refuseFile(int line, int column, const std::string &error)
{
    nivaloVirtualCheckResult(format("{\"line\":%d,\"column\":%d,\"error\":%s}", line, column,
                                    nivalo_check::jsonString(error).c_str()));
}

// What only the chip can tell: its pins, which of them can be outputs, which have an ADC.
bool chipAllows(const nivalo_check::File &file)
{
    for (const nivalo_check::Statement &statement : file.statements)
    {
        int pin = -1;
        bool output = false;
        bool analog = false;
        if ((statement.kind == nivalo_check::Statement::Start || statement.kind == nivalo_check::Statement::Set))
        {
            if (statement.input.type == nivalo_check::Input::Pin) pin = statement.input.pin;
            if (statement.input.type == nivalo_check::Input::Analog)
            {
                pin = statement.input.pin;
                analog = true;
            }
        }
        else if (statement.kind == nivalo_check::Statement::Release)
        {
            pin = statement.pin;
        }
        else if ((statement.kind == nivalo_check::Statement::Within || statement.kind == nivalo_check::Statement::For) &&
                 (statement.expect.type == nivalo_check::Expect::PinIs ||
                  statement.expect.type == nivalo_check::Expect::PinStays))
        {
            pin = statement.expect.pin;
            output = true;
        }
        if (pin < 0) continue;
        if (!nivaloVirtualPinExists(pin))
        {
            refuseFile(statement.line, 1, format("GPIO %d doesn't exist on the %s", pin, chipName()));
            return false;
        }
        if (output && !nivaloVirtualPinCanOutput(pin))
        {
            refuseFile(statement.line, 1, format("GPIO %d is input only", pin));
            return false;
        }
        if (analog && !nivaloVirtualPinHasAdc(pin))
        {
            refuseFile(statement.line, 1, format("GPIO %d has no ADC on the %s", pin, chipName()));
            return false;
        }
    }
    return true;
}
} // namespace

bool nivaloCheckMode()
{
    if (modeKnown < 0)
    {
        const char *path = getenv("NIVALO_VIRTUAL_CHECKS");
        modeKnown = path != nullptr && path[0] != '\0' ? 1 : 0;
    }
    return modeKnown == 1;
}

uint64_t nivaloCheckNow()
{
    if (running != nullptr && ++readsThisTurn > SpinReads) clockUs.fetch_add(1000U);
    return clockUs.load();
}

void nivaloCheckSleep(uint64_t us)
{
    Coroutine *self = running;
    if (self == nullptr) return; // the scheduler's own calls never wait
    self->wakeAt = clockUs.load() + us;
    self->idle = false;
    yieldToScheduler();
}

void nivaloCheckIdle(uint64_t maxUs)
{
    Coroutine *self = running;
    if (self == nullptr) return;
    if (self->woken)
    {
        self->woken = false;
        self->wakeAt = clockUs.load();
        self->idle = false;
        yieldToScheduler();
        return;
    }
    self->wakeAt = clockUs.load() + maxUs;
    self->idle = true;
    yieldToScheduler();
    self->idle = false;
    self->woken = false;
}

void nivaloCheckWake()
{
    for (Coroutine *each : coroutines)
    {
        if (!each->timers) each->woken = true;
    }
}

bool nivaloCheckSpawn(NivaloVirtualTask *task, void (*code)(void *), void *parameters)
{
    const char *name = nivaloVirtualTaskName(task);
    if (strcmp(name, "nivalo") != 0)
        nivaloCheckCannot(format("the sketch starts its own task \"%s\"; checks run only setup() and loop()", name));
    return makeCoroutine(task, code, parameters) != nullptr;
}

[[noreturn]] void nivaloCheckEndTask()
{
    running->ended = true;
    yieldToScheduler();
    for (;;) yieldToScheduler();
}

[[noreturn]] void nivaloCheckCannot(const std::string &seen)
{
    stopRun("notChecked", seen);
    endProgram();
}

[[noreturn]] void nivaloCheckRestart(const char *)
{
    stopRun("notChecked", "the board restarted at " + nivalo_check::seconds(clockUs.load()));
    endProgram();
}

void nivaloCheckPinShown(int pin, uint8_t mode, uint32_t value)
{
    std::lock_guard<std::recursive_mutex> guard(runLock);
    if (run == nullptr) return;
    const bool output = mode == NIVALO_VIRTUAL_PIN_OUTPUT || mode == NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN;
    run->pin(pin, output || mode == NIVALO_VIRTUAL_PIN_PWM, mode == NIVALO_VIRTUAL_PIN_PWM, value != 0U, clockUs.load());
}

void nivaloCheckSensorRead(const char *sensor)
{
    std::lock_guard<std::recursive_mutex> guard(runLock);
    if (run != nullptr) run->sensorRead(sensor, clockUs.load());
}

void nivaloCheckReport(const std::string &name, const nivalo_check::Reported &value, int64_t utcUs)
{
    std::lock_guard<std::recursive_mutex> guard(runLock);
    if (run == nullptr) return;
    const int64_t at = utcUs - NivaloCheckEpochUs;
    run->report(name, value, at > 0 ? (uint64_t)at : 0U, clockUs.load());
}

void nivaloCheckCallAnswered(int callLine, bool succeeded, const std::string &why)
{
    std::lock_guard<std::recursive_mutex> guard(runLock);
    if (run != nullptr) run->callAnswered(callLine, succeeded, why, clockUs.load());
}

bool nivaloCheckDriven(int pin, bool *high)
{
    const auto found = driven.find(pin);
    if (found == driven.end()) return false;
    *high = found->second;
    return true;
}

bool nivaloCheckMillivolts(int pin, uint16_t *value)
{
    const auto found = millivolts.find(pin);
    if (found == millivolts.end()) return false;
    *value = found->second;
    return true;
}

[[noreturn]] void nivaloCheckMain()
{
    realStart = std::chrono::steady_clock::now();
    std::string text;
    const char *path = getenv("NIVALO_VIRTUAL_CHECKS");
    if (!readFile(path, &text))
    {
        refuseFile(1, 1, "the checks file can't be read");
        endProgram();
    }
    static nivalo_check::File file = nivalo_check::parse(text);
    if (!file.ok)
    {
        refuseFile(file.errorLine, file.errorColumn, file.error);
        endProgram();
    }
    if (!chipAllows(file)) endProgram();
    for (const nivalo_check::Statement &statement : file.statements)
    {
        if (statement.kind == nivalo_check::Statement::Sensor)
            nivaloCheckWireAttach(statement.sensor, statement.part, statement.address);
    }
    if (!forbidSockets()) fputs("[check] sockets could not be forbidden on this host\n", stderr);

    nivalo_check::Hooks hooks;
    hooks.apply = [](const nivalo_check::Input &input) {
        switch (input.type)
        {
        case nivalo_check::Input::Pin:
            driven[input.pin] = input.high;
            nivaloVirtualPinRefresh(input.pin);
            break;
        case nivalo_check::Input::Analog: millivolts[input.pin] = (uint16_t)input.millivolts; break;
        case nivalo_check::Input::Field: nivaloCheckWireSet(input.sensor, input.field, input.value, clockUs.load()); break;
        }
    };
    hooks.release = [](int pin) {
        driven.erase(pin);
        millivolts.erase(pin);
        nivaloVirtualPinRefresh(pin);
    };
    hooks.call = [](const nivalo_check::Statement &statement) {
        nivaloCheckNivaloCall(statement.line, statement.function, statement.arguments);
    };
    hooks.emit = [](const std::string &line) { nivaloVirtualCheckResult(line); };
    static nivalo_check::Run checker(file, hooks);

    loopTaskRecord = nivaloVirtualTaskMake("loopTask", CONFIG_ARDUINO_LOOP_STACK_SIZE);
    nivaloVirtualTaskEnter(loopTaskRecord);
    Coroutine *timers = makeCoroutine(nivaloVirtualTaskMake("esp_timer", 4096U), timerTask, nullptr);
    timers->timers = true;
    timers->wakeAt = UINT64_MAX;
    (void)makeCoroutine(loopTaskRecord, loopTask, nullptr);
    {
        std::lock_guard<std::recursive_mutex> guard(runLock);
        run = &checker;
        run->begin(0U);
    }
    std::thread(realTimeGuard).detach();

    for (;;)
    {
        {
            std::lock_guard<std::recursive_mutex> guard(runLock);
            if (run->done()) endProgram();
        }
        const uint64_t now = clockUs.load();
        nivaloVirtualWatchdogCheck(now);
        if (!timers->ended && running != timers) timers->wakeAt = nivaloVirtualTimersNextDue();
        Coroutine *next = pick(now);
        if (next != nullptr)
        {
            starting = next;
            switchTo(next);
            std::lock_guard<std::recursive_mutex> guard(runLock);
            run->boundary(clockUs.load());
            continue;
        }
        uint64_t at = UINT64_MAX;
        {
            std::lock_guard<std::recursive_mutex> guard(runLock);
            run->quiet(now);
            if (run->done()) endProgram();
            at = run->nextDeadline();
        }
        for (const Coroutine *each : coroutines)
        {
            if (!each->ended && each->wakeAt < at) at = each->wakeAt;
        }
        if (at == UINT64_MAX)
        {
            stopRun("notFinished", "every task waits, and nothing it waits for comes");
            endProgram();
        }
        clockUs.store(at > now ? at : now + 1U);
    }
}
