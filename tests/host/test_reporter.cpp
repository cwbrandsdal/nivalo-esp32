// The starter API's reporting (NivaloReporter.h) on the real registry, uplink builders and mailbox.
// Each case is a way the sketch's data could be lost, repeated, altered or sent for the wrong
// identity:
// - an idle device and unchanged snapshots send nothing; a change sends only itself;
// - what a helper admitted is copied then, whatever the sketch changes afterwards;
// - a refused snapshot (full outbox, offline) never hides a change and sends the latest value once;
// - a write MQTT did not take keeps the message, and an unchanged snapshot still sends nothing;
// - telemetry and snapshots never share a message, and batch limits post without loss or repeats;
// - a refused reading leaves no sample behind for the next one to inherit;
// - a new identity drops what the old one admitted, and its first snapshot offers every variable;
// - every admitted message is within the protocol's limits, envelope included, and nothing over
//   them is admitted;
// - a snapshot copies no String (so no allocation can fail in it), and a String without a buffer
//   is skipped, never read;
// - literal text stays literal; a refused publish keeps its place;
// - the outbox and the log lines between two real threads;
// - before a sleep (protocol v1.2 section 8.5), what was reported before the request goes first, and what comes
//   on later passes never holds the board; the last pass before the sleep publishes every message accepted until
//   then, not a pass's four;
// - readings the outbox couldn't deliver before a sleep go to the store with their own times, and the next start
//   sends them (section 19.2 step 1); events have no store and are only counted; the drain ends, also while the
//   sketch posts as fast as it frees the slots.

#include "NivaloJsonStrict.h"
#include "NivaloReporter.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"
#include "v11_test_support.h"

#include "NivaloSha256.h"
#include "flash_model.h"

#include <NivaloReadingsLog.h>
#include <NivaloSpool.h>

#include <atomic>
#include <cmath>
#include <map>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace v11test;

// The claim's hook, as NivaloDeviceStore.cpp defines it on a board (NivaloSpool.cpp sets it).
bool (*nivaloStartOverReadings)(const char *deviceId) = nullptr;

namespace
{
// 2026-01-01T00:00:00Z.
const int64_t BaseUtcMs = 1767225600000LL;

NivaloReporterSession online(uint32_t ms, uint32_t generation = 1U)
{
    NivaloReporterSession session;
    session.usable = true;
    session.generation = generation;
    session.clockValid = true;
    session.utcMs = BaseUtcMs + ms;
    session.nowMs = 1000U + ms;
    return session;
}

NivaloReporterSession offline(uint32_t ms, uint32_t generation = 1U)
{
    NivaloReporterSession session = online(ms, generation);
    session.usable = false;
    return session;
}

struct Published
{
    NivaloUplinkKind kind;
    std::string payload;
};

struct Sink
{
    std::vector<Published> sent;
    bool refuse = false;
};

// The device's envelope around payload: 0 when it cannot be built (over the message limits).
size_t envelopeLength(const char *payload, size_t length)
{
    static const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
    static const char MessageId[] = "33333333-3333-4333-8333-333333333333";
    std::vector<char> envelope(NivaloV11::MaxUplinkBytes + 1U);
    return nivaloBuildEnvelope(DeviceId, MessageId, BaseUtcMs, NULL, NULL, payload, length, envelope.data(),
                               envelope.size());
}

bool publishTo(void *context, NivaloUplinkKind kind, const char *payload, size_t length)
{
    Sink *sink = static_cast<Sink *>(context);
    if (sink->refuse) return false;
    V11_CHECK(std::strlen(payload) == length, "length " << length << " for " << payload);
    // As the device does: every admitted message has an envelope that builds.
    V11_CHECK(envelopeLength(payload, length) > 0U, "no envelope for " << payload);
    sink->sent.push_back(Published{kind, std::string(payload, length)});
    return true;
}

// What the service publishes while connected on generation, until nothing is left.
void drain(NivaloReporter &reporter, Sink &sink, uint32_t generation = 1U)
{
    for (int pass = 0; pass < 8; ++pass) reporter.deliver(generation, true, publishTo, &sink);
}

// Events until the outbox refuses one: how many it took.
size_t fillOutbox(NivaloReporter &reporter, const char *name, const char *data, const NivaloReporterSession &session)
{
    size_t admitted = 0U;
    while (admitted <= NivaloReporter::OutboxRecords && reporter.publish(name, data, "info", session)) admitted++;
    return admitted;
}

struct Reading
{
    size_t message;
    int64_t atMs;
    std::string name;
    bool numeric;
    double number;
    std::string raw;
};

std::vector<Reading> readingsOf(const std::vector<Published> &sent)
{
    std::vector<Reading> readings;
    for (size_t message = 0U; message < sent.size(); ++message)
    {
        if (sent[message].kind != NIVALO_UPLINK_TELEMETRY) continue;
        DynamicJsonDocument document(16384);
        V11_CHECK(!deserializeJson(document, sent[message].payload), "telemetry is not JSON: " << sent[message].payload);
        for (JsonObject sample : document["samples"].as<JsonArray>())
        {
            int64_t atMs = 0;
            V11_CHECK(nivaloParseUtc(sample["at"].as<const char *>(), &atMs), "sample time " << sent[message].payload);
            for (JsonObject metric : sample["metrics"].as<JsonArray>())
            {
                Reading reading;
                reading.message = message;
                reading.atMs = atMs;
                reading.name = metric["name"].as<const char *>();
                reading.numeric = metric.containsKey("value");
                reading.number = reading.numeric ? metric["value"].as<double>() : 0.0;
                reading.raw = reading.numeric ? "" : metric["raw"].as<const char *>();
                readings.push_back(reading);
            }
        }
    }
    return readings;
}

size_t countNamed(const std::vector<Reading> &readings, const std::string &name)
{
    size_t count = 0U;
    for (const Reading &reading : readings) count += reading.name == name ? 1U : 0U;
    return count;
}

const Reading *find(const std::vector<Reading> &readings, const std::string &name)
{
    for (const Reading &reading : readings)
        if (reading.name == name) return &reading;
    return NULL;
}

// One variable of each type, as the sketch registers them.
struct Variables
{
    bool on = false;
    int count = 0;
    unsigned int total = 7U;
    long offset = -3L;
    unsigned long uptime = 4000000000UL;
    float level = 0.5f;
    double ratio = 1.25;
    String mode = "idle";
    NivaloSdkRegistry registry;

