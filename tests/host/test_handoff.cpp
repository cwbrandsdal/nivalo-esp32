// The starter API's function handlers (Nivalo.h) and their handoff to the sketch's task
// (NivaloHandoff.h): the real executor, prepared arguments, invocation, handoff and handler adapter,
// on a fake platform with a durable journal, a settable clock, queued SNTP synchronisations and a
// GPIO that counts its writes. A handler drives a physical output, so each case is one of row 3's
// rules:
// - the final fresh clock and deadline check runs in the handoff, immediately before the handler;
// - an expired or untrusted clock never calls the handler;
// - a duplicate, a replay, a stale or repeated completion, or a reset never applies an effect twice;
// - an offer that expires before the sketch takes it is withdrawn atomically;
// - an argument of the wrong type, missing or out of range never reaches the output.

#include "Nivalo.h"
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
#include <memory>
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

NivaloClockReading reading(const char *now, int64_t elapsedSeconds, bool valid = true)
{
    NivaloClockReading value;
    value.valid = valid;
    value.utcMs = utc(now);
    value.monotonicUs = MonotonicBaseUs + elapsedSeconds * 1000000LL;
    return value;
}

std::string commandId(uint32_t seq)
{
    char id[37];
    std::snprintf(id, sizeof(id), "44444444-4444-4444-8444-4444%08lx", (unsigned long)seq);
    return id;
}

