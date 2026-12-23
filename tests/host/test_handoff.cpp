// The starter API's function handlers (Nivalo.h) and their handoff to the sketch's task
// (NivaloHandoff.h): the real executor, prepared arguments, invocation, handoff, handler adapter and
// SNTP queue (NivaloSyncQueue), on a fake platform with a durable journal, a settable clock under one
// lock, a handler timer on a clock the test moves and a GPIO that counts its writes. A handler drives
// a physical output, so each case is one of row 3's rules:
// - the final fresh clock and deadline check runs in the handoff, immediately before the handler,
//   and no synchronisation made before its reading is left out of it;
// - an expired or untrusted clock never calls the handler, and a lost synchronisation keeps it
//   untrusted until a fresh one;
// - a duplicate, a replay, a stale or repeated completion, or a reset never applies an effect twice;
// - an offer that expires before the sketch takes it is withdrawn atomically;
// - a handler that does not return restarts the board after its budget, whatever the service does;
// - an argument of the wrong type, missing or out of range never reaches the output.

#include "Nivalo.h"
#include "NivaloAckQueue.h"
#include "NivaloArguments.h"
#include "NivaloDownlink.h"
#include "NivaloExecutor.h"
#include "NivaloHandoff.h"
#include "NivaloInvocation.h"
#include "NivaloJournal.h"
#include "NivaloSketchFunctions.h"
#include "v11_test_support.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
const int64_t MonotonicBaseUs = 5000000000LL;

int64_t utc(const char *text)
{
    int64_t ms = 0;
    V11_CHECK(nivaloParseUtc(text, &ms), "bad timestamp " << text);
    return ms;
}

// The clock elapsedSeconds after 12:00:00 (the commands' issuedAt).
NivaloClockReading at(int64_t elapsedSeconds);

NivaloClockReading reading(const char *now, int64_t elapsedSeconds, bool valid = true)
{
    NivaloClockReading value;
    value.valid = valid;
    value.utcMs = utc(now);
    value.utcUs = value.utcMs * 1000LL;
    value.monotonicUs = MonotonicBaseUs + elapsedSeconds * 1000000LL;
    return value;
}

NivaloClockReading at(int64_t elapsedSeconds)
{
    NivaloClockReading value = reading("2026-11-24T12:00:00Z", elapsedSeconds);
    value.utcMs += elapsedSeconds * 1000LL;
    value.utcUs = value.utcMs * 1000LL;
    return value;
}

std::string commandId(uint32_t seq)
{
    char id[37];
    std::snprintf(id, sizeof(id), "44444444-4444-4444-8444-4444%08lx", (unsigned long)seq);
    return id;
}

// One command through the real downlink parser: issued 12:00:00, expires 12:05:00 unless given.
NivaloOperation command(uint32_t seq, const std::string &arguments, const char *expiresAt = "2026-11-24T12:05:00Z")
{
    const std::string id = commandId(seq);
    const std::string payload = "{\"commandSeq\":" + std::to_string(seq) +
                                ",\"issuedAt\":\"2026-11-24T12:00:00Z\",\"expiresAt\":\"" + expiresAt +
                                "\",\"command\":\"configure\",\"arguments\":" + arguments + "}";
    const std::string envelope = std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":"
                                             "\"33333333-3333-4333-8333-3333000000ee\",\"deviceId\":\"") +
                                 DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"correlationId\":\"" + id +
                                 "\",\"payload\":" + payload + "}";
    const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + "/commands/" + id;
    NivaloTopics topics;
    topics.configure(DeviceId);
    NivaloOperation operation;
    V11_CHECK(nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()),
                                  envelope.size(), &operation) == NIVALO_DOWNLINK_IDENTIFIED,
              "downlink not identified");
    return operation;
}

// The output a handler drives.
struct Gpio
{
    int writes = 0;
    bool level = false;
    void write(bool on)
    {
        writes++;
        level = on;
    }
};

// The device's executor platform as far as a generic command goes (NivaloDeviceSdk.cpp), in the
// starter API's handoff mode: one function, "configure", called through the SDK's adapter.
class Platform : public NivaloExecutorPlatform
{
public:
    // Durable, kept across a reset.
    NivaloJournal journal;
    int terminalWrites = 0;

    // Everything below that the clock lock covers on the device (NivaloSystemClock.cpp) is under
    // one mutex here: the reading and the sampled clock (its trust state, and through its observer
    // the executor's deadline).
    // Time passes whichever task runs, as on the device.
    void setClock(const NivaloClockReading &value)
    {
        acquire();
        clock = value;
        release();
    }
    // As the SNTP callback (NivaloSystemClock.cpp), at monotonicUs: under the lock, the sample is
    // handled completely, in arrival order (NivaloSampledClock::arrive()).
    void queueSync(int64_t utcMs, int64_t monotonicUs)
    {
        acquire();
        sampled.arrive(utcMs * 1000LL, monotonicUs);
        arrivals.push_back(monotonicUs);
        release();
    }
    // As the SNTP callback exactly: stamped with the clock's time once it holds the lock.
    void deliverSync(int64_t utcMs) { queueSyncAtNow(utcMs); }
    // A reset: RAM is gone. The new executor observes the samples (NivaloDevice, once started), and
    // the clock is synced at 12:00:00 at elapsed 0, the timeline of at().
    void resetClock()
    {
        acquire();
        sampled = NivaloSampledClock();
        sampled.observe(&Platform::sample, this);
        sampled.arrive(utc("2026-11-24T12:00:00Z") * 1000LL, MonotonicBaseUs);
        arrivals.clear();
        release();
    }
    // NivaloDevice::shutdown(): the device no longer observes the samples; a full start again.
    void detachClock()
    {
        acquire();
        sampled.forget(this);
        release();
    }
    void attachClock()
    {
        acquire();
        sampled.observe(&Platform::sample, this);
        release();
    }
    // The monotonic stamps of the samples so far.
    std::vector<int64_t> arrivalStamps()
    {
        acquire();
        const std::vector<int64_t> stamps = arrivals;
        release();
        return stamps;
    }

    // The executor's clock lock.
    void lockClock() override
    {
        log("lock");
        acquire();
    }
    void unlockClock() override
    {
        release();
        log("unlock");
        if (afterUnlock)
        {
            std::function<void()> step;
            step.swap(afterUnlock);
            step();
        }
    }
    // As nivaloReadSystemClockLocked(), with the lock held: the reading the test set, not valid
    // unless this platform's executor observes the samples and they leave the clock trusted
    // (NivaloSampledClock::readFor()).
    NivaloClockReading readClock() override
    {
        log("clock");
        NivaloClockReading now = clock;
        lastReadingUs = now.monotonicUs;
        if (duringTimeRead)
        {
            std::function<void()> step;
            step.swap(duringTimeRead);
            step();
        }
        if (!sampled.readFor(this, now.monotonicUs).valid) now.valid = false;
        return now;
    }
    // From duringTimeRead, with the lock held: time moves on by us.
    void moveOnHeld(int64_t us)
    {
        clock.monotonicUs += us;
        clock.utcUs += us;
        clock.utcMs = clock.utcUs / 1000;
    }
    // Run once: from the next readClock(), straight after it read the time (with the lock held),
    // and after the next unlockClock() (the lock released).
    std::function<void()> duringTimeRead;
    std::function<void()> afterUnlock;
    // A task had to wait for the clock lock.
    std::atomic<bool> lockContended{false};
    // The monotonic time of the last readClock().
    int64_t lastReadingUs = 0;
    NivaloExecutor *executor = NULL;
    NivaloSketchHandler handler = NULL;
    std::vector<std::string> acks;
    NivaloPreparedArguments prepared;
    NivaloInvocation invocation;
    // As NivaloDevice::_handedOffMessage: kept by the sketch's step, recorded by the service.
    char handedOffMessage[NivaloV11::MaxAckMessageBytes + 1U] = {0};

    // Platform calls in order, from either task.
    void log(const char *call)
    {
        std::lock_guard<std::mutex> guard(callLock);
        calls.push_back(call);
    }
    std::vector<std::string> takeCalls()
    {
        std::lock_guard<std::mutex> guard(callLock);
        std::vector<std::string> taken;
        taken.swap(calls);
        return taken;
    }

    bool writeJournal(const NivaloJournal &record) override
    {
        const bool claim = record.hasLast && record.phase == NIVALO_PHASE_CLAIMED;
        log(claim ? "claim" : "done");
        if (!claim) terminalWrites++;
        uint8_t blob[NivaloJournalBlobBytes];
        const size_t length = nivaloEncodeJournal(record, blob, sizeof(blob));
        V11_CHECK(length > 0U && nivaloDecodeJournal(blob, length, &journal), "journal codec round trip");
        return true;
    }
    bool writePending(const NivaloPendingRecord &) override { return false; }
    bool clearPending() override { return true; }
    bool writeFloor(uint32_t) override { return false; }
    NivaloStoreRead readPending(NivaloPendingRecord *) override { return NIVALO_STORE_MISSING; }
    NivaloStoreRead readFloor(uint32_t *) override { return NIVALO_STORE_MISSING; }

    void publishAck(const NivaloAck &ack) override
    {
        std::string text = "{" + std::to_string(ack.seq) + " " + nivaloAckStatusName(ack.result.status);
        if (ack.result.code != NIVALO_CODE_NONE) text += std::string(" ") + nivaloAckCodeName(ack.result.code);
        if (ack.deferred) text += " deferred";
        const char *message = invocation.messageFor(ack);
        if (message != NULL) text += std::string(" \"") + message + "\"";
        acks.push_back(text + "}");
    }

    // As NivaloDevice: room in the ACK queue for one more operation's ACKs.
    bool room = true;
    bool roomForResults() override { return room; }