    Variables()
    {
        V11_CHECK(registry.addVariable("on", &on, NIVALO_VARIABLE_BOOL, NULL) &&
                      registry.addVariable("count", &count, NIVALO_VARIABLE_INT, NULL) &&
                      registry.addVariable("total", &total, NIVALO_VARIABLE_UINT, NULL) &&
                      registry.addVariable("offset", &offset, NIVALO_VARIABLE_LONG, "mm") &&
                      registry.addVariable("uptime", &uptime, NIVALO_VARIABLE_ULONG, "s") &&
                      registry.addVariable("level", &level, NIVALO_VARIABLE_FLOAT, "%") &&
                      registry.addVariable("ratio", &ratio, NIVALO_VARIABLE_DOUBLE, NULL) &&
                      registry.addVariable("mode", &mode, NIVALO_VARIABLE_STRING, NULL),
                  "registration");
    }
};

std::unique_ptr<NivaloReporter> makeReporter()
{
    return std::unique_ptr<NivaloReporter>(new NivaloReporter());
}

// --- Idle, unchanged and changed snapshots --------------------------------------------------

int idleAndChanges()
{
    context() = "idle and changes";
    int checked = 0;
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    // A minute of Nivalo.loop() passes, online, with nothing reported.
    for (uint32_t ms = 0U; ms < 60000U; ms += 250U)
    {
        reporter->service(variables.registry, online(ms));
        reporter->deliver(1U, true, publishTo, &sink);
    }
    V11_CHECK(sink.sent.empty(), "an idle device published " << sink.sent.size());
    checked++;

    // The first snapshot offers every valid variable once, as one sample.
    V11_CHECK(reporter->reportChanges(variables.registry, online(60000U)), "first snapshot");
    drain(*reporter, sink);
    std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 1U && readings.size() == 8U, sink.sent.size() << " messages, " << readings.size());
    const Reading *on = find(readings, "on");
    const Reading *mode = find(readings, "mode");
    const Reading *uptime = find(readings, "uptime");
    const Reading *level = find(readings, "level");
    V11_CHECK(on != NULL && !on->numeric && on->raw == "false", "on");
    V11_CHECK(mode != NULL && !mode->numeric && mode->raw == "idle", "mode");
    V11_CHECK(uptime != NULL && uptime->numeric && uptime->number == 4000000000.0, "uptime");
    V11_CHECK(level != NULL && level->numeric && level->number == 0.5, "level");
    for (const Reading &reading : readings) V11_CHECK(reading.atMs == BaseUtcMs + 60000, reading.name << " time");
    checked++;

    // Unchanged snapshots add nothing.
    sink.sent.clear();
    for (uint32_t ms = 60001U; ms < 60100U; ++ms)
    {
        V11_CHECK(reporter->reportChanges(variables.registry, online(ms)), "unchanged snapshot refused");
        reporter->service(variables.registry, online(ms));
        drain(*reporter, sink);
    }
    V11_CHECK(sink.sent.empty(), "unchanged snapshots published " << sink.sent.size());
    checked++;

    // A change offers only itself; two changes go together.
    variables.count = 5;
    V11_CHECK(reporter->reportChanges(variables.registry, online(61000U)), "changed snapshot");
    variables.mode = "auto";
    variables.level = 0.75f;
    V11_CHECK(reporter->reportChanges(variables.registry, online(61001U)), "changed snapshot");
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 2U && readings.size() == 3U && readings[0].name == "count" &&
                  readings[0].number == 5.0 && readings[0].message == 0U && countNamed(readings, "mode") == 1U &&
                  countNamed(readings, "level") == 1U && readings[1].message == 1U && readings[2].message == 1U,
              sink.sent.size() << " messages, " << readings.size() << " readings");
    checked++;
    return checked;
}

// --- Copied at admission ----------------------------------------------------------------------

int copiedAtAdmission()
{
    context() = "copied at admission";
    int checked = 0;
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->reportChanges(variables.registry, online(0U)), "first snapshot");
    drain(*reporter, sink);
    sink.sent.clear();

    // The String changes after reportChanges() returned, before the service publishes.
    variables.mode = "auto";
    V11_CHECK(reporter->reportChanges(variables.registry, online(10U)), "snapshot");
    variables.mode = "manual";
    char label[16];
    std::snprintf(label, sizeof(label), "%s", "first");
    V11_CHECK(reporter->telemetryRaw("label", label, NULL, online(20U)), "telemetryRaw");
    char note[16];
    std::snprintf(note, sizeof(note), "%s", "opened");
    V11_CHECK(reporter->publish("door", note, "info", online(20U)), "publish");
    std::snprintf(label, sizeof(label), "%s", "second");
    std::snprintf(note, sizeof(note), "%s", "closed");
    reporter->service(variables.registry, online(5020U));
    drain(*reporter, sink);
    std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == 2U && readings[0].name == "mode" && readings[0].raw == "auto" &&
                  readings[1].name == "label" && readings[1].raw == "first",
              readings.size() << " readings");
    V11_CHECK(sink.sent.size() == 3U && sink.sent[1].kind == NIVALO_UPLINK_EVENT &&
                  sink.sent[1].payload.find("\"raw\":\"opened\"") != std::string::npos,
              "event " << (sink.sent.size() > 1U ? sink.sent[1].payload : std::string()));
    checked++;

    // The later value is a change of its own.
    sink.sent.clear();
    V11_CHECK(reporter->reportChanges(variables.registry, online(6000U)), "snapshot");
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == 1U && readings[0].raw == "manual", readings.size() << " readings");
    checked++;
    return checked;
}

// --- A refused snapshot -----------------------------------------------------------------------

int refusedSnapshot()
{
    context() = "refused snapshot";
    int checked = 0;
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->reportChanges(variables.registry, online(0U)), "first snapshot");
    drain(*reporter, sink);
    sink.sent.clear();

    // Events fill the outbox; the service does not publish them yet.
    const size_t filled = fillOutbox(*reporter, "tick", NULL, online(10U));
    V11_CHECK(filled == NivaloReporter::OutboxRecords, filled << " events filled the outbox");
    variables.count = 1;
    V11_CHECK(!reporter->reportChanges(variables.registry, online(20U)), "a snapshot was admitted to a full outbox");
    variables.count = 2;
    // Before the backoff: nothing.
    reporter->service(variables.registry, online(500U));
    drain(*reporter, sink);
    V11_CHECK(sink.sent.size() == filled && readingsOf(sink.sent).empty(), sink.sent.size() << " published");
    sink.sent.clear();
    // After it: the latest value, once, stamped when it was read.
    for (uint32_t ms = 1020U; ms < 70000U; ms += 100U)
    {
        reporter->service(variables.registry, online(ms));
        drain(*reporter, sink);
    }
    std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 1U && readings.size() == 1U && readings[0].name == "count" &&
                  readings[0].number == 2.0 && readings[0].atMs == BaseUtcMs + 1020,
              sink.sent.size() << " messages, " << readings.size() << " readings");
    checked++;

    // Offline: refused, and the latest value follows once the session is usable again.
    sink.sent.clear();
    variables.count = 3;
    V11_CHECK(!reporter->reportChanges(variables.registry, offline(70000U)), "an offline snapshot was admitted");
    variables.count = 4;
    for (uint32_t ms = 70000U; ms < 90000U; ms += 100U)
    {
        reporter->service(variables.registry, offline(ms));
        drain(*reporter, sink);
    }
    V11_CHECK(sink.sent.empty(), "published while offline");
    for (uint32_t ms = 90000U; ms < 120000U; ms += 100U)
    {
        reporter->service(variables.registry, online(ms));
        drain(*reporter, sink);
    }
    readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == 1U && readings[0].name == "count" && readings[0].number == 4.0,
              readings.size() << " readings");
    checked++;

    // Offline telemetry, events and state are refused, with no backlog.
    sink.sent.clear();
    V11_CHECK(!reporter->telemetry("level", 1.0, NULL, offline(130000U)) &&
                  !reporter->publish("tick", NULL, "info", offline(130000U)) &&
                  !reporter->state("mode", "\"auto\"", offline(130000U)) &&
                  !reporter->logToConsole("hello", "info", offline(130000U)),
              "admitted offline");
    for (uint32_t ms = 130000U; ms < 140000U; ms += 100U)
    {
        reporter->service(variables.registry, online(ms));
        drain(*reporter, sink);
    }
    V11_CHECK(sink.sent.empty(), "an offline call was published later");
    checked++;
    return checked;
}

// --- Telemetry and snapshots never share a message -------------------------------------------