// One command through the real downlink parser: issued 12:00:00, expires 12:05:00.
NivaloOperation command(uint32_t seq, const std::string &arguments)
{
    const std::string id = commandId(seq);
    const std::string payload = "{\"commandSeq\":" + std::to_string(seq) +
                                ",\"issuedAt\":\"2026-11-24T12:00:00Z\",\"expiresAt\":\"2026-11-24T12:05:00Z\","
                                "\"command\":\"configure\",\"arguments\":" + arguments + "}";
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

// The device's executor platform as far as a generic command goes (NivaloDeviceSdk.cpp): one
// starter-API function, "configure", called through the SDK's adapter.
class Platform : public NivaloExecutorPlatform
{
public:
    // Durable, kept across a reset.
    NivaloJournal journal;
    int terminalWrites = 0;

    NivaloClockReading clock = reading("2026-11-24T12:00:30Z", 30);
    // Trusted synchronisations not yet folded: the next clock reading folds them.
    std::vector<std::pair<int64_t, int64_t>> syncs;
    NivaloExecutor *executor = NULL;
    NivaloSketchHandler handler = NULL;
    std::vector<std::string> acks;
    std::vector<std::string> calls;
    NivaloPreparedArguments prepared;
    NivaloInvocation invocation;

    bool writeJournal(const NivaloJournal &record) override
    {
        const bool claim = record.hasLast && record.phase == NIVALO_PHASE_CLAIMED;
        calls.push_back(claim ? "claim" : "done");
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

    NivaloClockReading readClock() override
    {
        calls.push_back("clock");
        for (size_t i = 0; i < syncs.size(); i++) executor->onTrustedSync(syncs[i].first, syncs[i].second);
        syncs.clear();
        return clock;
    }

    void publishAck(const NivaloAck &ack) override
    {
        std::string text = "{" + std::to_string(ack.seq) + " " + nivaloAckStatusName(ack.result.status);
        if (ack.result.code != NIVALO_CODE_NONE) text += std::string(" ") + nivaloAckCodeName(ack.result.code);
        if (ack.deferred) text += " deferred";
        const char *message = invocation.messageFor(ack);
        if (message != NULL) text += std::string(" \"") + message + "\"";
        acks.push_back(text + "}");
    }

    bool hasFunction(const char *name) override { return std::strcmp(name, "configure") == 0; }
    bool prepareFunction(const NivaloOperation &operation) override
    {
        calls.push_back("prepare");
        invocation.prepare(operation.id, operation.seq, operation.issuedAtMs, operation.expiresAtMs, operation.sentAtMs,
                           1U, 1U, 0);
        return prepared.prepare(operation.arguments, operation.argumentsLength);
    }
    bool armPrepared(uint32_t token) override
    {
        calls.push_back("arm");
        invocation.arm(token);
        return prepared.ready();
    }
    // As NivaloDevice::Platform::invokePrepared(): the adapter, then its reply message, and a result
    // fixes the message.
    NivaloFunctionOutcome invokePrepared() override
    {
        calls.push_back("invoke");
        V11_CHECK(prepared.ready(), "the handler runs only with prepared arguments");
        char message[NivaloV11::MaxAckMessageBytes + 1U];
        const NivaloFunctionOutcome outcome = nivaloCallSketchHandler(handler, prepared.object(), message);
        if (message[0] != '\0') (void)invocation.setMessage(executor->activeToken(), message);
        if (outcome != NIVALO_FUNCTION_PENDING) invocation.complete(executor->activeToken(), outcome);
        return outcome;
    }
    void disarmPrepared() override
    {
        calls.push_back("disarm");
        invocation.disarm();
    }
    void releasePrepared() override { prepared.release(); }
    NivaloRefreshOutcome refreshCatalog() override { return NIVALO_REFRESH_COMPLETE; }
    NivaloDownloadOutcome downloadImage(const NivaloOperation &, uint32_t) override { return NIVALO_DOWNLOAD_REJECTED; }
    NivaloActivationOutcome activateImage() override { return NIVALO_ACTIVATION_REJECTED; }
    bool hashRunningSlot(uint32_t, char[65]) override { return false; }
    void restart() override {}
};

// One device: the platform's durable journal survives boot(), which builds a new executor and a new
// handoff from it, as a reset does.
struct Bench
{
    Platform platform;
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
        handoff.reset(new NivaloHandoff());
        handoff->attach(*executor);
        const NivaloJournal stored = platform.journal;
        executor->begin(DeviceId, &stored, NULL, NivaloImageIdentity());
    }
    // One pass of the Nivalo service (Nivalo.cpp): the completions the sketch queued, then the
    // device's loop (here: a delivery). False when the sketch held the invocation.
    bool servicePass(const NivaloOperation *delivery = NULL)
    {
        if (!handoff->beginService()) return false;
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
        handoff->endService();
        return true;
    }
    // One pass of the sketch's Nivalo.loop().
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
        platform.calls.clear();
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

// Completes during the call, then returns PENDING: the completion waits for PENDING to be recorded.
NivaloReply earlyBlink(NivaloArgs)
{
    gpio.write(true);
    V11_CHECK(bench->handoff->complete(bench->handoff->callToken(), NIVALO_FUNCTION_SUCCEEDED, "Blink finished"),
              "an early completion was refused");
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

// The service tries a pass while this handler runs, as the service's task would, with the clock
// moved past the deadline and a duplicate delivery.
NivaloReply racedLight(NivaloArgs)
{
    bench->platform.clock = reading("2026-11-24T12:05:01Z", 331);
    const NivaloOperation duplicate = command(43U, "{\"on\":true}");
    V11_CHECK(!bench->servicePass(&duplicate), "the service ran a pass while the sketch held the invocation");
    gpio.write(true);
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

    context() = "the service claims and offers; the sketch's pass reads the clock, then calls the handler";
    reset(setLight, holder);
    const NivaloOperation on = command(43U, "{\"on\":true}");
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}" && bench->executor->offeredToken() != 0U && gpio.writes == 0,
              bench->acks());
    bench->clearLog();
    V11_CHECK(bench->sketchPass(), "the offer was not taken");
    V11_CHECK(bench->platform.calls.size() == 2U && bench->platform.calls[0] == "clock" &&
                  bench->platform.calls[1] == "invoke",
              "the sketch's pass did more than the reading and the handler call");
    V11_CHECK(gpio.writes == 1 && gpio.level && bench->acks().empty(), "the handler did not run once, or the sketch ACKed");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 succeeded \"Light on\"}" && bench->platform.journal.phase == NIVALO_PHASE_DONE,
              bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 1, "the invocation ran twice");
    checked++;

    context() = "a synchronisation queued after the offer is folded into the reading before the handler";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    // The reading itself still says 12:00:31, but a trusted synchronisation says the deadline passed.
    bench->platform.clock = reading("2026-11-24T12:00:31Z", 31);
    bench->platform.syncs.push_back(std::make_pair(utc("2026-11-24T12:05:30Z"), MonotonicBaseUs + 31000000LL));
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
        bench->platform.clock = c.clock;
        bench->clearLog();
        V11_CHECK(bench->sketchPass(), "the offer was not taken");
        V11_CHECK(gpio.writes == 0 && bench->platform.calls.size() == 1U && bench->platform.calls[0] == "clock",
                  "the handler ran");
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

    context() = "a duplicate while offered, while held, and after the result";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->servicePass(&on) && bench->acks() == "{43 accepted}{43 running}", bench->acks());
    V11_CHECK(bench->sketchPass() && gpio.writes == 1, "the handler did not run");
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 running}{43 succeeded \"Light on\"}{43 succeeded \"Light on\"}", bench->acks());
    V11_CHECK(!bench->sketchPass() && gpio.writes == 1 && bench->platform.terminalWrites == 1, "applied twice");
    checked++;

    context() = "a replay of an older sequence";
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

    context() = "the deadline passes and the service's pass comes first: withdrawn, never run";
    reset(setLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    bench->platform.clock = reading("2026-11-24T12:05:01Z", 331);
    V11_CHECK(bench->servicePass() && bench->acks() == "{43 accepted}{43 failed expired}", bench->acks());
    V11_CHECK(bench->executor->offeredToken() == 0U && !bench->sketchPass() && gpio.writes == 0, "the withdrawn offer ran");
    checked++;

    context() = "the sketch takes it first: the service can neither time it out nor deliver it again";
    reset(racedLight, holder);
    V11_CHECK(bench->servicePass(&on), "service pass refused");
    V11_CHECK(bench->sketchPass() && gpio.writes == 1, "the handler did not run");
    V11_CHECK(bench->servicePass(), "service pass refused");
    V11_CHECK(bench->acks() == "{43 accepted}{43 succeeded \"Light on\"}" && bench->platform.terminalWrites == 1,
              bench->acks());
    checked++;

    context() = "two threads: every offer is either run once or withdrawn, never both";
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
    unsigned passes = 0U;
    for (;;)
    {
        // A pass of the service, which owns the executor and the clock while it runs.
        if (!bench->handoff->beginService())
        {
            std::this_thread::yield();
            continue;
        }
        const bool idle = !bench->executor->busy();
        if (idle && seq == Invocations)
        {
            bench->handoff->endService();
            break;
        }
        if (idle)
        {
            // The next command, on a fresh clock.
            seq++;
            bench->platform.clock = reading("2026-11-24T12:00:30Z", 30);
            const NivaloOperation next = command(seq, "{\"seq\":" + std::to_string(seq) + "}");
            bench->executor->deliver(next);
        }
        else if (bench->executor->offeredToken() != 0U && ++passes % 3U == 0U)
        {
            // Every third pass that finds an offer waiting, its deadline passes.
            bench->platform.clock = reading("2026-11-24T12:05:00Z", 300);
        }
        bench->handoff->endService();
        std::this_thread::yield();
    }    done.store(true);
    sketch.join();
    int ran = 0, withdrawn = 0;
    std::vector<int> terminal(Invocations + 1U, 0);
    for (const std::string &ack : bench->platform.acks)
    {
        unsigned long ackSeq = 0UL;
        char status[32] = {0};
        if (std::sscanf(ack.c_str(), "{%lu %31[a-z_]", &ackSeq, status) != 2 || ackSeq > Invocations) continue;
        const std::string s(status);
        if (s == "succeeded")
        {
            terminal[ackSeq]++;
            V11_CHECK(handled[ackSeq] == 1, "seq " << ackSeq << " succeeded but ran " << handled[ackSeq] << " times");
            ran++;
        }
        else if (s == "failed")
        {
            terminal[ackSeq]++;
            V11_CHECK(handled[ackSeq] == 0, "seq " << ackSeq << " expired but ran");
            withdrawn++;
        }
    }
    for (uint32_t i = 1U; i <= Invocations; i++)
        V11_CHECK(terminal[i] == 1 && handled[i] <= 1, "seq " << i << ": " << terminal[i] << " results, ran " << handled[i]);
    V11_CHECK(ran > 0 && withdrawn > 0, "both paths should occur: ran " << ran << ", withdrawn " << withdrawn);
    std::printf("two threads: %d run, %d withdrawn or refused\n", ran, withdrawn);
    checked++;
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
                          {std::string("bad \xff utf-8"), false}, {"line\nbreak", false}};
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
        V11_CHECK((std::string(message) == c.text) == c.kept && (c.kept || message[0] == '\0'),
                  "message " << c.text.size() << " bytes: kept " << message);
        V11_CHECK(nivaloTakeOmittedReplyMessage() == !c.kept, "the console was not told about an omitted message");
        checked++;
    }
    V11_CHECK(nivaloDangerLevel(static_cast<NivaloDanger>(7)) == NULL && std::strcmp(nivaloDangerLevel(NivaloDanger::Dangerous), "dangerous") == 0,
              "danger levels");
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
    checked += argumentTyping();
    checked += replyMessages();
    return finish("handoff", checked);
}