    bool hasFunction(const char *name) override { return std::strcmp(name, "configure") == 0; }
    bool prepareFunction(const NivaloOperation &operation) override
    {
        log("prepare");
        invocation.prepare(operation.id, operation.seq, operation.issuedAtMs, operation.expiresAtMs, operation.sentAtMs,
                           1U, 1U, 0);
        return prepared.prepare(operation.arguments, operation.argumentsLength);
    }
    bool armPrepared(uint32_t token) override
    {
        log("arm");
        invocation.arm(token);
        return prepared.ready();
    }
    // As NivaloDevice::Platform::invokePrepared() handing off: the adapter, and its reply message
    // kept for recordInvocation(); the invocation is the service's.
    NivaloFunctionOutcome invokePrepared() override
    {
        log("invoke");
        V11_CHECK(prepared.ready(), "the handler runs only with prepared arguments");
        return nivaloCallSketchHandler(handler, prepared.object(), handedOffMessage);
    }
    // As NivaloDevice::Platform::recordInvocation(), on the service's task.
    void recordInvocation(NivaloFunctionOutcome outcome) override
    {
        if (handedOffMessage[0] != '\0') (void)invocation.setMessage(executor->activeToken(), handedOffMessage);
        handedOffMessage[0] = '\0';
        if (outcome != NIVALO_FUNCTION_PENDING) invocation.complete(executor->activeToken(), outcome);
    }
    void disarmPrepared() override
    {
        log("disarm");
        invocation.disarm();
    }
    void releasePrepared() override { prepared.release(); }
    NivaloRefreshOutcome refreshCatalog() override { return NIVALO_REFRESH_COMPLETE; }
    NivaloDownloadOutcome downloadImage(const NivaloOperation &, uint32_t) override { return NIVALO_DOWNLOAD_REJECTED; }
    NivaloActivationOutcome activateImage() override { return NIVALO_ACTIVATION_REJECTED; }
    bool hashRunningSlot(uint32_t, char[65]) override { return false; }
    void restart() override {}

private:
    void acquire()
    {
        if (!clockMutex.try_lock())
        {
            lockContended.store(true);
            clockMutex.lock();
        }
    }
    void release() { clockMutex.unlock(); }
    void queueSyncAtNow(int64_t utcMs)
    {
        acquire();
        sampled.arrive(utcMs * 1000LL, clock.monotonicUs);
        arrivals.push_back(clock.monotonicUs);
        release();
    }
    // As NivaloDevice::onClockSample().
    static void sample(void *context, int64_t utcUs, int64_t monotonicUs)
    {
        static_cast<Platform *>(context)->executor->onClockSample(utcUs, monotonicUs);
    }

    std::mutex clockMutex;
    NivaloClockReading clock = reading("2026-11-24T12:00:30Z", 30);
    NivaloSampledClock sampled;
    std::vector<int64_t> arrivals;
    std::mutex callLock;
    std::vector<std::string> calls;
};

// The handler timer (an esp_timer on the board) on a clock the test moves: the sketch's thread
// starts and stops it, the test's timer thread fires it.
class Timer : public NivaloHandoffTimer
{
public:
    void start(uint32_t ms) override
    {
        std::lock_guard<std::mutex> guard(lock);
        armed = true;
        dueMs = now.load() + ms;
    }
    void stop() override
    {
        std::lock_guard<std::mutex> guard(lock);
        armed = false;
    }
    uint32_t nowMs() override { return now.load(); }
    // Time moves to t: true when the timer fires on the way (once per start).
    bool advanceTo(uint32_t t)
    {
        now.store(t);
        std::lock_guard<std::mutex> guard(lock);
        if (!armed || static_cast<int32_t>(t - dueMs) < 0) return false;
        armed = false;
        return true;
    }
    bool running()
    {
        std::lock_guard<std::mutex> guard(lock);
        return armed;
    }
    void reset()
    {
        std::lock_guard<std::mutex> guard(lock);
        armed = false;
        now.store(0U);
    }
    std::atomic<uint32_t> now{0U};

private:
    std::mutex lock;
    bool armed = false;
    uint32_t dueMs = 0U;
};

// One device: the platform's durable journal survives boot(), which builds a new executor and a new
// handoff from it, as a reset does.
struct Bench
{
    Platform platform;
    Timer timer;
    std::unique_ptr<NivaloExecutor> executor;
    std::unique_ptr<NivaloHandoff> handoff;

    explicit Bench(NivaloHandler handler)
    {
        platform.handler = NivaloSketchAccess::opaque(handler);
        platform.journal = nivaloFreshJournal(DeviceId);
        boot();
    }
    void boot()
    {
        executor.reset(new NivaloExecutor(platform));
        platform.executor = executor.get();
        platform.resetClock();
        timer.reset();
        handoff.reset(new NivaloHandoff());
        handoff->attach(*executor);
        handoff->useTimer(timer);
        const NivaloJournal stored = platform.journal;
        executor->begin(DeviceId, &stored, NULL, NivaloImageIdentity());
    }
    // One pass of the Nivalo service (Nivalo.cpp): the handoff's step, then the service's own work
    // (what can block: provisioning, USB, the network; it runs whatever the handoff holds), the
    // completions the sketch queued, and the device's loop (here: a delivery).
    bool servicePass(const NivaloOperation *delivery = NULL, const std::function<void()> &work = nullptr)
    {
        handoff->service();
        if (work) work();
        NivaloHandoffCompletion completion;
        while (handoff->takeCompletion(&completion))
        {
            if (!handoff->completionApplies(completion)) continue;
            // NivaloDevice::setFunctionMessage(), then its completion mailbox and serviceCompletion().
            if (completion.message[0] != '\0') (void)platform.invocation.setMessage(executor->activeToken(), completion.message);
            platform.invocation.complete(completion.token, completion.outcome);
            (void)executor->completeFunction(completion.token, completion.outcome);
        }
        if (delivery != NULL) executor->deliver(*delivery);
        return true;
    }    // One pass of the sketch's Nivalo.loop().
    bool sketchPass() { return handoff->runOffered(); }
    std::string acks() const
    {
        std::string text;
        for (const std::string &ack : platform.acks) text += ack;
        return text;
    }
    void clearLog()
    {
        platform.acks.clear();
        (void)platform.takeCalls();
    }
};

// --- Handlers, written as a sketch writes them --------------------------------------------------

Gpio gpio;
Bench *bench = NULL;

NivaloReply setLight(NivaloArgs args)
{
    bool on;
    if (!args.getBool("on", on)) return NivaloReply::fail("Expected on to be true or false");
    gpio.write(on);
    return NivaloReply::ok(on ? "Light on" : "Light off");
}

// A timed blink: saves its token and completes later.
uint32_t blinkToken = 0U;
NivaloReply blink(NivaloArgs args)
{
    int32_t count;
    if (!args.getInt("count", count, 3) || count < 1 || count > 5) return NivaloReply::fail("count must be 1-5");
    gpio.write(true);
    blinkToken = bench->handoff->callToken();
    return NivaloReply::pending();
}

// Completes during the call, then returns PENDING: the completion waits for PENDING to be recorded,
// and the call keeps its token until it returns.
NivaloReply earlyBlink(NivaloArgs)
{
    gpio.write(true);
    const uint32_t token = bench->handoff->callToken();
    V11_CHECK(token != 0U && bench->handoff->complete(token, NIVALO_FUNCTION_SUCCEEDED, "Blink finished"),
              "an early completion was refused");
    V11_CHECK(bench->handoff->callToken() == token, "functionToken() changed inside the handler call");
    V11_CHECK(!bench->handoff->complete(token, NIVALO_FUNCTION_FAILED, NULL), "a second completion was taken");
    return NivaloReply::pending();
}

// Completes during the call, then returns a result: the completion is dropped.
NivaloReply speculative(NivaloArgs)
{
    gpio.write(true);
    V11_CHECK(bench->handoff->complete(bench->handoff->callToken(), NIVALO_FUNCTION_FAILED, "never sent"),
              "a completion during the call was refused");
    return NivaloReply::ok("Light on");
}

// The service runs a pass while this handler runs, as the service's task does, with the clock moved
// past the deadline and a duplicate delivery: the duplicate is answered running, and nothing
// withdraws the invocation the sketch holds.
NivaloReply racedLight(NivaloArgs)
{
    bench->platform.setClock(reading("2026-11-24T12:05:01Z", 331));
    const NivaloOperation duplicate = command(43U, "{\"on\":true}");
    V11_CHECK(bench->servicePass(&duplicate) && bench->platform.acks.back() == "{43 running}" &&
                  bench->platform.journal.phase == NIVALO_PHASE_CLAIMED,
              "the service withdrew or finished the invocation the sketch holds");
    gpio.write(true);
    return NivaloReply::ok("Light on");
}

// Hangs, as far as anything else can tell: its output stays on until the test lets it return.
std::atomic<bool> holdingLight{false};
std::atomic<bool> releaseLight{false};
NivaloReply heldLight(NivaloArgs)
{
    gpio.write(true);
    holdingLight.store(true);
    while (!releaseLight.load()) std::this_thread::yield();
    return NivaloReply::ok("Light on");
}

// Fires the handler timer's callback at each of timerCalls (the timer's clock, ms) while it runs.
std::vector<uint32_t> timerCalls;
std::vector<bool> overdueSeen;
// How often the trial's check ran (runGuarded()).
int checksRun = 0;
NivaloReply timedLight(NivaloArgs)
{
    gpio.write(true);
    for (uint32_t at : timerCalls)
    {
        bench->timer.now.store(at);
        overdueSeen.push_back(bench->handoff->handlerOverdue());
    }
    return NivaloReply::ok("Light on");
}

// Counts its calls per command sequence (the two-thread case).
std::vector<int> *handledCounts = NULL;
NivaloReply countCall(NivaloArgs args)
{
    int32_t seq = 0;
    if (!args.getInt("seq", seq)) return NivaloReply::fail();
    (*handledCounts)[(size_t)seq]++;
    return NivaloReply::ok();
}

void reset(NivaloHandler handler, std::unique_ptr<Bench> &holder)
{
    gpio = Gpio();
    blinkToken = 0U;
    holder.reset(new Bench(handler));
    bench = holder.get();
}

// --- The final check runs in the handoff, immediately before the handler -------------------------

