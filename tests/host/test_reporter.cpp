// The starter API's reporting (NivaloReporter.h) on the real registry, uplink builders and mailbox.
// Each case is a way the sketch's data could be lost, repeated, altered or sent for the wrong
// identity:
// - an idle device and unchanged snapshots send nothing; a change sends only itself;
// - what a helper admitted is copied then, whatever the sketch changes afterwards;
// - a refused snapshot (full outbox, offline) never hides a change and sends the latest value once;
// - telemetry and snapshots never share a message, and batch limits post without loss or repeats;
// - a new identity drops what the old one admitted, and its first snapshot offers every variable;
// - literal text stays literal; a refused publish keeps its place;
// - the outbox and the log lines between two real threads.

#include "NivaloReporter.h"
#include "NivaloWire.h"
#include "v11_test_support.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace v11test;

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

bool publishTo(void *context, NivaloUplinkKind kind, const char *payload, size_t length)
{
    Sink *sink = static_cast<Sink *>(context);
    if (sink->refuse) return false;
    V11_CHECK(std::strlen(payload) == length, "length " << length << " for " << payload);
    sink->sent.push_back(Published{kind, std::string(payload, length)});
    return true;
}

// What the service publishes while connected on generation, until nothing is left.
void drain(NivaloReporter &reporter, Sink &sink, uint32_t generation = 1U)
{
    for (int pass = 0; pass < 8; ++pass) reporter.deliver(generation, true, publishTo, &sink);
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

    // Four events fill the outbox; the service does not publish them yet.
    for (int index = 0; index < 4; ++index)
        V11_CHECK(reporter->publish("tick", NULL, "info", online(10U)), "event " << index);
    V11_CHECK(!reporter->publish("tick", NULL, "info", online(10U)), "a fifth event was admitted");
    variables.count = 1;
    V11_CHECK(!reporter->reportChanges(variables.registry, online(20U)), "a snapshot was admitted to a full outbox");
    variables.count = 2;
    // Before the backoff: nothing.
    reporter->service(variables.registry, online(500U));
    drain(*reporter, sink);
    V11_CHECK(sink.sent.size() == 4U && readingsOf(sink.sent).empty(), sink.sent.size() << " published");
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
    for (int index = 0; index < 4; ++index) V11_CHECK(reporter->publish("tick", NULL, "info", online(30000U)), "event");
    for (int index = 0; index < 8; ++index)
        V11_CHECK(reporter->telemetry("level", index, NULL, online(30010U + (uint32_t)index)), "reading " << index);
    V11_CHECK(!reporter->telemetry("level", 8.0, NULL, online(30100U)), "a reading past the limit was admitted");
    reporter->service(variables.registry, online(40000U));
    drain(*reporter, sink);
    reporter->service(variables.registry, online(40001U));
    drain(*reporter, sink);
    readings = readingsOf(sink.sent);
    V11_CHECK(sink.sent.size() == 5U && readings.size() == 8U, sink.sent.size() << " messages, " << readings.size());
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
    std::thread service([&]() {
        Sink sink;
        NivaloLogLine line;
        for (;;)
        {
            const bool finished = done.load(std::memory_order_acquire);
            reporter->deliver(1U, true, publishTo, &sink);
            while (reporter->takeLogLine(&line)) lines.push_back(line.text);
            if (finished) break;
        }
        reporter->deliver(1U, true, publishTo, &sink);
        for (const Published &message : sink.sent) sent.push_back(message.payload);
    });
    for (int index = 0; index < Events; ++index)
    {
        const std::string data = "{\"i\":" + std::to_string(index) + "}";
        while (!reporter->publish("count", data.c_str(), "info", online(0U))) std::this_thread::yield();
        reporter->log(("line " + std::to_string(index)).c_str());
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
    checked += twoThreads();
    return finish("reporter", checked);
}