int separateMessages()
{
    context() = "separate messages";
    int checked = 0;
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->telemetry("temperature", 21.5, "C", online(100U)), "telemetry");
    V11_CHECK(reporter->reportChanges(variables.registry, online(100U)), "snapshot");
    V11_CHECK(reporter->telemetry("temperature", 21.75, "C", online(101U)), "telemetry");
    reporter->service(variables.registry, online(6000U));
    drain(*reporter, sink);
    const std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 3U && readings.size() == 10U, sink.sent.size() << " messages, " << readings.size());
    for (const Reading &reading : readings)
    {
        const bool telemetry = reading.name == "temperature";
        V11_CHECK(telemetry ? reading.message != 1U : reading.message == 1U, reading.name << " in message " << reading.message);
    }
    V11_CHECK(readings.front().number == 21.5 && readings.front().atMs == BaseUtcMs + 100 &&
                  readings.back().number == 21.75 && readings.back().atMs == BaseUtcMs + 101,
              "telemetry order or time");
    checked++;
    return checked;
}

// --- Batch limits ----------------------------------------------------------------------------

int batchLimits()
{
    context() = "batch limits";
    int checked = 0;
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    // Eight samples: posted at once, in order.
    for (int index = 0; index < 8; ++index)
        V11_CHECK(reporter->telemetry("level", index, NULL, online(10U * (uint32_t)index)), "reading " << index);
    drain(*reporter, sink);
    std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 1U && readings.size() == 8U, sink.sent.size() << " messages, " << readings.size());
    for (size_t index = 0U; index < readings.size(); ++index)
        V11_CHECK(readings[index].number == (double)index && readings[index].atMs == BaseUtcMs + 10 * (int64_t)index,
                  "reading " << index);
    checked++;

    // The same millisecond is one sample; a name it already has opens the next message; the last
    // reading waits FlushAfterMs.
    sink.sent.clear();
    V11_CHECK(reporter->telemetry("a", 1.0, NULL, online(200U)) && reporter->telemetry("b", 2.0, NULL, online(200U)) &&
                  reporter->telemetry("a", 3.0, NULL, online(200U)),
              "same millisecond");
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 1U && readings.size() == 2U && readings[0].name == "a" && readings[0].number == 1.0 &&
                  readings[1].name == "b",
              sink.sent.size() << " messages, " << readings.size());
    reporter->service(variables.registry, online(5199U));
    drain(*reporter, sink);
    V11_CHECK(sink.sent.size() == 1U, "posted before FlushAfterMs");
    reporter->service(variables.registry, online(5200U));
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 2U && readings.size() == 3U && readings[2].name == "a" && readings[2].number == 3.0 &&
                  readings[2].atMs == BaseUtcMs + 200,
              sink.sent.size() << " messages");
    checked++;

    // The byte limit: long text readings fill messages and none is lost or repeated.
    sink.sent.clear();
    const std::string text(500U, 'x');
    for (int index = 0; index < 12; ++index)
    {
        const std::string raw = std::to_string(index) + text;
        V11_CHECK(reporter->telemetryRaw("note", raw.c_str(), NULL, online(10000U + (uint32_t)index)), "note " << index);
        drain(*reporter, sink);
    }
    reporter->service(variables.registry, online(20000U));
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() >= 3U && readings.size() == 12U, sink.sent.size() << " messages, " << readings.size());
    for (size_t index = 0U; index < readings.size(); ++index)
        V11_CHECK(readings[index].raw == std::to_string(index) + text, "note " << index);
    for (const Published &message : sink.sent)
        V11_CHECK(message.payload.size() <= NivaloTelemetryBatch::PayloadCapacity, "payload " << message.payload.size());
    checked++;

    // A full outbox keeps the batch: no reading lost or repeated, the next one refused.
    sink.sent.clear();
    const size_t filled = fillOutbox(*reporter, "tick", NULL, online(30000U));
    V11_CHECK(filled > 0U, "no event admitted");
    for (int index = 0; index < 8; ++index)
        V11_CHECK(reporter->telemetry("level", index, NULL, online(30010U + (uint32_t)index)), "reading " << index);
    V11_CHECK(!reporter->telemetry("level", 8.0, NULL, online(30100U)), "a reading past the limit was admitted");
    reporter->service(variables.registry, online(40000U));
    drain(*reporter, sink);
    reporter->service(variables.registry, online(40001U));
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == filled + 1U && readings.size() == 8U, sink.sent.size() << " messages, " << readings.size());
    for (size_t index = 0U; index < readings.size(); ++index)
        V11_CHECK(readings[index].number == (double)index, "reading " << index);
    checked++;
    return checked;
}

// --- Identity --------------------------------------------------------------------------------

int identityChange()
{
    context() = "identity change";
    int checked = 0;
    Variables variables;
    // Empty text is a value too: offered again on a new identity.
    variables.mode = "";
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->reportChanges(variables.registry, online(0U, 1U)), "first snapshot");
    drain(*reporter, sink, 1U);
    V11_CHECK(readingsOf(sink.sent).size() == 8U, "first snapshot");
    sink.sent.clear();

    // Admitted on identity 1: a pending reading, an event, a state and a refused snapshot's retry.
    V11_CHECK(reporter->telemetry("pressure", 1.0, NULL, online(10U, 1U)), "telemetry");
    V11_CHECK(reporter->publish("tick", NULL, "info", online(10U, 1U)), "event");
    V11_CHECK(reporter->state("mode", "\"auto\"", online(10U, 1U)), "state");
    variables.count = 9;
    V11_CHECK(!reporter->reportChanges(variables.registry, offline(10U, 1U)), "offline snapshot");
    // The service is on identity 2 before the sketch has seen it: nothing of identity 1 goes out.
    drain(*reporter, sink, 2U);
    V11_CHECK(sink.sent.empty(), "identity 1's messages published on identity 2");
    checked++;

    // The sketch sees identity 2: the pending reading and the retry are dropped.
    for (uint32_t ms = 20U; ms < 40000U; ms += 100U)
    {
        reporter->service(variables.registry, online(ms, 2U));
        drain(*reporter, sink, 2U);
    }
    V11_CHECK(sink.sent.empty(), "identity 1's pending reading or retry was sent on identity 2");
    checked++;

    // Its first snapshot offers every variable again.
    V11_CHECK(reporter->reportChanges(variables.registry, online(40000U, 2U)), "snapshot on identity 2");
    drain(*reporter, sink, 2U);
    const std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 1U && readings.size() == 8U && countNamed(readings, "pressure") == 0U &&
                  find(readings, "count") != NULL && find(readings, "count")->number == 9.0,
              sink.sent.size() << " messages, " << readings.size() << " readings");
    checked++;
    return checked;
}

// reportChanges() in setup(), before the first device start: the values go once online.
int beforeFirstStart()
{
    context() = "before the first start";
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(!reporter->reportChanges(variables.registry, offline(0U, 0U)), "admitted before the first start");
    variables.count = 3;
    for (uint32_t ms = 0U; ms < 20000U; ms += 100U)
    {
        reporter->service(variables.registry, offline(ms, 0U));
        drain(*reporter, sink, 0U);
    }
    V11_CHECK(sink.sent.empty(), "published before the first start");
    for (uint32_t ms = 20000U; ms < 60000U; ms += 100U)
    {
        reporter->service(variables.registry, online(ms, 1U));
        drain(*reporter, sink, 1U);
    }
    const std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 1U && readings.size() == 8U && find(readings, "count") != NULL &&
                  find(readings, "count")->number == 3.0,
              sink.sent.size() << " messages, " << readings.size() << " readings");
    return 1;
}

// --- Literal text, structured data and a refused publish ---------------------------------------