int finalCheckInHandoff()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;

    context() = "the service claims and offers; the sketch's pass reads the clock under the lock, then calls the "
                "handler";
    reset(setLight, holder);
    const NivaloOperation on = command(43U, "{\"on\":true}");
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}" && bench->executor->offeredToken() != 0U && gpio.writes == 0,
              bench->acks());
    bench->clearLog();
    V11_CHECK(bench->sketchPass(), "the offer was not taken");
    const std::vector<std::string> calls = bench->platform.takeCalls();
    V11_CHECK(calls == std::vector<std::string>({"lock", "clock", "unlock", "invoke"}),
              "the sketch's pass did more than the locked reading and the handler call");
    V11_CHECK(gpio.writes == 1 && gpio.level && bench->acks().empty(), "the handler did not run once, or the sketch ACKed");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 succeeded \"Light on\"}" && bench->platform.journal.phase == NIVALO_PHASE_DONE,
              bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 1, "the invocation ran twice");
    checked++;

    context() = "a sample that arrives after the offer has shortened the deadline before the handler's check";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    // The reading itself still says 12:00:31, but a trusted synchronisation says the deadline passed.
    bench->platform.setClock(reading("2026-11-24T12:00:31Z", 31));
    bench->platform.queueSync(utc("2026-11-24T12:05:30Z"), MonotonicBaseUs + 31000000LL);
    bench->clearLog();
    V11_CHECK(bench->sketchPass() && gpio.writes == 0, "the handler ran past the deadline a synchronisation set");
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 failed expired}", bench->acks());
    checked++;
    return checked;
}

// --- An expired or untrusted clock never calls the handler ---------------------------------------

int clockRefusals()
{
    struct Case
    {
        const char *name;
        NivaloClockReading clock;
        const char *acks;
    };
    const Case cases[] = {
        {"UTC reached expiresAt after the offer", reading("2026-11-24T12:05:00Z", 300), "{43 failed expired}"},
        {"the monotonic deadline passed after the offer", reading("2026-11-24T12:00:30Z", 301), "{43 failed expired}"},
        {"the clock became untrusted after the offer", reading("2026-11-24T12:00:31Z", 31, false),
         "{43 failed clock_unsynced deferred}"},
    };
    int checked = 0;
    std::unique_ptr<Bench> holder;
    for (const Case &c : cases)
    {
        context() = c.name;
        reset(setLight, holder);
        const NivaloOperation on = command(43U, "{\"on\":true}");
        V11_CHECK(bench->servicePass(&on), "service pass refused");
        bench->platform.setClock(c.clock);
        bench->clearLog();
        V11_CHECK(bench->sketchPass(), "the offer was not taken");
        const std::vector<std::string> calls = bench->platform.takeCalls();
        V11_CHECK(gpio.writes == 0 && calls == std::vector<std::string>({"lock", "clock", "unlock"}), "the handler ran");
        V11_CHECK(bench->servicePass() && bench->acks() == c.acks, bench->acks());
        V11_CHECK(!bench->sketchPass() && gpio.writes == 0, "the refused invocation ran later");
        checked++;
    }
    return checked;
}

// --- A duplicate, a replay, a stale completion or a reset never applies an effect twice ----------

int noEffectTwice()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;
    const NivaloOperation on = command(43U, "{\"on\":true}");

    context() = "a duplicate while offered is running; after the result, the journal's";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->servicePass(&on) && bench->acks() == "{43 accepted}{43 running}", bench->acks());
    V11_CHECK(bench->sketchPass() && gpio.writes == 1, "the handler did not run");
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 running}{43 succeeded \"Light on\"}{43 succeeded \"Light on\"}",
              bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 1 && bench->platform.terminalWrites == 1, "applied twice");
    checked++;

    context() = "a duplicate while pending is running, and never runs the handler";
    reset(blink, holder);
    const NivaloOperation pending = command(43U, "{\"count\":2}");
    V11_CHECK(bench->servicePass(&pending) && bench->sketchPass() && bench->servicePass(), "43 did not run");
    V11_CHECK(bench->servicePass(&pending) && bench->acks() == "{43 accepted}{43 running}", bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 1, "the duplicate ran the handler");
    checked++;

    context() = "a replay of an older sequence";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on) && bench->sketchPass() && bench->servicePass(), "43 did not run");
    const NivaloOperation next = command(44U, "{\"on\":false}");
    V11_CHECK(bench->servicePass(&next) && bench->sketchPass() && bench->servicePass(), "44 did not run");
    bench->clearLog();
    V11_CHECK(bench->servicePass(&on) && bench->acks() == "{43 indeterminate replay_suppressed}", bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 2, "the replay ran");
    checked++;

    context() = "a reset after the handler ran, before the service recorded its result";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on) && bench->sketchPass() && gpio.writes == 1, "the handler did not run");
    V11_CHECK(bench->platform.journal.phase == NIVALO_PHASE_CLAIMED, "recorded before the service's pass");
    bench->boot();
    bench->clearLog();
    V11_CHECK(bench->servicePass(&on) && bench->acks() == "{43 indeterminate execution_unknown}", bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 1, "the invocation ran again after the reset");
    checked++;

    context() = "a reset while offered: the handler never runs";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    bench->boot();
    bench->clearLog();
    V11_CHECK(bench->servicePass(&on) && bench->acks() == "{43 indeterminate execution_unknown}", bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 0, "the offer survived the reset");
    checked++;

    context() = "a pending invocation completes once; a stale token completes nothing";
    reset(blink, holder);
    const NivaloOperation first = command(43U, "{\"count\":2}");
    V11_CHECK(bench->servicePass(&first) && bench->sketchPass() && bench->servicePass(), "43 did not run");
    const uint32_t firstToken = blinkToken;
    V11_CHECK(firstToken != 0U && bench->executor->busy() && bench->acks() == "{43 accepted}", bench->acks());
    V11_CHECK(bench->handoff->callToken() == 0U, "functionToken() outside the handler call");
    V11_CHECK(bench->handoff->complete(firstToken, NIVALO_FUNCTION_SUCCEEDED, "Blink finished"), "completion refused");
    V11_CHECK(!bench->handoff->complete(firstToken, NIVALO_FUNCTION_FAILED, NULL), "a repeated completion was taken");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 succeeded \"Blink finished\"}" && !bench->executor->busy(), bench->acks());
    const NivaloOperation second = command(44U, "{}");
    V11_CHECK(bench->servicePass(&second) && bench->sketchPass() && bench->servicePass(), "44 did not run");
    const uint32_t secondToken = blinkToken;
    V11_CHECK(!bench->handoff->complete(firstToken, NIVALO_FUNCTION_FAILED, "43's"), "43's token completed 44");
    V11_CHECK(!bench->executor->completeFunction(firstToken, NIVALO_FUNCTION_FAILED), "the executor took 43's token");
    V11_CHECK(bench->servicePass() && bench->platform.journal.seq == 44U &&
                  bench->platform.journal.phase == NIVALO_PHASE_CLAIMED,
              "44 was finished by a stale completion");
    V11_CHECK(bench->handoff->complete(secondToken, NIVALO_FUNCTION_UNKNOWN, "Stopped early"), "completion refused");
    bench->clearLog();
    V11_CHECK(bench->servicePass() && bench->acks() == "{44 indeterminate execution_unknown \"Stopped early\"}",
              bench->acks());
    V11_CHECK(gpio.writes == 2 && bench->platform.terminalWrites == 2, "an invocation was applied twice");
    checked++;

    context() = "an early completion waits until PENDING is recorded";
    reset(earlyBlink, holder);
    V11_CHECK(bench->servicePass(&on) && bench->sketchPass(), "the handler did not run");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 succeeded \"Blink finished\"}" && bench->platform.terminalWrites == 1,
              bench->acks());
    checked++;

    context() = "a completion made by a handler that then returns a result is dropped";
    reset(speculative, holder);
    V11_CHECK(bench->servicePass(&on) && bench->sketchPass() && bench->servicePass(), "the handler did not run");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}" && bench->platform.terminalWrites == 1,
              bench->acks());
    checked++;

    context() = "nothing completes an offer whose handler has not run";
    reset(blink, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    const uint32_t offered = bench->executor->offeredToken();
    V11_CHECK(!bench->handoff->complete(offered, NIVALO_FUNCTION_SUCCEEDED, NULL), "the sketch completed an offer");
    V11_CHECK(!bench->executor->completeFunction(offered, NIVALO_FUNCTION_SUCCEEDED), "the executor completed an offer");
    V11_CHECK(bench->platform.journal.phase == NIVALO_PHASE_CLAIMED && gpio.writes == 0, "the offer was finished");
    checked++;
    return checked;
}

// --- An offer that expires before the sketch takes it is withdrawn atomically ------------------