int eventsAndState()
{
    context() = "events and state";
    int checked = 0;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->logToConsole("null", "info", online(0U)) && reporter->logToConsole("42", "warning", online(0U)) &&
                  reporter->publish("button", "{\"pressed\":true}", "info", online(0U)) &&
                  reporter->publish("note", "pressed", "info", online(0U)),
              "admitted");
    drain(*reporter, sink);
    V11_CHECK(sink.sent.size() == 4U, sink.sent.size() << " published");
    if (sink.sent.size() == 4U)
    {
        DynamicJsonDocument document(1024);
        V11_CHECK(!deserializeJson(document, sink.sent[0].payload) && document["name"] == "log" &&
                      document["raw"].is<const char *>() && document["raw"] == "null" && !document.containsKey("data"),
                  sink.sent[0].payload);
        V11_CHECK(!deserializeJson(document, sink.sent[1].payload) && document["raw"] == "42" &&
                      document["severity"] == "warning",
                  sink.sent[1].payload);
        V11_CHECK(!deserializeJson(document, sink.sent[2].payload) && document["data"]["pressed"] == true &&
                      !document.containsKey("raw"),
                  sink.sent[2].payload);
        V11_CHECK(!deserializeJson(document, sink.sent[3].payload) && document["raw"] == "pressed" &&
                      !document.containsKey("data"),
                  sink.sent[3].payload);
    }
    checked++;

    // Refused with room to spare, and nothing queued.
    sink.sent.clear();
    V11_CHECK(!reporter->state("mode", "auto", online(0U)), "state that is not JSON was admitted");
    V11_CHECK(!reporter->logToConsole(NULL, "info", online(0U)), "no text was admitted");
    drain(*reporter, sink);
    V11_CHECK(sink.sent.empty(), "a refused call was published");
    checked++;

    // A message the service cannot publish stays first; nothing is dropped while disconnected.
    V11_CHECK(reporter->publish("first", NULL, "info", online(10U)) &&
                  reporter->state("mode", "\"auto\"", online(10U)) && reporter->publish("third", NULL, "info", online(10U)),
              "admitted");
    sink.refuse = true;
    drain(*reporter, sink);
    sink.refuse = false;
    reporter->deliver(1U, false, publishTo, &sink);
    V11_CHECK(sink.sent.empty(), "published while refused or disconnected");
    drain(*reporter, sink);
    V11_CHECK(sink.sent.size() == 3U && sink.sent[0].payload.find("\"first\"") != std::string::npos &&
                  sink.sent[1].kind == NIVALO_UPLINK_STATE && sink.sent[2].payload.find("\"third\"") != std::string::npos,
              sink.sent.size() << " published");
    checked++;
    return checked;
}

// --- A snapshot larger than one message ------------------------------------------------------

int largeSnapshot()
{
    context() = "large snapshot";
    int checked = 0;
    String texts[NIVALO_MAX_REGISTERED_VARIABLES];
    NivaloSdkRegistry registry;
    for (size_t index = 0U; index < NIVALO_MAX_REGISTERED_VARIABLES; ++index)
    {
        texts[index] = std::string(400U, (char)('a' + index)).c_str();
        const std::string name = "text" + std::to_string(index);
        V11_CHECK(registry.addVariable(name.c_str(), &texts[index], NIVALO_VARIABLE_STRING, NULL), name);
    }
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    // Room for one message: part goes now, the rest once the outbox has room, every value once.
    for (int index = 0; index < 3; ++index) V11_CHECK(reporter->publish("tick", NULL, "info", online(0U)), "event");
    V11_CHECK(!reporter->reportChanges(registry, online(10U)), "a partial snapshot reported success");
    for (uint32_t ms = 10U; ms < 40000U; ms += 100U)
    {
        drain(*reporter, sink);
        reporter->service(registry, online(ms));
    }
    drain(*reporter, sink);
    std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == NIVALO_MAX_REGISTERED_VARIABLES && readings.front().atMs == BaseUtcMs + 10,
              readings.size() << " readings");
    for (size_t index = 0U; index < NIVALO_MAX_REGISTERED_VARIABLES; ++index)
    {
        // The part sent now is stamped now; the rest when the retry reads it.
        const std::string name = "text" + std::to_string(index);
        const Reading *reading = find(readings, name);
        V11_CHECK(countNamed(readings, name) == 1U && reading != NULL && reading->raw == texts[index].c_str() &&
                      (reading->message == readings.front().message ? reading->atMs == BaseUtcMs + 10
                                                                    : reading->atMs > BaseUtcMs + 10),
                  name);
    }
    for (const Published &message : sink.sent)
        V11_CHECK(message.payload.size() <= NivaloTelemetryBatch::PayloadCapacity, "payload " << message.payload.size());
    checked++;

    // One value that cannot fit a message even alone: the others still go, once.
    sink.sent.clear();
    texts[3] = std::string(NivaloV11::MaxRawBytes, '\x01').c_str();
    texts[5] = "short";
    V11_CHECK(!reporter->reportChanges(registry, online(50000U)), "an unsendable value reported success");
    for (uint32_t ms = 50000U; ms < 90000U; ms += 100U)
    {
        drain(*reporter, sink);
        reporter->service(registry, online(ms));
    }
    readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == 1U && readings[0].name == "text5" && readings[0].raw == "short",
              readings.size() << " readings");
    checked++;
    return checked;
}

// --- Two threads -----------------------------------------------------------------------------

int twoThreads()
{
    context() = "two threads";
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    const int Events = 3000;
    std::atomic<bool> done{false};
    std::vector<std::string> sent;
    std::vector<std::string> lines;
    NivaloLogLines logLines;
    std::thread service([&]() {
        Sink sink;
        NivaloLogLine line;
        for (;;)
        {
            const bool finished = done.load(std::memory_order_acquire);
            reporter->deliver(1U, true, publishTo, &sink);
            while (logLines.take(&line)) lines.push_back(line.text);
            if (finished) break;
        }
        // What the outbox still holds (up to OutboxRecords), however many passes that takes.
        while (reporter->waiting()) reporter->deliver(1U, true, publishTo, &sink);
        for (const Published &message : sink.sent) sent.push_back(message.payload);
    });
    for (int index = 0; index < Events; ++index)
    {
        const std::string data = "{\"i\":" + std::to_string(index) + "}";
        while (!reporter->publish("count", data.c_str(), "info", online(0U))) std::this_thread::yield();
        logLines.post(("line " + std::to_string(index)).c_str());
    }
    done.store(true, std::memory_order_release);
    service.join();
    V11_CHECK(sent.size() == (size_t)Events, sent.size() << " published");
    for (size_t index = 0U; index < sent.size(); ++index)
    {
        const std::string expected =
            "{\"name\":\"count\",\"severity\":\"info\",\"data\":{\"i\":" + std::to_string(index) + "}}";
        if (sent[index] != expected)
        {
            V11_CHECK(false, "message " << index << ": " << sent[index]);
            break;
        }
    }
    // Lines may be dropped when the queue is full, never altered or reordered.
    int last = -1;
    for (const std::string &line : lines)
    {
        int number = -1;
        V11_CHECK(std::sscanf(line.c_str(), "line %d", &number) == 1 && number > last && line == "line " + std::to_string(number),
                  "line " << line);
        last = number;
    }
    return 1;
}

// --- A write MQTT did not take ------------------------------------------------------------------

int failedWrite()
{
    context() = "failed write";
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->reportChanges(variables.registry, online(0U)), "first snapshot");
    V11_CHECK(reporter->telemetry("pressure", 1013.25, "hPa", online(0U)), "reading");
    reporter->service(variables.registry, online(5000U));
    // Every write fails: both messages stay.
    sink.refuse = true;
    drain(*reporter, sink);
    // Nothing changed: the snapshot adds nothing, as its values are queued.
    V11_CHECK(reporter->reportChanges(variables.registry, online(6000U)), "unchanged snapshot refused");
    drain(*reporter, sink);
    sink.refuse = false;
    for (uint32_t ms = 6000U; ms < 20000U; ms += 100U)
    {
        reporter->service(variables.registry, online(ms));
        drain(*reporter, sink);
    }
    const std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 2U && readings.size() == 9U && countNamed(readings, "pressure") == 1U &&
                  countNamed(readings, "mode") == 1U,
              sink.sent.size() << " messages, " << readings.size() << " readings");
    return 1;
}

// --- The protocol's limits, envelope included ---------------------------------------------------

std::string zeros(size_t count)
{
    std::string array = "[";
    for (size_t index = 0U; index < count; ++index) array += index == 0U ? "0" : ",0";
    return array + "]";
}

int envelopeLimits()
{
    context() = "envelope limits";
    int checked = 0;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    // 191 zeros are 192 values, as the data alone may be; with the event and its envelope the
    // message has 200: refused, never queued.
    V11_CHECK(!reporter->publish("zeros", zeros(191).c_str(), "info", online(0U)), "191 zeros admitted");
    drain(*reporter, sink);
    V11_CHECK(sink.sent.empty(), "an oversize event was queued");
    checked++;

    // Admitted exactly when the device's envelope builds, at the boundary and around it.
    for (size_t count = 178U; count <= 192U; ++count)
    {
        const std::string data = zeros(count);
        char payload[NivaloTelemetryBatch::PayloadCapacity + 1U];
        const size_t eventLength = nivaloEventPayload("zeros", "info", data.c_str(), NULL, payload, sizeof(payload));
        const bool eventFits = eventLength > 0U && envelopeLength(payload, eventLength) > 0U;
        const size_t stateLength = nivaloStatePayload("zeros", data.c_str(), payload, sizeof(payload));
        const bool stateFits = stateLength > 0U && envelopeLength(payload, stateLength) > 0U;
        V11_CHECK(reporter->publish("zeros", data.c_str(), "info", online(0U)) == eventFits, count << " zeros, event");
        V11_CHECK(reporter->state("zeros", data.c_str(), online(0U)) == stateFits, count << " zeros, state");
        drain(*reporter, sink);
    }
    V11_CHECK(sink.sent.size() >= 2U && sink.sent.size() < 30U, sink.sent.size() << " published");
    // Data nested deeper than the envelope leaves room for is refused too, never sent as text.
    sink.sent.clear();
    V11_CHECK(reporter->publish("deep", "[[[[[[0]]]]]]", "info", online(0U)), "six levels refused");
    V11_CHECK(!reporter->publish("deep", "[[[[[[[0]]]]]]]", "info", online(0U)), "seven levels admitted");
    drain(*reporter, sink);
    V11_CHECK(sink.sent.size() == 1U && sink.sent[0].payload.find("\"data\":[[[[[[0]]]]]]") != std::string::npos,
              sink.sent.size() << " published");
    checked++;

    // The check is the envelope build's own, at the depth, value and byte boundaries.
    std::vector<std::string> payloads;
    for (int levels = 5; levels <= 8; ++levels)
        payloads.push_back("{\"a\":" + std::string(levels, '[') + "0" + std::string(levels, ']') + "}");
    for (size_t count = 180U; count <= 192U; ++count) payloads.push_back("{\"a\":" + zeros(count) + "}");
    for (size_t bytes = 2850U; bytes <= 2950U; ++bytes) payloads.push_back("{\"a\":\"" + std::string(bytes, 'x') + "\"}");
    size_t fitting = 0U;
    for (const std::string &candidate : payloads)
    {
        const bool fits = nivaloUplinkFits(candidate.c_str(), candidate.size());
        fitting += fits ? 1U : 0U;
        V11_CHECK(fits == (envelopeLength(candidate.c_str(), candidate.size()) > 0U),
                  "fits " << fits << " for " << candidate.size() << " bytes: " << candidate.substr(0, 40));
    }
    V11_CHECK(fitting > 0U && fitting < payloads.size(), fitting << " of " << payloads.size() << " fit");
    checked++;

    // The largest telemetry batches fit: the most readings, and the most bytes.
    NivaloTelemetryBatch readings;
    const std::string unit(NivaloV11::MaxUnitBytes, 'u');
    for (unsigned sample = 0U; sample < NivaloV11::MaxSamples; ++sample)
    {
        readings.beginSample(BaseUtcMs + sample);
        for (unsigned metric = 0U; metric < NivaloV11::MaxReadings / NivaloV11::MaxSamples; ++metric)
            readings.addValue(("m" + std::to_string(metric)).c_str(), -1.0e-300, unit.c_str());
    }
    NivaloTelemetryBatch bytes;
    for (unsigned sample = 0U; sample < NivaloV11::MaxSamples; ++sample)
    {
        bytes.beginSample(BaseUtcMs + sample);
        bytes.addRaw(std::string(NivaloV11::MaxNameLength, 'n').c_str(), std::string(340U, '"').c_str(), unit.c_str());
    }
    size_t length = 0U;
    const char *payload = readings.payload(&length);
    V11_CHECK(readings.readings() == NivaloV11::MaxReadings && nivaloUplinkFits(payload, length) &&
                  envelopeLength(payload, length) > 0U,
              readings.readings() << " readings, " << length << " bytes");
    payload = bytes.payload(&length);
    V11_CHECK(length > NivaloTelemetryBatch::PayloadCapacity - 400U && nivaloUplinkFits(payload, length) &&
                  envelopeLength(payload, length) > 0U,
              bytes.readings() << " readings, " << length << " bytes");
    checked++;
    return checked;
}

// --- Messages of every length (nivalo-esp32#190) -----------------------------------------------------

// The outbox keeps each message at its real length: states and events of every length up to the largest
// message, admitted while the service publishes a few now and then, each come out once, whole and in order; one
// the full outbox refuses is admitted once the service has made room.
int everyLength()
{
    context() = "messages of every length";
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(reporter->reportChanges(variables.registry, online(0U)), "first snapshot");
    drain(*reporter, sink);
    sink.sent.clear();
    std::vector<std::string> expected;
    size_t refusals = 0U;
    static char payload[NivaloTelemetryBatch::PayloadCapacity + 1U];
    for (size_t length = 1U; length <= NivaloTelemetryBatch::PayloadCapacity; length += length < 1100U ? 1U : 7U)
    {
        // A state of a string value, or an event of raw text, of length bytes either way.
        const bool asState = length % 3U != 0U || length > NivaloV11::MaxEventRawBytes;
        const std::string text(length, static_cast<char>('a' + length % 26U));
        const std::string value = '"' + text + '"';
        const size_t built = asState ? nivaloStatePayload("s", value.c_str(), payload, sizeof(payload))
                                     : nivaloEventPayload("log", "info", NULL, text.c_str(), payload, sizeof(payload));
        // Over the protocol's limits: refused, as before, and not this test's.
        if (built == 0U || !nivaloUplinkFits(payload, built)) continue;
        const auto admit = [&]() {
            return asState ? reporter->state("s", value.c_str(), online(10U))
                           : reporter->logToConsole(text.c_str(), "info", online(10U));
        };
        if (!admit())
        {
            refusals++;
            drain(*reporter, sink);
            V11_CHECK(admit(), "a message of " << built << " bytes refused by an emptied outbox");
        }
        expected.push_back(std::string(payload, built));
        if (length % 5U == 0U) reporter->deliver(1U, true, publishTo, &sink);
    }
    drain(*reporter, sink);
    bool same = refusals > 0U && expected.size() > 1000U && sink.sent.size() == expected.size();
    for (size_t i = 0U; same && i < expected.size(); ++i) same = sink.sent[i].payload == expected[i];
    V11_CHECK(same, sink.sent.size() << " published of " << expected.size() << ", " << refusals << " refusals");
    return 1;
}