int withdrawal()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;
    const NivaloOperation on = command(43U, "{\"on\":true}");

    context() = "the deadline passes before the sketch takes it: withdrawn, never run";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    bench->platform.setClock(reading("2026-11-24T12:05:01Z", 331));
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 failed expired}", bench->acks());
    V11_CHECK(bench->executor->offeredToken() == 0U && !bench->sketchPass() && gpio.writes == 0, "the withdrawn offer ran");
    checked++;

    context() = "the sketch takes it first: the service goes on, and can neither time it out nor deliver it again";
    reset(racedLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->sketchPass() && gpio.writes == 1, "the handler did not run");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 running}{43 succeeded \"Light on\"}" &&
                  bench->platform.terminalWrites == 1,
              bench->acks());
    checked++;

    context() = "a take that lands between the service's check and its withdrawal wins, and its result stands";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    bench->platform.setClock(reading("2026-11-24T12:00:40Z", 40, false));
    bool tookInBetween = false;
    // The service's reading finds the clock untrusted. Once its check has released the lock and
    // before its compare-and-swap, a trusted synchronisation makes it valid again and the sketch
    // takes the offer, reads a valid clock and runs the handler.
    bench->platform.afterUnlock = [&tookInBetween]() {
        bench->platform.setClock(reading("2026-11-24T12:00:41Z", 41));
        tookInBetween = bench->sketchPass();
    };
    V11_CHECK(bench->servicePass() && tookInBetween && gpio.writes == 1, "the sketch's take did not land in between");
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}" &&
                  bench->platform.terminalWrites == 1,
              "the sketch's result did not stand: " << bench->acks());
    checked++;

    context() = "an offer outstanding longer than the MQTT keepalive: MQTT and USB serviced every pass";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    int mqttPasses = 0, usbAnswers = 0;
    const std::function<void()> work = [&mqttPasses, &usbAnswers]() {
        mqttPasses++;
        usbAnswers++;
    };
    // One pass a second for 95 s (keepalive 60 s, so the broker would drop a silent device at 90 s),
    // well inside the command's deadline.
    for (int64_t second = 31; second <= 125; second++)
    {
        bench->platform.setClock(at(second));
        V11_CHECK(bench->servicePass(NULL, work), "service pass refused");
    }
    V11_CHECK(mqttPasses == 95 && usbAnswers == 95, mqttPasses << " MQTT passes, " << usbAnswers << " USB answers");
    V11_CHECK(bench->executor->offeredToken() != 0U && gpio.writes == 0 && bench->acks() == "{43 accepted}",
              "the offer did not wait: " << bench->acks());
    V11_CHECK(bench->sketchPass() && gpio.writes == 1, "the waiting offer could not be taken");
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}", bench->acks());
    checked++;

    context() = "the sketch takes the offer while the service is inside its blocking work";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    bool tookDuringWork = false;
    const std::function<void()> blocking = [&tookDuringWork]() { tookDuringWork = bench->sketchPass(); };
    V11_CHECK(bench->servicePass(NULL, blocking) && tookDuringWork && gpio.writes == 1,
              "the offer was not takeable during the service's work");
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}", bench->acks());
    checked++;

    context() = "two threads: a pickup and a withdrawal, forced";
    {
        reset(setLight, holder);
        std::vector<int> handled(4U, 0);
        handledCounts = &handled;
        bench->platform.handler = NivaloSketchAccess::opaque(countCall);
        // One state, each value written by one side only: the coordinator asks (1 take until taken,
        // 3 try 1000 times, 5 stop), the sketch answers (2 taken, 4 tried).
        enum { Idle, TakeRequested, Taken, TriesRequested, Tried, Stop };
        std::atomic<int> state{Idle};
        std::atomic<bool> tookAny{false};
        std::thread sketch([&]() {
            for (;;)
            {
                const int current = state.load();
                if (current == TakeRequested)
                {
                    if (bench->sketchPass()) state.store(Taken);
                }
                else if (current == TriesRequested)
                {
                    bool took = false;
                    for (int attempt = 0; attempt < 1000; attempt++) took = bench->sketchPass() || took;
                    tookAny.store(took);
                    state.store(Tried);
                }
                else if (current == Stop)
                {
                    return;
                }
                std::this_thread::yield();
            }
        });
        // The pickup: the service offers and goes on with its passes while the sketch takes it.
        const NivaloOperation first = command(1U, "{\"seq\":1}");
        V11_CHECK(bench->servicePass(&first), "the offering pass did not run");
        state.store(TakeRequested);
        while (state.load() != Taken) (void)bench->servicePass();
        while (bench->executor->busy()) (void)bench->servicePass();
        V11_CHECK(handled[1] == 1 && bench->acks() == "{1 accepted}{1 succeeded}", bench->acks());
        // The withdrawal: the sketch waits until the deadline has passed and the service withdrew the
        // offer; then it tries, and takes nothing.
        bench->clearLog();
        const NivaloOperation second = command(2U, "{\"seq\":2}");
        V11_CHECK(bench->servicePass(&second), "the offering pass did not run");
        bench->platform.setClock(reading("2026-11-24T12:05:00Z", 300));
        V11_CHECK(bench->servicePass() && bench->acks() == "{2 accepted}{2 failed expired}", bench->acks());
        state.store(TriesRequested);
        while (state.load() != Tried) std::this_thread::yield();
        state.store(Stop);
        sketch.join();
        V11_CHECK(!tookAny.load() && handled[2] == 0, "the withdrawn offer was taken");
        checked++;
    }

    context() = "two threads: a take racing a withdrawal at the deadline, exactly one wins";
    {
        reset(setLight, holder);
        static const uint32_t Rounds = 2000U;
        std::vector<int> handled(Rounds + 1U, 0);
        handledCounts = &handled;
        bench->platform.handler = NivaloSketchAccess::opaque(countCall);
        enum { Wait, Race, StopRequested, Stopped, Quit };
        std::atomic<int> phase{Wait};
        std::atomic<bool> took{false};
        std::thread sketch([&]() {
            for (;;)
            {
                const int current = phase.load();
                if (current == Race)
                {
                    if (!took.load() && bench->sketchPass()) took.store(true);
                }
                else if (current == StopRequested)
                {
                    phase.store(Stopped);
                }
                else if (current == Quit)
                {
                    return;
                }
                std::this_thread::yield();
            }
        });
        int takes = 0, withdrawals = 0;
        for (uint32_t round = 1U; round <= Rounds; round++)
        {
            bench->clearLog();
            took.store(false);
            bench->platform.setClock(at(30));
            const NivaloOperation operation = command(round, "{\"seq\":" + std::to_string(round) + "}");
            V11_CHECK(bench->servicePass(&operation) && bench->executor->offeredToken() != 0U, "not offered");
            phase.store(Race);
            // The deadline passes while the sketch may be taking it; the service's next pass tries
            // to withdraw it.
            bench->platform.setClock(at(300));
            (void)bench->servicePass();
            while (bench->executor->busy()) (void)bench->servicePass();
            phase.store(StopRequested);
            while (phase.load() != Stopped) std::this_thread::yield();
            phase.store(Wait);
            const std::string acks = bench->acks();
            const bool succeeded = acks.find(" succeeded") != std::string::npos;
            const bool failed = acks.find(" failed ") != std::string::npos;
            V11_CHECK(succeeded != failed && handled[round] == (succeeded ? 1 : 0),
                      "round " << round << ": " << acks << ", ran " << handled[round]);
            V11_CHECK(took.load() || acks.find("failed expired") != std::string::npos,
                      "round " << round << ": neither taken nor withdrawn: " << acks);
            if (took.load()) takes++;
            else withdrawals++;
        }
        phase.store(Quit);
        sketch.join();
        std::printf("take or withdrawal at the deadline: %d taken, %d withdrawn\n", takes, withdrawals);
        checked++;
    }

    context() = "two threads, free-running: every command has one result, and ran exactly when it succeeded";
    reset(setLight, holder);
    static const uint32_t Invocations = 3000U;
    std::vector<int> handled(Invocations + 1U, 0);
    std::atomic<bool> done{false};
    handledCounts = &handled;
    bench->platform.handler = NivaloSketchAccess::opaque(countCall);
    std::thread sketch([&]() {
        while (!done.load()) (void)bench->sketchPass();
    });
    uint32_t seq = 0U;
    unsigned waits = 0U;
    for (;;)
    {
        (void)bench->servicePass();
        if (bench->executor->offeredToken() != 0U || bench->executor->busy())
        {
            // Time passes while an offer waits: now and then its deadline passes before the sketch
            // takes it, or while the sketch takes its reading.
            if (bench->executor->offeredToken() != 0U && ++waits % 3U == 0U) bench->platform.setClock(at(300));
            // Synchronisations that shorten the deadline a little more each time, folded by
            // whichever task takes the clock lock first.
            if (bench->executor->offeredToken() != 0U)
                bench->platform.queueSync(utc("2026-11-24T12:00:31Z") + (int64_t)(waits % 1000U),
                                          MonotonicBaseUs + 30000000LL);
            std::this_thread::yield();
            continue;
        }
        if (seq == Invocations) break;
        seq++;
        bench->platform.setClock(at(30));
        const NivaloOperation next = command(seq, "{\"seq\":" + std::to_string(seq) + "}");
        (void)bench->servicePass(&next);
    }
    done.store(true);
    sketch.join();
    int ran = 0, refused = 0;
    std::vector<int> terminal(Invocations + 1U, 0);
    for (const std::string &ack : bench->platform.acks)
    {
        unsigned long ackSeq = 0UL;
        char status[32] = {0};
        if (std::sscanf(ack.c_str(), "{%lu %31[a-z_]", &ackSeq, status) != 2 || ackSeq > Invocations) continue;
        const std::string text(status);
        if (text == "succeeded")
        {
            terminal[ackSeq]++;
            V11_CHECK(handled[ackSeq] == 1, "seq " << ackSeq << " succeeded but ran " << handled[ackSeq] << " times");
            ran++;
        }
        else if (text == "failed")
        {
            terminal[ackSeq]++;
            V11_CHECK(handled[ackSeq] == 0, "seq " << ackSeq << " failed but ran");
            refused++;
        }
    }
    for (uint32_t i = 1U; i <= Invocations; i++)
        V11_CHECK(terminal[i] == 1 && handled[i] <= 1, "seq " << i << ": " << terminal[i] << " results, ran " << handled[i]);
    std::printf("two threads: %d run, %d withdrawn or refused\n", ran, refused);
    checked++;
    return checked;
}
// --- A handler that does not return restarts the board after its budget -----------------------