// --- A refused reading leaves nothing behind -------------------------------------------------------

int refusedReading()
{
    context() = "refused reading";
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    // A full outbox: the batch cannot be posted meanwhile.
    V11_CHECK(fillOutbox(*reporter, "tick", NULL, online(0U)) > 0U, "no event admitted");
    const std::string text(390U, 'x');
    for (uint32_t ms = 950U; ms <= 1000U; ms += 10U)
        V11_CHECK(reporter->telemetryRaw("note", text.c_str(), NULL, online(ms)), "note at " << ms);
    // At 1200 ms its sample opens, the reading does not fit and the batch cannot go: refused.
    V11_CHECK(!reporter->telemetryRaw("note", text.c_str(), NULL, online(1200U)), "a reading past the bytes admitted");
    // The clock steps back 200 ms: a reading at 1000 ms is of the sample at 1000 ms.
    V11_CHECK(reporter->telemetry("level", 1.0, NULL, online(1000U)), "reading at 1000 ms");
    for (uint32_t ms = 1000U; ms < 8000U; ms += 100U)
    {
        drain(*reporter, sink);
        reporter->service(variables.registry, online(ms));
    }
    const std::vector<Reading> readings = readingsOf(sink.sent);
    const Reading *level = find(readings, "level");
    V11_CHECK(readings.size() == 7U && level != NULL && level->atMs == BaseUtcMs + 1000,
              readings.size() << " readings, level at " << (level != NULL ? level->atMs - BaseUtcMs : -1));
    for (const Reading &reading : readings) V11_CHECK(reading.atMs <= BaseUtcMs + 1000, reading.name << " stamped later");
    return 1;
}

// #65: after the refused sample is dropped, the sample at 1000 ms is open again with its own time,
// so a reading at 1000 ms keeps the batch's last time at 1000 ms and a later one at 1100 ms opens
// its own sample instead of being refused.
int refusedReadingKeepsLastTime()
{
    context() = "refused reading, then later readings";
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    V11_CHECK(fillOutbox(*reporter, "tick", NULL, online(0U)) > 0U, "no event admitted");
    const std::string text(380U, 'x');
    for (uint32_t ms = 950U; ms <= 1000U; ms += 10U)
        V11_CHECK(reporter->telemetryRaw("note", text.c_str(), NULL, online(ms)), "note at " << ms);
    V11_CHECK(!reporter->telemetryRaw("note", std::string(390U, 'y').c_str(), NULL, online(1200U)),
              "a reading past the bytes admitted");
    V11_CHECK(reporter->telemetry("level", 1.0, NULL, online(1000U)), "reading at 1000 ms");
    V11_CHECK(reporter->telemetry("level", 2.0, NULL, online(1100U)), "reading at 1100 ms refused");
    for (uint32_t ms = 1100U; ms < 8000U; ms += 100U)
    {
        drain(*reporter, sink);
        reporter->service(variables.registry, online(ms));
    }
    const std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == 8U && countNamed(readings, "level") == 2U && readings.back().name == "level" &&
                  readings.back().number == 2.0 && readings.back().atMs == BaseUtcMs + 1100 &&
                  readings[readings.size() - 2U].atMs == BaseUtcMs + 1000,
              readings.size() << " readings");
    return 1;
}

// --- No String copies; a String without a buffer --------------------------------------------------

int noCopies()
{
    context() = "no copies";
    int checked = 0;
    Variables variables;
    variables.mode = std::string(300U, 'm').c_str();
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    // Any copy from text would fail now, and every copy is counted: there are none.
    const long before = String::copies().load();
    String::assignmentsBeforeFailure() = 0;
    const bool first = reporter->reportChanges(variables.registry, online(0U));
    variables.count = 2;
    const bool changed = reporter->reportChanges(variables.registry, online(10U));
    const bool unchanged = reporter->reportChanges(variables.registry, online(20U));
    const long copies = String::copies().load() - before;
    const int armed = String::assignmentsBeforeFailure();
    String::assignmentsBeforeFailure() = -1;
    V11_CHECK(first && changed && unchanged && copies == 0L && armed == 0,
              "snapshots: " << first << changed << unchanged << ", " << copies << " String copies");
    drain(*reporter, sink);
    const std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 2U && readings.size() == 9U && find(readings, "mode") != NULL &&
                  find(readings, "mode")->raw == std::string(300U, 'm'),
              sink.sent.size() << " messages, " << readings.size() << " readings");
    checked++;

    // Two values whose digests begin alike are still a change: the whole digest is compared.
    std::map<uint32_t, int> seen;
    int from = -1;
    int to = -1;
    for (int value = 0; to < 0 && value < 1000000; ++value)
    {
        const std::string text = std::to_string(value);
        unsigned char digest[32];
        V11_CHECK(nivaloSha256(text.c_str(), text.size(), digest),
                  "sha256");
        const uint32_t prefix = (uint32_t)digest[0] << 16 | (uint32_t)digest[1] << 8 | digest[2];
        const std::map<uint32_t, int>::const_iterator match = seen.find(prefix);
        if (match != seen.end())
        {
            from = match->second;
            to = value;
        }
        seen[prefix] = value;
    }
    sink.sent.clear();
    variables.count = from;
    V11_CHECK(from >= 0 && reporter->reportChanges(variables.registry, online(30U)), "snapshot of " << from);
    variables.count = to;
    V11_CHECK(reporter->reportChanges(variables.registry, online(40U)), "snapshot of " << to);
    drain(*reporter, sink);
    V11_CHECK(readingsOf(sink.sent).size() == 2U && readingsOf(sink.sent)[1].number == (double)to,
              from << " then " << to << ": " << readingsOf(sink.sent).size() << " readings");
    checked++;

    // A String without a buffer (moved from, or an allocation that failed): skipped, never read.
    Variables others;
    std::unique_ptr<NivaloReporter> second = makeReporter();
    sink.sent.clear();
    others.mode.invalidate();
    V11_CHECK(second->reportChanges(others.registry, online(0U)), "snapshot with a String without a buffer");
    drain(*second, sink);
    V11_CHECK(readingsOf(sink.sent).size() == 7U && countNamed(readingsOf(sink.sent), "mode") == 0U,
              readingsOf(sink.sent).size() << " readings");
    double number = 0.0;
    String raw;
    V11_CHECK(!others.registry.readVariable(7U, &number, &raw), "the device's read took a String without a buffer");
    others.mode = "auto";
    sink.sent.clear();
    V11_CHECK(second->reportChanges(others.registry, online(10U)), "snapshot");
    drain(*second, sink);
    V11_CHECK(readingsOf(sink.sent).size() == 1U && readingsOf(sink.sent)[0].raw == "auto", "mode once it has a buffer");
    checked++;
    return checked;
}

// --- Sleep (protocol v1.2 section 8.5) ------------------------------------------------------------

NivaloReporterSession welcomedOnline(uint32_t ms, uint32_t welcomes)
{
    NivaloReporterSession session = online(ms);
    session.welcomes = welcomes;
    return session;
}