int handlerBudget()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;
    const NivaloOperation on = command(43U, "{\"on\":true}");

    context() = "the timer fires at 30 s while the service is blocked in a 45 s pass";
    {
        reset(heldLight, holder);
        holdingLight.store(false);
        releaseLight.store(false);
        V11_CHECK(bench->servicePass(&on), "service pass refused");
        std::thread sketch([]() { (void)bench->sketchPass(); });
        while (!holdingLight.load()) std::this_thread::yield();
        // The service's next pass blocks in its own work (a connect takes about 45 s), so nothing
        // it does could notice the handler.
        std::atomic<bool> inWork{false}, workDone{false}, passReturned{false};
        std::thread service([&]() {
            (void)bench->servicePass(NULL, [&]() {
                inWork.store(true);
                while (!workDone.load()) std::this_thread::yield();
            });
            passReturned.store(true);
        });
        while (!inWork.load()) std::this_thread::yield();
        // The esp_timer task: time moves a second at a time to 45 s.
        uint32_t restartAtMs = 0U;
        bool serviceBlockedThen = false, handlerHeldThen = false;
        for (uint32_t t = 1000U; t <= 45000U; t += 1000U)
        {
            if (bench->timer.advanceTo(t) && bench->handoff->handlerOverdue() && restartAtMs == 0U)
            {
                restartAtMs = t;
                serviceBlockedThen = !passReturned.load();
                handlerHeldThen = !releaseLight.load();
            }
        }
        V11_CHECK(restartAtMs == 30000U && serviceBlockedThen && handlerHeldThen,
                  "no restart at 30 s during the blocked pass (restart at " << restartAtMs << " ms)");
        V11_CHECK(!bench->handoff->handlerOverdue(), "overdue twice");
        workDone.store(true);
        service.join();
        releaseLight.store(true);
        sketch.join();
        checked++;
    }

    context() = "pending() stops the timer: no restart while the invocation stays open";
    reset(blink, holder);
    const NivaloOperation pending = command(43U, "{\"count\":2}");
    V11_CHECK(bench->servicePass(&pending) && bench->sketchPass() && gpio.writes == 1, "the handler did not run");
    V11_CHECK(!bench->timer.running(), "the timer still runs after the handler returned pending()");
    bool fired = false;
    for (uint32_t t = 1000U; t <= 45000U; t += 1000U) fired = bench->timer.advanceTo(t) || fired;
    V11_CHECK(!fired && !bench->handoff->handlerOverdue(), "a pending invocation was overdue");
    V11_CHECK(bench->servicePass() && bench->executor->busy() && bench->acks() == "{43 accepted}", bench->acks());
    checked++;

    context() = "each invocation is timed from its own take; a late callback of an earlier start does nothing";
    reset(timedLight, holder);
    overdueSeen.clear();
    // 43 taken at 0 s and done before its budget: the timer stops, and a callback at 30 s finds
    // nothing.
    timerCalls = {29999U};
    V11_CHECK(bench->servicePass(&on) && bench->sketchPass() && bench->servicePass(), "43 did not run");
    V11_CHECK(overdueSeen == std::vector<bool>({false}), "43 overdue within its budget");
    bench->timer.now.store(30000U);
    V11_CHECK(!bench->timer.running() && !bench->handoff->handlerOverdue(), "overdue after the handler returned");
    // 44 taken at 31 s: a callback of 43's start run late (at 32 s) finds 44 within its budget, and
    // 44 is overdue exactly 30 s after its own take.
    overdueSeen.clear();
    timerCalls = {32000U, 60999U, 61000U};
    bench->timer.now.store(31000U);
    const NivaloOperation next = command(44U, "{\"on\":true}");
    V11_CHECK(bench->servicePass(&next) && bench->sketchPass(), "44 did not run");
    V11_CHECK(overdueSeen == std::vector<bool>({false, false, true}), "44 was not timed from its own take");
    checked++;
    return checked;
}

// --- The clock, its queue and the deadline under one lock ---------------------------------------

int clockUnderOneLock()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;
    const NivaloOperation on = command(43U, "{\"on\":true}");

    context() = "a synchronisation made while the check reads the time is stamped after that reading";
    {
        reset(setLight, holder);
        V11_CHECK(bench->servicePass(&on), "service pass refused");
        bench->platform.lockContended.store(false);
        std::atomic<bool> delivered{false};
        std::thread sntp;
        // Straight after the sketch's check has read the time, the SNTP callback reports that the
        // command expired. It must wait for the lock, so its stamp comes after the reading.
        bench->platform.duringTimeRead = [&]() {
            sntp = std::thread([&]() {
                bench->platform.deliverSync(utc("2026-11-24T12:05:30Z"));
                delivered.store(true);
            });
            while (!bench->platform.lockContended.load() && !delivered.load()) std::this_thread::yield();
            bench->platform.moveOnHeld(1000);
        };
        V11_CHECK(bench->sketchPass(), "the offer was not taken");
        sntp.join();
        const int64_t readingUs = bench->platform.lastReadingUs;
        const std::vector<int64_t> stamps = bench->platform.arrivalStamps();
        V11_CHECK(stamps.size() == 1U && stamps[0] > readingUs,
                  "a sample stamped at or before the check's reading was left out of its deadline");
        V11_CHECK(gpio.writes == 1 && bench->servicePass() && bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}",
                  bench->acks());
        checked++;
    }

    context() = "samples are judged in arrival order, none dropped: a backward step after a sample past the deadline "
                "keeps the clock untrusted (the reviewer's sequence, expiry 12:05:20)";
    {
        reset(setLight, holder);
        const NivaloOperation later = command(43U, "{\"on\":true}", "2026-11-24T12:05:20Z");
        V11_CHECK(bench->servicePass(&later), "service pass refused");
        // 12:05:10 (trusted, the deadline 10 s away), four at 12:00:31 (a step back of almost five
        // minutes), then 12:00:32: in order, the clock stays untrusted until UTC reaches 12:05:10 again.
        bench->platform.queueSync(utc("2026-11-24T12:05:10Z"), MonotonicBaseUs + 31000000LL);
        for (int i = 0; i < 4; i++) bench->platform.queueSync(utc("2026-11-24T12:00:31Z"), MonotonicBaseUs + 31000000LL);
        bench->platform.queueSync(utc("2026-11-24T12:00:32Z"), MonotonicBaseUs + 32000000LL);
        bench->platform.setClock(at(33));
        V11_CHECK(bench->sketchPass() && gpio.writes == 0, "the handler ran on an untrusted clock");
        V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 failed clock_unsynced deferred}",
                  bench->acks());
        // The next command is refused at its claim, until a sample reaches 12:05:10 again.
        bench->clearLog();
        const NivaloOperation next = command(44U, "{\"on\":true}", "2026-11-24T12:10:00Z");
        V11_CHECK(bench->servicePass(&next) && bench->acks() == "{44 failed clock_unsynced deferred}", bench->acks());
        bench->clearLog();
        bench->platform.queueSync(utc("2026-11-24T12:05:12Z"), MonotonicBaseUs + 34000000LL);
        bench->platform.setClock(reading("2026-11-24T12:05:13Z", 35));
        const NivaloOperation third = command(45U, "{\"on\":true}", "2026-11-24T12:10:00Z");
        V11_CHECK(bench->servicePass(&third) && bench->sketchPass() && gpio.writes == 1 && bench->servicePass() &&
                      bench->acks() == "{45 accepted}{45 succeeded \"Light on\"}",
                  bench->acks());
        checked++;
    }

    context() = "a sample that puts UTC past expiresAt shortens the deadline as it arrives";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    bench->platform.queueSync(utc("2026-11-24T12:05:10Z"), MonotonicBaseUs + 31000000LL);
    bench->platform.setClock(reading("2026-11-24T12:05:11Z", 32));
    V11_CHECK(bench->sketchPass() && gpio.writes == 0, "the expired command ran");
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 failed expired}", bench->acks());
    checked++;
    context() = "deadlines are microseconds from the anchor: a 1 ms backward step does not revive a command (claim "
                "999 us after the sync, expiry 10 ms after it; the reviewer's numbers)";
    {
        NivaloClock clock;
        const int64_t syncUs = MonotonicBaseUs;
        const int64_t syncUtcMs = utc("2026-11-24T12:00:00Z");
        V11_CHECK(clock.onSync(syncUtcMs, syncUs), "the first synchronisation was not trusted");
        NivaloDeadline deadline;
        deadline.start(syncUtcMs + 10, clock.read(syncUs + 999));
        V11_CHECK(deadline.deadlineUs() == syncUs + 10000,
                  "deadline " << deadline.deadlineUs() - syncUs << " us after the sync, not 10000");
        // A trusted step 1 ms back, at 10,025 us.
        const int64_t stepUs = syncUs + 10025;
        const int64_t stepUtcUs = syncUtcMs * 1000LL + 10025 - 1000;
        V11_CHECK(clock.onSyncUs(stepUtcUs, stepUs), "the 1 ms step was not trusted");
        deadline.observe(stepUtcUs, stepUs);
        bool invalid = false;
        V11_CHECK(!deadline.permits(clock.read(syncUs + 10500), &invalid) && !invalid,
                  "permitted at 10,500 us, after UTC had reached expiry");
        checked++;
    }
    context() = "an early completion arriving between the service's step and its drain stays queued";
    reset(earlyBlink, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    // The sketch takes the offer during the service's work, after its handoff step: the handler
    // completes early and returns PENDING before the service drains completions in the same pass.
    const std::function<void()> takeNow = []() { V11_CHECK(bench->sketchPass(), "the offer was not taken"); };
    V11_CHECK(bench->servicePass(NULL, takeNow) && bench->executor->offeredToken() != 0U, "not taken mid-pass");
    V11_CHECK(bench->platform.journal.phase == NIVALO_PHASE_CLAIMED, "finished before PENDING was recorded");
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 succeeded \"Blink finished\"}" &&
                  !bench->executor->busy() && bench->platform.terminalWrites == 1,
              "the early completion was lost: " << bench->acks());
    checked++;
    return checked;
}
// --- The device's identity never changes under an invocation it handed to the sketch -----------