int sleepHold()
{
    context() = "sleep: the beginner's loop reports and asks to sleep on every pass";
    int checked = 0;
    {
        Variables variables;
        std::unique_ptr<NivaloReporter> reporter = makeReporter();
        Sink sink;
        // The first pass is offline: the reading is refused, the request starts with nothing to wait for.
        reporter->service(variables.registry, offline(0U));
        V11_CHECK(!reporter->telemetry("t", 21.5, "C", offline(0U)), "a reading taken offline");
        reporter->sleepCalled(true, offline(0U));
        V11_CHECK(!reporter->sleepHeld(0U), "held with nothing reported");
        // Online, after the connection's first welcome: the snapshot follows it, and holds the sleep poll until it
        // is delivered.
        V11_CHECK(reporter->sleepHeld(1U), "the snapshot after the first welcome didn't hold before it was taken");
        reporter->service(variables.registry, welcomedOnline(1000U, 1U));
        V11_CHECK(reporter->telemetry("t", 21.5, "C", welcomedOnline(1000U, 1U)), "the reading");
        reporter->sleepCalled(false, welcomedOnline(1000U, 1U));
        V11_CHECK(reporter->sleepHeld(1U), "the snapshot didn't hold before it was delivered");
        // Delivered: the snapshot, and the reading this pass's call posted.
        reporter->deliver(1U, true, publishTo, &sink);
        V11_CHECK(sink.sent.size() == 2U && !reporter->sleepHeld(1U), "held after both were out");
        // Later passes post their reading at once, and never hold the board before it is delivered.
        for (uint32_t ms = 1250U; ms < 3000U; ms += 250U)
        {
            reporter->service(variables.registry, welcomedOnline(ms, 1U));
            V11_CHECK(reporter->telemetry("t", 21.5 + ms, "C", welcomedOnline(ms, 1U)), "reading at " << ms);
            reporter->sleepCalled(false, welcomedOnline(ms, 1U));
            V11_CHECK(!reporter->sleepHeld(1U), "held by the reading at " << ms);
            reporter->deliver(1U, true, publishTo, &sink);
        }
        // Each call posted its reading at once (no 5 s wait for company): every one is out.
        const std::vector<Reading> readings = readingsOf(sink.sent);
        V11_CHECK(countNamed(readings, "t") == 8U, countNamed(readings, "t") << " readings of t");
        checked++;
    }
    context() = "sleep: the request's first call posts the pending batch at once and waits for it";
    {
        Variables variables;
        std::unique_ptr<NivaloReporter> reporter = makeReporter();
        Sink sink;
        reporter->service(variables.registry, welcomedOnline(0U, 1U));
        drain(*reporter, sink);
        sink.sent.clear();
        V11_CHECK(!reporter->sleepHeld(1U), "held after the snapshot was out");
        V11_CHECK(reporter->telemetry("t", 1.0, "C", welcomedOnline(100U, 1U)), "the reading");
        reporter->sleepCalled(true, welcomedOnline(100U, 1U));
        V11_CHECK(reporter->sleepHeld(1U), "the request's reading didn't hold the sleep poll");
        drain(*reporter, sink);
        V11_CHECK(sink.sent.size() == 1U && !reporter->sleepHeld(1U), "the reading wasn't posted at once");
        checked++;
    }
    context() = "sleep: a full outbox: the request's batch waits for room, and the sleep poll for it";
    {
        Variables variables;
        std::unique_ptr<NivaloReporter> reporter = makeReporter();
        Sink sink;
        reporter->service(variables.registry, welcomedOnline(0U, 1U));
        drain(*reporter, sink);
        V11_CHECK(fillOutbox(*reporter, "e", "1", welcomedOnline(10U, 1U)) > 0U, "no event admitted");
        V11_CHECK(reporter->telemetry("t", 1.0, "C", welcomedOnline(20U, 1U)), "the reading");
        reporter->sleepCalled(true, welcomedOnline(20U, 1U));
        V11_CHECK(reporter->sleepHeld(1U), "not held by a batch without room");
        drain(*reporter, sink);
        V11_CHECK(reporter->sleepHeld(1U), "the batch that waits for room didn't hold");
        reporter->service(variables.registry, welcomedOnline(30U, 1U));
        V11_CHECK(reporter->sleepHeld(1U), "the posted batch didn't hold before it was delivered");
        drain(*reporter, sink);
        V11_CHECK(!reporter->sleepHeld(1U) && countNamed(readingsOf(sink.sent), "t") == 1U, "the batch");
        checked++;
    }
    return checked;
}

void randomBytes(uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)(i * 37U + 11U);
}

// The service's store for what the outbox couldn't deliver (Nivalo.cpp, Service::storeUndelivered()).
bool keepInSpool(void *context, const char *name, const double *value, const char *raw, const char *unit,
                 int64_t atUtcMs)
{
    return static_cast<NivaloSpool *>(context)->store(name, value, raw, unit, atUtcMs, 90000);
}

int undeliveredBeforeSleep()
{
    context() = "sleep: readings accepted while connected, the connection gone, the sleep at the minute: the next "
                "start sends them";
    const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
    int checked = 0;
    FlashModel flash(32U);
    {
        NivaloSpool spool;
        spool.useFlash(&flash);
        spool.begin(DeviceId, nullptr, nullptr);
        V11_CHECK(spool.offered(), "the store isn't open");
        Variables variables;
        std::unique_ptr<NivaloReporter> reporter = makeReporter();
        Sink sink;
        reporter->service(variables.registry, welcomedOnline(0U, 1U));
        drain(*reporter, sink);
        sink.sent.clear();
        // Accepted while connected: a reading, the request, an event, a reading after it.
        V11_CHECK(reporter->telemetry("t", 21.5, "C", welcomedOnline(1000U, 1U)), "the first reading");
        reporter->sleepCalled(true, welcomedOnline(1000U, 1U));
        V11_CHECK(reporter->publish("door", "1", "info", welcomedOnline(1500U, 1U)), "the event");
        V11_CHECK(reporter->telemetryRaw("mode", "eco", NULL, welcomedOnline(2000U, 1U)), "the second reading");
        reporter->sleepCalled(false, welcomedOnline(2000U, 1U));
        // The connection is gone before the service delivered any of them; the minute passes; the board sleeps.
        reporter->deliver(1U, false, publishTo, &sink);
        V11_CHECK(sink.sent.empty() && reporter->sleepHeld(1U), "delivered without a connection, or not held");
        const NivaloReporter::Undelivered left = reporter->keepUndelivered(1U, keepInSpool, &spool);
        V11_CHECK(left.kept == 2U && left.lost == 0U && left.messages == 1U,
                  "kept " << left.kept << ", lost " << left.lost << ", messages " << left.messages);
        spool.settle(true, BaseUtcMs + 90000, 90000);
        // Nothing of it is delivered again in this start.
        drain(*reporter, sink);
        V11_CHECK(sink.sent.empty(), "the stored readings were also sent live");
    }
    // The next start: the same flash, read afresh.
    NivaloReadingsLog log(flash, randomBytes);
    V11_CHECK(log.open(DeviceId) == NIVALO_LOG_READY && log.liveReadings() == 2U && log.pending(),
              "the readings aren't in flash");
    static char body[3072];
    NivaloLogBatch batch;
    DynamicJsonDocument document(8192);
    if (!log.batch(body, sizeof(body), &batch) ||
        deserializeJson(document, static_cast<const char *>(body), batch.length) != DeserializationError::Ok)
    {
        V11_CHECK(false, "no batch in the next start's log");
        return checked;
    }
    JsonArrayConst rows = document["rows"].as<JsonArrayConst>();
    V11_CHECK(rows.size() == 2U, rows.size() << " rows: " << std::string(body, batch.length));
    int64_t firstAt = 0;
    int64_t secondAt = 0;
    V11_CHECK(nivaloParseUtc(rows[0]["at"].as<const char *>(), &firstAt) &&
                  nivaloParseUtc(rows[1]["at"].as<const char *>(), &secondAt),
              "rows without times");
    V11_CHECK(rows[0]["name"].as<std::string>() == "t" && rows[0]["value"].as<double>() == 21.5 &&
                  firstAt == BaseUtcMs + 1000,
              "the first reading: " << std::string(body, batch.length));
    V11_CHECK(rows[1]["name"].as<std::string>() == "mode" && rows[1]["raw"].as<std::string>() == "eco" &&
                  secondAt == BaseUtcMs + 2000,
              "the second reading: " << std::string(body, batch.length));
    checked++;
    return checked;
}