int identityChange()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;
    const NivaloOperation on = command(43U, "{\"on\":true}");

    context() = "an identity change withdraws an offer first: it fails without running, and the sketch never takes it";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->handoff->readyForIdentityChange(), "not ready with an offer that can be withdrawn");
    V11_CHECK(bench->acks() == "{43 accepted}{43 failed handler_failed}" &&
                  bench->platform.journal.phase == NIVALO_PHASE_DONE,
              bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 0, "the sketch took an offer of the previous identity");
    checked++;

    context() = "an identity change waits while a handler runs, and goes ahead once its result is recorded";
    {
        reset(heldLight, holder);
        holdingLight.store(false);
        releaseLight.store(false);
        V11_CHECK(bench->servicePass(&on), "service pass refused");
        std::thread sketch([]() { (void)bench->sketchPass(); });
        while (!holdingLight.load()) std::this_thread::yield();
        const bool readyWhileRunning = bench->handoff->readyForIdentityChange();
        releaseLight.store(true);
        sketch.join();
        V11_CHECK(!readyWhileRunning, "ready while a handler runs");
        V11_CHECK(bench->handoff->readyForIdentityChange() &&
                      bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}",
                  "not ready once the handler returned: " << bench->acks());
        checked++;
    }

    context() = "an identity change with nothing offered goes ahead";
    reset(setLight, holder);
    V11_CHECK(bench->handoff->readyForIdentityChange() && bench->acks().empty(), bench->acks());
    checked++;
    return checked;
}
// --- Results are never pushed out, and samples never reach a device that is gone -----------------

// An owner of the clock's observer, as NivaloDevice: the samples it was given, by address only.
std::vector<const void *> sampledOwners;
struct ClockOwner
{
    static void sample(void *context, int64_t, int64_t) { sampledOwners.push_back(context); }
};

int resultsAndObservers()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;

    context() = "a command is not consumed while there is no room for its ACKs; a repeat is still answered";
    reset(setLight, holder);
    const NivaloOperation on = command(43U, "{\"on\":true}");
    V11_CHECK(bench->servicePass(&on) && bench->sketchPass() && bench->servicePass(), "43 did not run");
    bench->clearLog();
    bench->platform.room = false;
    const NivaloOperation next = command(44U, "{\"on\":false}");
    V11_CHECK(bench->servicePass(&next) && bench->acks().empty() && bench->platform.journal.highWater == 43U &&
                  bench->executor->offeredToken() == 0U,
              "44 was consumed without room for its ACKs: " << bench->acks());
    V11_CHECK(bench->servicePass(&on) && bench->acks() == "{43 succeeded \"Light on\"}", "the repeat: " << bench->acks());
    bench->clearLog();
    bench->platform.room = true;
    V11_CHECK(bench->servicePass(&next) && bench->sketchPass() && bench->servicePass() &&
                  bench->acks() == "{44 accepted}{44 succeeded \"Light off\"}",
              bench->acks());
    checked++;

    context() = "after shutdown, a command is refused until a full start (a sample past expiry and a 1.2 s step "
                "back meanwhile; the reviewer's sequence)";
    reset(setLight, holder);
    {
        const NivaloOperation first = command(43U, "{\"on\":true}");
        V11_CHECK(bench->servicePass(&first), "service pass refused");
        // NivaloDevice::shutdown(): the device stops observing the samples, so these never reach
        // its deadline; the reading alone would find the clock trusted and the deadline 300 s away.
        bench->platform.detachClock();
        bench->platform.queueSync(utc("2026-11-24T12:05:10Z"), MonotonicBaseUs + 31000000LL);
        bench->platform.queueSync(utc("2026-11-24T12:05:10Z") - 1200, MonotonicBaseUs + 31000000LL);
        bench->platform.setClock(at(32));
        V11_CHECK(bench->sketchPass() && gpio.writes == 0, "the handler ran with the samples unobserved");
        V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 failed clock_unsynced deferred}",
                  bench->acks());
        bench->clearLog();
        const NivaloOperation second = command(44U, "{\"on\":true}");
        V11_CHECK(bench->servicePass(&second) && bench->acks() == "{44 failed clock_unsynced deferred}",
                  "a command was claimed after shutdown: " << bench->acks());
        // A full start observes the samples again.
        bench->platform.attachClock();
        bench->clearLog();
        bench->platform.setClock(reading("2026-11-24T12:05:12Z", 33));
        const NivaloOperation third = command(45U, "{\"on\":true}", "2026-11-24T12:10:00Z");
        V11_CHECK(bench->servicePass(&third) && bench->sketchPass() && gpio.writes == 1 && bench->servicePass() &&
                      bench->acks() == "{45 accepted}{45 succeeded \"Light on\"}",
                  bench->acks());
        checked++;
    }

    context() = "the last free ACK slot is kept for the active command's result (four queued, then accepted, a "
                "redelivery's running and the result)";
    {
        NivaloAckQueue queue;
        NivaloAck ack;
        std::snprintf(ack.id, sizeof(ack.id), "%s", commandId(40U).c_str());
        for (uint32_t seq = 40U; seq < 44U; seq++)
        {
            ack.seq = seq;
            std::snprintf(ack.id, sizeof(ack.id), "%s", commandId(seq).c_str());
            ack.result = nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_CLOCK_UNSYNCED);
            V11_CHECK(queue.keep(ack, NULL, NULL, 0U, false), "result " << seq << " was not queued");
        }
        V11_CHECK(queue.roomForOperation(), "no room for one more operation with four queued");
        ack.seq = 44U;
        std::snprintf(ack.id, sizeof(ack.id), "%s", commandId(44U).c_str());
        ack.result = nivaloResult(NIVALO_ACK_ACCEPTED);
        V11_CHECK(queue.keep(ack, NULL, NULL, 0U, true) && queue.count() == 5U, "accepted was not queued");
        ack.result = nivaloResult(NIVALO_ACK_RUNNING);
        V11_CHECK(!queue.keep(ack, NULL, NULL, 0U, true) && queue.count() == 5U,
                  "a redelivery's running took the slot kept for the result");
        ack.result = nivaloResult(NIVALO_ACK_SUCCEEDED);
        V11_CHECK(queue.keep(ack, "Light on", NULL, 0U, false) && queue.count() == 6U, "the result was dropped");
        V11_CHECK(queue.keep(ack, "Light on", NULL, 0U, false) && queue.count() == 6U, "the result was queued twice");
        ack.seq = 45U;
        V11_CHECK(!queue.keep(ack, NULL, NULL, 0U, false) && queue.count() == 6U && queue.front().ack.seq == 40U,
                  "a full queue pushed one out");
        checked++;
    }
    context() = "a device whose start failed and that was destroyed is never reached by a later sample";
    {
        NivaloSampledClock clock;
        sampledOwners.clear();
        ClockOwner *owner = new ClockOwner();
        const void *address = owner;
        // Started: observed.
        clock.observe(&ClockOwner::sample, owner);
        clock.arrive(utc("2026-11-24T12:00:00Z") * 1000LL, MonotonicBaseUs);
        V11_CHECK(sampledOwners.size() == 1U && sampledOwners[0] == address, "the started owner was not observed");
        // A later start fails: it forgets itself; then it is destroyed, and a sample arrives.
        clock.forget(owner);
        delete owner;
        clock.arrive(utc("2026-11-24T12:00:01Z") * 1000LL, MonotonicBaseUs + 1000000LL);
        V11_CHECK(sampledOwners.size() == 1U && !clock.observedBy(const_cast<void *>(address)),
                  "a sample reached a destroyed owner");
        checked++;
    }

    context() = "an old owner's forget leaves a newer owner observed";
    {
        NivaloSampledClock clock;
        sampledOwners.clear();
        ClockOwner first, second;
        clock.observe(&ClockOwner::sample, &first);
        clock.observe(&ClockOwner::sample, &second);
        clock.forget(&first);
        clock.arrive(utc("2026-11-24T12:00:00Z") * 1000LL, MonotonicBaseUs);
        V11_CHECK(sampledOwners.size() == 1U && sampledOwners[0] == &second, "the newer owner lost its observer");
        checked++;
    }
    return checked;
}
// --- OTA phases reach the sketch in order, and nothing is downloaded before STARTING has run -----

// The sketch's OTA callback (Nivalo.onOta()) and what the service does next, in one record.
std::mutex otaEventsLock;
std::vector<std::string> otaEvents;
void otaEvent(const std::string &event)
{
    std::lock_guard<std::mutex> guard(otaEventsLock);
    otaEvents.push_back(event);
}
std::string otaEventsText()
{
    std::lock_guard<std::mutex> guard(otaEventsLock);
    std::string text;
    for (const std::string &event : otaEvents) text += (text.empty() ? "" : " ") + event;
    return text;
}
void otaCallback(NivaloOtaPhase phase)
{
    otaEvent(phase == NIVALO_OTA_PHASE_STARTING ? "starting" : phase == NIVALO_OTA_PHASE_FAILED ? "failed" : "restarting");
}
// One pass of the sketch's Nivalo.loop().
bool sketchLoop() { return bench->handoff->runPhase(otaCallback) || bench->handoff->runOffered(); }

// The service while it waits (NivaloDevice's OtaPhaseWait): the job's deadline holds for
// permittedFor looks, each service() is 100 ms, and atService runs at one given service().
struct OtaWait : NivaloHandoffWait
{
    std::atomic<int> services{0};
    std::atomic<int> permittedFor{1 << 30};
    std::atomic<uint32_t> now{0U};
    int atServiceIndex = -1;
    std::function<void()> atService;
    // Each look's service was for a RESTARTING (watchdog only, NivaloDevice's OtaPhaseWait).
    std::atomic<int> restartingServices{0};
    bool permitted() override { return services.load() < permittedFor.load(); }
    void service(NivaloOtaPhase phase) override
    {
        if (phase == NIVALO_OTA_PHASE_RESTARTING) restartingServices.fetch_add(1);
        const int index = services.fetch_add(1);
        now.fetch_add(100U);
        if (index == atServiceIndex && atService) atService();
        std::this_thread::yield();
    }
    uint32_t nowMs() override { return now.load(); }
};

int otaPhases()
{
    int checked = 0;
    std::unique_ptr<Bench> holder;

    context() = "the download waits for the sketch's STARTING callback while the sketch stalls";
    {
        reset(setLight, holder);
        otaEvents.clear();
        OtaWait wait;
        std::thread service([&]() {
            otaEvent(bench->handoff->handOffPhase(NIVALO_OTA_PHASE_STARTING, wait) ? "download" : "no download");
        });
        // The sketch stalls: the service keeps servicing the session meanwhile, and downloads nothing.
        while (wait.services.load() < 200 && otaEventsText().empty()) std::this_thread::yield();
        V11_CHECK(otaEventsText().empty(), "the service went on before the starting callback: " << otaEventsText());
        V11_CHECK(sketchLoop(), "the sketch's pass did not run the phase");
        service.join();
        V11_CHECK(otaEventsText() == "starting download", otaEventsText());
        checked++;
    }

    context() = "a job that can no longer be activated while the sketch stalls is never downloaded; its phases "
                "still reach the sketch, in order";
    {
        reset(setLight, holder);
        otaEvents.clear();
        OtaWait wait;
        wait.permittedFor.store(50);
        V11_CHECK(!bench->handoff->handOffPhase(NIVALO_OTA_PHASE_STARTING, wait) && wait.services.load() == 50,
                  "the wait did not end when the job could no longer be activated");
        // The executor then ends the job (NivaloExecutor: an aborted download) and reports it.
        V11_CHECK(bench->handoff->handOffPhase(NIVALO_OTA_PHASE_FAILED, wait) && wait.services.load() == 50,
                  "FAILED was waited for");
        V11_CHECK(sketchLoop() && sketchLoop() && !sketchLoop() && otaEventsText() == "starting failed",
                  otaEventsText());
        checked++;
    }

    context() = "FAILED is not waited for, and a function offered after it runs after it";
    {
        reset(setLight, holder);
        otaEvents.clear();
        OtaWait wait;
        V11_CHECK(bench->handoff->handOffPhase(NIVALO_OTA_PHASE_FAILED, wait) && wait.services.load() == 0,
                  "FAILED was waited for");
        const NivaloOperation on = command(43U, "{\"on\":true}");
        V11_CHECK(bench->servicePass(&on) && bench->executor->offeredToken() != 0U, "not offered");
        V11_CHECK(!bench->handoff->runOffered() && gpio.writes == 0, "the offer was taken while a phase waited");
        V11_CHECK(sketchLoop() && otaEventsText() == "failed" && gpio.writes == 0, "the first pass: " << otaEventsText());
        V11_CHECK(sketchLoop() && gpio.writes == 1 && bench->servicePass() &&
                      bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}",
                  bench->acks());
        checked++;
    }

    context() = "RESTARTING is waited for, but only a short while";
    {
        reset(setLight, holder);
        otaEvents.clear();
        OtaWait wait;
        wait.atServiceIndex = 3;
        wait.atService = []() { (void)sketchLoop(); };
        V11_CHECK(bench->handoff->handOffPhase(NIVALO_OTA_PHASE_RESTARTING, wait) && otaEventsText() == "restarting",
                  "the sketch ran it at the fourth look: " << otaEventsText());
        OtaWait stalled;
        V11_CHECK(!bench->handoff->handOffPhase(NIVALO_OTA_PHASE_RESTARTING, stalled) &&
                      stalled.now.load() == NivaloHandoff::RestartingWaitMs &&
                      stalled.restartingServices.load() == stalled.services.load(),
                  "a stalled sketch held the restart " << stalled.now.load() << " ms");
        checked++;
    }

    context() = "an update is taken only with room for both its phases: three expire while the sketch stalls, and "
                "none of their phases is dropped (the reviewer's sequence)";
    {
        reset(setLight, holder);
        otaEvents.clear();
        // As NivaloExecutor::deliver(): a job is claimed only while roomForOtaJob(), else it waits at
        // the broker and is delivered again.
        int claimed = 0;
        const auto expireJob = [&claimed]() {
            if (!bench->handoff->roomForOtaJob()) return false;
            OtaWait wait;
            wait.permittedFor.store(1);
            V11_CHECK(!bench->handoff->handOffPhase(NIVALO_OTA_PHASE_STARTING, wait), "the job was not refused");
            V11_CHECK(bench->handoff->handOffPhase(NIVALO_OTA_PHASE_FAILED, wait), "a FAILED was not posted");
            claimed++;
            return true;
        };
        V11_CHECK(expireJob() && expireJob() && !expireJob(), "the third job was taken with its phases' room full");
        // The sketch hears one phase: still no room for two.
        V11_CHECK(sketchLoop() && !expireJob(), "the third job was taken with room for one phase");
        V11_CHECK(sketchLoop() && expireJob(), "the third job was not taken once there was room");
        while (sketchLoop())
        {
        }
        V11_CHECK(claimed == 3 && otaEventsText() == "starting failed starting failed starting failed",
                  "a phase was dropped: " << otaEventsText());
        checked++;
    }

    context() = "Nivalo.loop() from inside a callback does nothing, is reported once, and leaves the callback's "
                "budget armed";
    {
        reset(setLight, holder);
        overdueSeen.clear();
        OtaWait wait;
        wait.permittedFor.store(1);
        (void)bench->handoff->handOffPhase(NIVALO_OTA_PHASE_STARTING, wait);
        (void)bench->handoff->handOffPhase(NIVALO_OTA_PHASE_FAILED, wait);
        bench->timer.now.store(1000U);
        V11_CHECK(bench->handoff->runPhase([](NivaloOtaPhase) {
            // Nested: does nothing, the FAILED stays queued, and the outer budget is still armed.
            overdueSeen.push_back(sketchLoop());
            bench->timer.now.store(31000U);
            overdueSeen.push_back(bench->handoff->handlerOverdue());
        }),
                  "the phase did not run");
        V11_CHECK(overdueSeen == std::vector<bool>({false, true}), "a nested loop ran a callback or disarmed the budget");
        V11_CHECK(bench->handoff->takeReentryNotice() && !bench->handoff->takeReentryNotice(), "not reported exactly once");
        // A handler that calls Nivalo.loop() runs nothing either.
        reset(setLight, holder);
        bench->platform.handler = NivaloSketchAccess::opaque(+[](NivaloArgs) {
            V11_CHECK(!sketchLoop(), "a nested loop ran a callback inside a handler");
            return NivaloReply::ok();
        });
        OtaWait failedWait;
        (void)bench->handoff->handOffPhase(NIVALO_OTA_PHASE_FAILED, failedWait);
        (void)bench->handoff->runPhase(nullptr);
        const NivaloOperation on = command(43U, "{\"on\":true}");
        V11_CHECK(bench->servicePass(&on) && bench->sketchPass() && bench->servicePass() &&
                      bench->acks() == "{43 accepted}{43 succeeded}" && bench->handoff->takeReentryNotice(),
                  bench->acks());
        checked++;
    }
    context() = "updates on trial: Nivalo.loop() inside the sketch's check runs no callback and not the check again, "
                "and is reported (review of PR 149, round 2)";
    {
        reset(setLight, holder);
        checksRun = 0;
        OtaWait failedWait;
        (void)bench->handoff->handOffPhase(NIVALO_OTA_PHASE_FAILED, failedWait);
        V11_CHECK(bench->handoff->runGuarded(
                      +[](void *) {
                          checksRun++;
                          // The check calls Nivalo.loop(), which would run the queued phase and then the check.
                          V11_CHECK(!sketchLoop(), "a nested loop ran a callback inside the trial's check");
                          V11_CHECK(!bench->handoff->runGuarded(+[](void *) { checksRun++; }, nullptr),
                                    "the check ran inside itself");
                      },
                      nullptr),
                  "the check did not run");
        V11_CHECK(checksRun == 1 && bench->handoff->takeReentryNotice(), "checks run: " << checksRun);
        // Outside it, both run as before.
        V11_CHECK(bench->handoff->runPhase(nullptr), "the queued phase was lost");
        V11_CHECK(bench->handoff->runGuarded(+[](void *) { checksRun++; }, nullptr) && checksRun == 2,
                  "checks run: " << checksRun);
        checked++;
    }
    context() = "an OTA callback that does not return is bounded like a handler";
    {
        reset(setLight, holder);
        overdueSeen.clear();
        OtaWait wait;
        wait.permittedFor.store(1);
        (void)bench->handoff->handOffPhase(NIVALO_OTA_PHASE_STARTING, wait);
        bench->timer.now.store(1000U);
        V11_CHECK(bench->handoff->runPhase([](NivaloOtaPhase) {
            const uint32_t at[] = {30999U, 31000U};
            for (uint32_t now : at)
            {
                bench->timer.now.store(now);
                overdueSeen.push_back(bench->handoff->handlerOverdue());
            }
        }),
                  "the phase did not run");
        V11_CHECK(overdueSeen == std::vector<bool>({false, true}), "not overdue exactly 30 s after the callback began");
        checked++;
    }
    return checked;
}
// --- Arguments of the wrong type, missing or out of range never reach the output ----------------