int lastPassBeforeSleep()
{
    context() = "sleep: five events accepted while connected, the last pass before the sleep: all five go out";
    int checked = 0;
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    reporter->service(variables.registry, welcomedOnline(0U, 1U));
    drain(*reporter, sink);
    sink.sent.clear();
    reporter->sleepCalled(true, welcomedOnline(1000U, 1U));
    for (int i = 0; i < 5; ++i)
    {
        const std::string data = std::to_string(i);
        V11_CHECK(reporter->publish("door", data.c_str(), "info", welcomedOnline(1000U + (uint32_t)i, 1U)),
                  "event " << i << " refused");
    }
    // A write that fails ends the pass, and keeps every message for the next.
    sink.refuse = true;
    reporter->deliver(1U, true, publishTo, &sink, true);
    V11_CHECK(sink.sent.empty() && reporter->waiting(), "a refused write lost a message");
    sink.refuse = false;
    reporter->deliver(1U, true, publishTo, &sink, true);
    bool inOrder = sink.sent.size() == 5U;
    for (size_t i = 0U; inOrder && i < 5U; ++i)
        inOrder = sink.sent[i].kind == NIVALO_UPLINK_EVENT &&
                  sink.sent[i].payload.find("\"data\":" + std::to_string(i)) != std::string::npos;
    V11_CHECK(inOrder && !reporter->waiting(), sink.sent.size() << " of 5 events out before the sleep");
    checked++;

    context() = "a reading while a sleep is asked for: in the outbox at once, not after five seconds";
    drain(*reporter, sink);
    sink.sent.clear();
    NivaloReporterSession asked = welcomedOnline(1500U, 1U);
    asked.sleepAsked = true;
    V11_CHECK(reporter->telemetry("t", 21.5, "C", asked), "the reading");
    V11_CHECK(reporter->waiting(), "the reading waits in the open batch");
    reporter->deliver(1U, true, publishTo, &sink, true);
    V11_CHECK(readingsOf(sink.sent).size() == 1U, readingsOf(sink.sent).size() << " readings out before the sleep");
    checked++;

    context() = "readings while a sleep is asked for, one place left in the outbox: the second is refused, then taken";
    drain(*reporter, sink);
    sink.sent.clear();
    for (uint32_t i = 0U; i + 1U < NivaloReporter::OutboxRecords; ++i)
        V11_CHECK(reporter->publish("tick", NULL, "info", welcomedOnline(1600U, 1U)), "event " << i << " refused");
    asked = welcomedOnline(1700U, 1U);
    asked.sleepAsked = true;
    V11_CHECK(reporter->telemetry("t", 21.5, "C", asked), "the first reading, in the last place");
    V11_CHECK(!reporter->telemetry("h", 40.0, "%", asked), "the second reading taken with no place for it");
    drain(*reporter, sink);
    asked = welcomedOnline(1800U, 1U);
    asked.sleepAsked = true;
    V11_CHECK(reporter->telemetry("h", 40.0, "%", asked), "the second reading offered again");
    drain(*reporter, sink);
    std::vector<Reading> readings = readingsOf(sink.sent);
    V11_CHECK(readings.size() == 2U && readings[0].name == "t" && readings[1].name == "h" &&
                  readings[1].atMs == BaseUtcMs + 1800,
              readings.size() << " readings out");
    checked++;

    context() = "an ordinary pass: four at most";
    sink.sent.clear();
    for (int i = 0; i < 5; ++i) V11_CHECK(reporter->publish("door", "x", "info", welcomedOnline(2000U, 1U)), "refused");
    reporter->deliver(1U, true, publishTo, &sink);
    V11_CHECK(sink.sent.size() == NivaloReporter::DeliverPerCall, sink.sent.size() << " in one ordinary pass");
    checked++;
    return checked;
}

// A sketch on the other core that posts a reading every time the store frees a slot.
struct Producer
{
    NivaloReporter *reporter = nullptr;
    NivaloSpool *spool = nullptr;
    uint32_t posted = 0U;
};

bool keepAndPost(void *context, const char *name, const double *value, const char *raw, const char *unit,
                 int64_t atUtcMs)
{
    Producer *producer = static_cast<Producer *>(context);
    const bool kept = producer->spool->store(name, value, raw, unit, atUtcMs, 90000);
    if (producer->posted < 64U)
    {
        const uint32_t ms = 3000U + producer->posted * 100U;
        producer->posted++;
        (void)producer->reporter->telemetry("t", 100.0 + producer->posted, "C", welcomedOnline(ms, 1U));
        producer->reporter->sleepCalled(false, welcomedOnline(ms, 1U));
    }
    return kept;
}

int drainEnds()
{
    context() = "sleep: a sketch that posts at every pop of the drain: the drain ends at what was posted when it began";
    const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
    FlashModel flash(32U);
    NivaloSpool spool;
    spool.useFlash(&flash);
    spool.begin(DeviceId, nullptr, nullptr);
    Variables variables;
    std::unique_ptr<NivaloReporter> reporter = makeReporter();
    Sink sink;
    reporter->service(variables.registry, welcomedOnline(0U, 1U));
    drain(*reporter, sink);
    V11_CHECK(reporter->telemetry("t", 1.0, "C", welcomedOnline(1000U, 1U)), "the first reading");
    reporter->sleepCalled(true, welcomedOnline(1000U, 1U));
    V11_CHECK(reporter->telemetry("t", 2.0, "C", welcomedOnline(2000U, 1U)), "the second reading");
    reporter->sleepCalled(false, welcomedOnline(2000U, 1U));
    Producer producer;
    producer.reporter = reporter.get();
    producer.spool = &spool;
    const NivaloReporter::Undelivered left = reporter->keepUndelivered(1U, keepAndPost, &producer);
    V11_CHECK(left.kept == 2U && left.lost == 0U && producer.posted == 2U,
              "kept " << left.kept << ", lost " << left.lost << ", posted meanwhile " << producer.posted);
    return 1;
}
} // namespace

int main()
{
    int checked = 0;
    checked += idleAndChanges();
    checked += copiedAtAdmission();
    checked += refusedSnapshot();
    checked += separateMessages();
    checked += batchLimits();
    checked += identityChange();
    checked += beforeFirstStart();
    checked += eventsAndState();
    checked += largeSnapshot();
    checked += failedWrite();
    checked += envelopeLimits();
    checked += everyLength();
    checked += refusedReading();
    checked += refusedReadingKeepsLastTime();
    checked += noCopies();
    checked += twoThreads();
    checked += sleepHold();
    checked += undeliveredBeforeSleep();
    checked += lastPassBeforeSleep();
    checked += drainEnds();
    return finish("reporter", checked);
}