int argumentTyping()
{
    struct Case
    {
        NivaloHandler handler;
        const char *arguments;
        const char *acks;
        int writes;
    };
    const Case cases[] = {
        {setLight, "{\"on\":true}", "{43 accepted}{43 succeeded \"Light on\"}", 1},
        {setLight, "{\"on\":\"false\"}", "{43 accepted}{43 failed handler_failed \"Expected on to be true or false\"}", 0},
        {setLight, "{\"on\":0}", "{43 accepted}{43 failed handler_failed \"Expected on to be true or false\"}", 0},
        {setLight, "{}", "{43 accepted}{43 failed handler_failed \"Expected on to be true or false\"}", 0},
        {setLight, "{\"On\":true}", "{43 accepted}{43 failed handler_failed \"Expected on to be true or false\"}", 0},
        // null never reaches a handler: refused before the claim.
        {setLight, "{\"on\":null}", "{43 failed invalid_command}", 0},
        {blink, "{\"count\":2}", "{43 accepted}", 1},
        {blink, "{}", "{43 accepted}", 1},
        {blink, "{\"count\":2.0}", "{43 accepted}{43 failed handler_failed \"count must be 1-5\"}", 0},
        {blink, "{\"count\":\"2\"}", "{43 accepted}{43 failed handler_failed \"count must be 1-5\"}", 0},
        {blink, "{\"count\":3000000000}", "{43 accepted}{43 failed handler_failed \"count must be 1-5\"}", 0},
        {blink, "{\"count\":-2147483649}", "{43 accepted}{43 failed handler_failed \"count must be 1-5\"}", 0},
        {blink, "{\"count\":6}", "{43 accepted}{43 failed handler_failed \"count must be 1-5\"}", 0},
    };
    int checked = 0;
    std::unique_ptr<Bench> holder;
    for (const Case &c : cases)
    {
        context() = std::string("arguments ") + c.arguments;
        reset(c.handler, holder);
        const NivaloOperation operation = command(43U, c.arguments);
        V11_CHECK(bench->servicePass(&operation), "service pass refused");
        (void)bench->sketchPass();
        V11_CHECK(bench->servicePass(), "service pass refused");
        V11_CHECK(bench->acks() == c.acks && gpio.writes == c.writes, bench->acks() << ", " << gpio.writes << " writes");
        checked++;
    }

    context() = "optional fields: only absence selects the default";
    {
        DynamicJsonDocument document(256);
        deserializeJson(document, "{\"n\":2.5,\"i\":7,\"s\":\"x\",\"b\":false}");
        const JsonObjectConst object = document.as<JsonObjectConst>();
        const NivaloArgs args = NivaloSketchAccess::arguments(&object);
        double number = 0.0;
        int32_t integer = 0;
        const char *text = NULL;
        bool flag = true;
        V11_CHECK(args.getNumber("n", number) && number == 2.5 && args.getNumber("i", number) && number == 7.0,
                  "numbers");
        V11_CHECK(args.getInt("missing", integer, 5) && integer == 5 && !args.getInt("n", integer, 5) && integer == 5,
                  "a wrong type took the default");
        V11_CHECK(args.getString("s", text, "d") && std::strcmp(text, "x") == 0 && !args.getString("i", text, "d"),
                  "strings");
        V11_CHECK(args.getBool("b", flag, true) && !flag && !args.getBool("s", flag, true), "booleans");
        V11_CHECK(args.has("b") && !args.has("B") && !args.has(NULL) && !args.getBool(NULL, flag, true), "keys");
        checked++;
    }

    context() = "integers outside int32_t fail and leave the output unchanged";
    {
        DynamicJsonDocument document(256);
        deserializeJson(document, "{\"big\":2147483648,\"small\":-2147483649,\"max\":2147483647,\"min\":-2147483648}");
        const JsonObjectConst object = document.as<JsonObjectConst>();
        const NivaloArgs args = NivaloSketchAccess::arguments(&object);
        int32_t value = 42;
        V11_CHECK(!args.getInt("big", value) && !args.getInt("small", value) && !args.getInt("big", value, 1) &&
                      value == 42,
                  "an integer outside int32_t was taken, or changed the output: " << value);
        V11_CHECK(args.getInt("max", value) && value == INT32_MAX && args.getInt("min", value) && value == INT32_MIN,
                  "the int32_t limits were refused");
        checked++;
    }
    return checked;
}

// --- A reply's message: protocol text or nothing, the outcome kept -----------------------------

int replyMessages()
{
    context() = "reply messages";
    const std::string longest(95U, 'x');
    const std::string tooLong(96U, 'x');
    char message[NivaloV11::MaxAckMessageBytes + 1U];
    struct Case
    {
        std::string text;
        bool kept;
    };
    const Case cases[] = {{"Light on", true}, {longest, true}, {tooLong, false}, {" padded", false},
                          {std::string("bad \xff utf-8"), false}, {"line\nbreak", false}, {"", false}};
    int checked = 0;
    (void)nivaloTakeOmittedReplyMessage();
    for (const Case &c : cases)
    {
        static std::string current;
        current = c.text;
        struct Handler
        {
            static NivaloReply call(NivaloArgs) { return NivaloReply::fail(current.c_str()); }
        };
        DynamicJsonDocument document(16);
        deserializeJson(document, "{}");
        const NivaloFunctionOutcome outcome = nivaloCallSketchHandler(
            NivaloSketchAccess::opaque(Handler::call), document.as<JsonObjectConst>(), message);
        V11_CHECK(outcome == NIVALO_FUNCTION_FAILED, "the outcome changed with the message");
        V11_CHECK(c.kept ? std::string(message) == c.text : message[0] == '\0',
                  "message " << c.text.size() << " bytes: kept " << message);
        V11_CHECK(nivaloTakeOmittedReplyMessage() == !c.kept, "the console was not told about an omitted message");
        checked++;
    }
    {
        // NotStated leaves the level out; a value that is none of NivaloDanger's is refused, never
        // taken for safe or for no level (nivalo-protocol#6).
        const char *level = "unset";
        V11_CHECK(nivaloDangerLevel(NivaloDanger::NotStated, &level) && level == NULL, "not stated");
        V11_CHECK(nivaloDangerLevel(NivaloDanger::Safe, &level) && std::strcmp(level, "safe") == 0, "safe");
        V11_CHECK(nivaloDangerLevel(NivaloDanger::Dangerous, &level) && std::strcmp(level, "dangerous") == 0, "dangerous");
        V11_CHECK(!nivaloDangerLevel(static_cast<NivaloDanger>(7), &level), "an unknown level was accepted");
        V11_CHECK(NivaloFunctionOptions().danger == NivaloDanger::NotStated, "options state a level by default");
        // Fixed values: code built against an earlier header keeps its levels.
        V11_CHECK(static_cast<int>(NivaloDanger::Safe) == 0 && static_cast<int>(NivaloDanger::Operational) == 1 &&
                      static_cast<int>(NivaloDanger::Disruptive) == 2 && static_cast<int>(NivaloDanger::Dangerous) == 3,
                  "NivaloDanger's values changed");
    }
    {
        // No message at all is not an omission.
        struct Handler
        {
            static NivaloReply call(NivaloArgs) { return NivaloReply::ok(); }
        };
        DynamicJsonDocument document(16);
        deserializeJson(document, "{}");
        (void)nivaloCallSketchHandler(NivaloSketchAccess::opaque(Handler::call), document.as<JsonObjectConst>(), message);
        V11_CHECK(message[0] == '\0' && !nivaloTakeOmittedReplyMessage(), "a reply without a message was reported");
        checked++;
    }
    return checked;
}

// --- A registration whose copy could not be allocated is refused, not half-registered ---------

int registryCopies()
{
    context() = "registry copies";
    int checked = 0;
    NivaloFunctionMetadata metadata;
    metadata.displayName = "Set light";
    metadata.description = "Turns the light on or off";
    metadata.argumentExample = "{\"on\":true}";
    metadata.returnType = "void";
    metadata.dangerLevel = "operational";
    // Six copies: name, display name, description, example, return type, danger level.
    for (int failing = 0; failing < 6; failing++)
    {
        NivaloSdkRegistry registry;
        String::assignmentsBeforeFailure() = failing;
        const bool added =
            registry.addSketchFunction("setLight", nivaloCallSketchHandler, NivaloSketchAccess::opaque(setLight), metadata);
        String::assignmentsBeforeFailure() = -1;
        V11_CHECK(!added && registry.functionCount() == 0U, "copy " << failing << " failed and the function was added");
        V11_CHECK(registry.addSketchFunction("setLight", nivaloCallSketchHandler, NivaloSketchAccess::opaque(setLight),
                                             metadata) &&
                      registry.functionCount() == 1U && registry.functionAt(0U).name == "setLight" &&
                      registry.functionAt(0U).dangerLevel == "operational",
                  "the slot was not clean after a failed copy");
        checked++;
    }
    for (int failing = 0; failing < 2; failing++)
    {
        NivaloSdkRegistry registry;
        int value = 0;
        String::assignmentsBeforeFailure() = failing;
        const bool added = registry.addVariable("level", &value, NIVALO_VARIABLE_INT, "C");
        String::assignmentsBeforeFailure() = -1;
        V11_CHECK(!added && registry.variableCount() == 0U, "variable copy " << failing << " failed and it was added");
        checked++;
    }
    return checked;
}

// --- A function's danger level is reported only when the firmware states one (nivalo-protocol#6) ---

int registryDangerLevel()
{
    context() = "registry danger level";
    int checked = 0;
    const struct
    {
        const char *level;
        bool added;
        const char *reported; // the definition's dangerLevel member, or NULL for none
    } cases[] = {{NULL, true, NULL}, {"safe", true, "\"dangerLevel\":\"safe\""},
                 {"dangerous", true, "\"dangerLevel\":\"dangerous\""}, {"extreme", false, NULL}, {"", false, NULL}};
    for (const auto &c : cases)
    {
        NivaloSdkRegistry registry;
        NivaloFunctionMetadata metadata; // NULL: the default, untouched
        if (c.level != NULL) metadata.dangerLevel = c.level;
        const bool added =
            registry.addSketchFunction("setLight", nivaloCallSketchHandler, NivaloSketchAccess::opaque(setLight), metadata);
        V11_CHECK(added == c.added, "level " << (c.level ? c.level : "NULL") << ": added " << added);
        if (added)
        {
            char buffer[512];
            NivaloJsonWriter writer(buffer, sizeof(buffer));
            registry.writeDefinition(0U, writer);
            const std::string definition(writer.c_str(), writer.length());
            V11_CHECK(!writer.failed() && (c.reported != NULL ? definition.find(c.reported) != std::string::npos
                                                              : definition.find("dangerLevel") == std::string::npos),
                      "level " << (c.level ? c.level : "NULL") << " reported as " << definition);
        }
        checked++;
    }
    return checked;
}
} // namespace

int main()
{
    int checked = 0;
    checked += finalCheckInHandoff();
    checked += clockRefusals();
    checked += noEffectTwice();
    checked += withdrawal();
    checked += handlerBudget();
    checked += clockUnderOneLock();
    checked += identityChange();
    checked += resultsAndObservers();
    checked += otaPhases();
    checked += argumentTyping();
    checked += replyMessages();
    checked += registryCopies();
    checked += registryDangerLevel();
    return finish("handoff", checked);
}
