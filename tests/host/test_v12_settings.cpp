// Settings (protocol v1.2 section 20) on the device: the protocol's settings vectors through the SDK's own
// NivaloSettings on the real store (a map-backed native NVS API), each set parsed from its x/down message as the
// device parses it; numbers kept exactly; a power cut at every byte of a write; the values handed to a second task.
// Every poll it builds goes to NIVALO_SETTINGS_SAMPLES, which tests/validate_v11_uplinks.py replays through the
// protocol's reference model.

#include <ArduinoJson.h>
#include <nvs.h>

#include "NivaloDeviceStore.h"
#include "NivaloDownlink.h"
#include "NivaloSettings.h"
#include "NivaloUplink.h"
#include "v11_test_support.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
const char OtherDeviceId[] = "77777777-7777-4777-8777-777777777777";
const char *const SlotKeys[2] = {"nivalo-dev/settings0", "nivalo-dev/settings1"};

FakeNvs &nvs() { return FakeNvs::instance(); }

std::vector<std::string> &samples()
{
    static std::vector<std::string> list;
    return list;
}

// Two JSON values alike: objects by member, numbers by value, true never 1.
bool sameJson(JsonVariantConst a, JsonVariantConst b)
{
    if (a.is<JsonObjectConst>())
    {
        if (!b.is<JsonObjectConst>() || a.size() != b.size()) return false;
        for (JsonPairConst member : a.as<JsonObjectConst>())
            if (!b.as<JsonObjectConst>().containsKey(member.key()) ||
                !sameJson(member.value(), b.as<JsonObjectConst>()[member.key()]))
                return false;
        return true;
    }
    if (a.is<bool>()) return b.is<bool>() && a.as<bool>() == b.as<bool>();
    if (a.is<const char *>()) return b.is<const char *>() && std::strcmp(a.as<const char *>(), b.as<const char *>()) == 0;
    if (a.is<double>()) return !b.is<bool>() && b.is<double>() && a.as<double>() == b.as<double>();
    return a.isNull() && b.isNull();
}

std::string compactOf(JsonVariantConst value)
{
    std::string text;
    serializeJson(value, text);
    return text;
}

// A set as the server publishes it on x/down, parsed as the device's MQTT callback does. The text lives in buffer.
bool parseSet(const std::string &payload, std::vector<uint8_t> &buffer, NivaloSettingsSet *set,
              uint32_t boot = 1U, uint32_t connection = 1U)
{
    NivaloTopics topics;
    topics.configure(DeviceId);
    const std::string message = std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-") +
                                "333333333333\",\"deviceId\":\"" + DeviceId +
                                "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"session\":{\"boot\":" + std::to_string(boot) +
                                ",\"connection\":" + std::to_string(connection) + "},\"payload\":" + payload + "}";
    buffer.assign(message.begin(), message.end());
    NivaloWelcome welcome;
    return nivaloParseXDown(topics, topics.xDown(), buffer.data(), buffer.size(), &welcome, set) == NIVALO_XDOWN_SETTINGS;
}

// The device's poll's settings, as JSON text; the whole poll (q 1, its envelope) goes to the samples.
std::string pollSettings(const NivaloSettings &settings)
{
    static char payload[NivaloV11::MaxXUpBytes];
    NivaloPoll poll;
    poll.q = 1U;
    poll.settings = &settings;
    const size_t length = nivaloPollPayload(poll, payload, sizeof(payload));
    if (length == 0U) return "(no poll)";
    static char envelope[NivaloV11::MaxXUpBytes + 1U];
    NivaloEpoch session;
    session.boot = 4294967295UL;
    session.connection = 4294967295UL;
    NivaloEnvelopeExtras extras;
    extras.session = &session;
    // The largest envelope: milliseconds in sentAt, the largest session.
    const size_t built = nivaloBuildEnvelope(DeviceId, "33333333-3333-4333-8333-333333333333", 1795521605123LL, NULL, NULL,
                                             payload, length, envelope, sizeof(envelope), &extras, NivaloV11::MaxXUpBytes);
    if (built == 0U || built > NivaloV11::MaxXUpBytes) return "(poll too large)";
    samples().push_back(std::string(envelope, built));
    DynamicJsonDocument document(16384);
    deserializeJson(document, payload, length);
    return compactOf(document["settings"]);
}

// The device's poll payload as it writes it (pollSettings() reads its numbers back as doubles).
std::string pollText(const NivaloSettings &settings)
{
    static char payload[NivaloV11::MaxXUpBytes];
    NivaloPoll poll;
    poll.q = 1U;
    poll.settings = &settings;
    const size_t length = nivaloPollPayload(poll, payload, sizeof(payload));
    return std::string(payload, length);
}

// The sketch's variables for a vector's declarations, each kind in an array of its own so references stay put.
struct Sketch
{
    double numbers[NivaloSettingsMax + 4U] = {0};
    bool flags[NivaloSettingsMax + 4U] = {false};
    String texts[NivaloSettingsMax + 4U];
    struct Named
    {
        std::string name;
        char kind;
        size_t index;
    };
    std::vector<Named> names;
};

// A start of the device: its declarations (refused ones left out), the store's newest generation, its catalog.
struct Device
{
    Sketch sketch;
    NivaloSettings settings;
    std::vector<std::string> declared;
    std::vector<std::string> refused;

    void declare(JsonObjectConst declarations)
    {
        size_t numbers = 0U, flags = 0U, texts = 0U;
        for (JsonPairConst member : declarations)
        {
            JsonObjectConst definition = member.value().as<JsonObjectConst>();
            const std::string type = str(definition["type"]);
            const double min = definition.containsKey("min") ? definition["min"].as<double>() : NAN;
            const double max = definition.containsKey("max") ? definition["max"].as<double>() : NAN;
            const char *unit = definition.containsKey("unit") ? str(definition["unit"]) : NULL;
            const char *label = definition.containsKey("label") ? str(definition["label"]) : NULL;
            NivaloSettingRefusal refusal;
            if (type == "number")
            {
                sketch.numbers[numbers] = definition["default"].as<double>();
                refusal = settings.declare(member.key().c_str(), NIVALO_SETTING_IS_DOUBLE, &sketch.numbers[numbers], min,
                                           max, unit, label);
                sketch.names.push_back(Sketch::Named{member.key().c_str(), 'n', numbers++});
            }
            else if (type == "bool")
            {
                sketch.flags[flags] = definition["default"].as<bool>();
                refusal = settings.declare(member.key().c_str(), NIVALO_SETTING_IS_BOOL, &sketch.flags[flags], min, max,
                                           unit, label);
                sketch.names.push_back(Sketch::Named{member.key().c_str(), 'b', flags++});
            }
            else
            {
                sketch.texts[texts] = str(definition["default"]);
                refusal = settings.declare(member.key().c_str(), NIVALO_SETTING_IS_STRING, &sketch.texts[texts], min, max,
                                           unit, label);
                sketch.names.push_back(Sketch::Named{member.key().c_str(), 't', texts++});
            }
            (refusal == NIVALO_SETTING_DECLARED ? declared : refused).push_back(member.key().c_str());
            if (refusal != NIVALO_SETTING_DECLARED) sketch.names.pop_back();
        }
    }

    void start(JsonObjectConst declarations, uint32_t cat, NivaloDeviceStore &store)
    {
        declare(declarations);
        V11_CHECK(settings.prepare(), "prepare");
        settings.start(store, DeviceId);
        settings.catalog(cat);
        (void)settings.apply();
    }

    // What the sketch sees, as JSON: every declared setting's variable.
    std::string seen()
    {
        DynamicJsonDocument document(4096);
        for (const Sketch::Named &named : sketch.names)
        {
            if (named.kind == 'n') document[named.name] = sketch.numbers[named.index];
            else if (named.kind == 'b') document[named.name] = sketch.flags[named.index];
            else document[named.name] = sketch.texts[named.index].c_str();
        }
        return compactOf(document.as<JsonVariantConst>());
    }
};

bool jsonTextEquals(const std::string &actual, JsonVariantConst expected)
{
    DynamicJsonDocument document(16384);
    return !deserializeJson(document, actual) && sameJson(document.as<JsonVariantConst>(), expected);
}

std::string listOf(const std::vector<std::string> &names)
{
    std::string text;
    for (const std::string &name : names) text += (text.empty() ? "" : ",") + name;
    return text;
}

std::string listOf(JsonVariantConst names)
{
    std::vector<std::string> list;
    for (JsonVariantConst name : names.as<JsonArrayConst>()) list.push_back(str(name));
    return listOf(list);
}

const char *outcomeName(NivaloSettingsOutcome outcome)
{
    switch (outcome)
    {
    case NIVALO_SETTINGS_IGNORED: return "ignored";
    case NIVALO_SETTINGS_POLL: return "poll";
    case NIVALO_SETTINGS_REFUSED: return "refused";
    case NIVALO_SETTINGS_WRITE: return "write";
    default: return "written";
    }
}

// The device writes the set it checked, and the sketch's next pass copies it: then it is taken.
bool writeAndTake(NivaloSettings &settings)
{
    if (settings.write() != NIVALO_SETTINGS_WRITTEN) return false;
    (void)settings.apply();
    return settings.taken();
}

// The slot a write changed, and its bytes before and after.
int changedSlot(const std::map<std::string, FakeNvs::Entry> &before)
{
    for (int slot = 0; slot < 2; slot++)
    {
        const std::map<std::string, FakeNvs::Entry>::const_iterator now = nvs().entries.find(SlotKeys[slot]);
        const std::map<std::string, FakeNvs::Entry>::const_iterator was = before.find(SlotKeys[slot]);
        if (now != nvs().entries.end() && (was == before.end() || was->second.bytes != now->second.bytes)) return slot;
    }
    return -1;
}

// --- The protocol's device vectors -----------------------------------------------------------------------------

int deviceVectorCases()
{
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.2/vectors/settings.json");
    int checked = 0;
    for (JsonObjectConst testCase : (*document)["device"].as<JsonArrayConst>())
    {
        context() = std::string("settings.json ") + str(testCase["id"]) + ": " + str(testCase["description"]);
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        JsonObjectConst declarations = testCase["declarations"].as<JsonObjectConst>();
        uint32_t cat = testCase["cat"].as<uint32_t>();
        std::unique_ptr<Device> device(new Device());
        device->start(declarations, cat, store);
        int stepIndex = 0;
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            const std::string action = str(step["do"]);
            JsonObjectConst expect = step["expect"].as<JsonObjectConst>();
            if (action == "receive")
            {
                std::vector<uint8_t> buffer;
                NivaloSettingsSet set;
                V11_CHECK(parseSet(compactOf(step["set"]), buffer, &set), "step " << stepIndex << ": the set wasn't taken off x/down");
                const std::string interrupt = str(step["interrupt"]);
                NivaloSettingsOutcome outcome = device->settings.check(set);
                std::string result = outcomeName(outcome);
                if (outcome == NIVALO_SETTINGS_WRITE)
                {
                    if (interrupt == "writeFails")
                        for (const char *key : SlotKeys) nvs().writeErrors[key] = ESP_FAIL;
                    const std::map<std::string, FakeNvs::Entry> before = nvs().entries;
                    outcome = device->settings.write();
                    nvs().writeErrors.clear();
                    result = outcomeName(outcome);
                    if (interrupt == "powerCut")
                    {
                        // Power goes while the new generation is written: half of it is there, and this start is over.
                        const int slot = changedSlot(before);
                        V11_CHECK(slot >= 0, "step " << stepIndex << ": nothing was written");
                        if (slot >= 0) nvs().entries[SlotKeys[slot]].bytes.resize(nvs().entries[SlotKeys[slot]].bytes.size() / 2U);
                        result = "cut";
                    }
                    else if (outcome == NIVALO_SETTINGS_WRITTEN)
                    {
                        // The sketch's next pass copies it, and then it is taken.
                        (void)device->settings.apply();
                        result = device->settings.taken() ? "taken" : "not taken";
                    }
                }
                V11_CHECK(result == str(expect["result"]), "step " << stepIndex << ": " << result);
                if (result == "cut")
                {
                    stepIndex++;
                    continue;
                }
            }
            else if (action == "boot" || action == "redeclare")
            {
                if (action == "redeclare")
                {
                    declarations = step["declarations"].as<JsonObjectConst>();
                    cat = step["cat"].as<uint32_t>();
                }
                device.reset(new Device());
                device->start(declarations, cat, store);
            }
            if (expect.containsKey("poll"))
                V11_CHECK(jsonTextEquals(pollSettings(device->settings), expect["poll"]),
                          "step " << stepIndex << ": poll " << pollSettings(device->settings));
            if (expect.containsKey("sketch"))
            {
                (void)device->settings.apply();
                V11_CHECK(jsonTextEquals(device->seen(), expect["sketch"]), "step " << stepIndex << ": sketch " << device->seen());
            }
            if (expect.containsKey("declared"))
                V11_CHECK(listOf(device->declared) == listOf(expect["declared"]) &&
                              listOf(device->refused) == listOf(expect["declarationsRefused"]),
                          "step " << stepIndex << ": declared " << listOf(device->declared) << "; refused "
                                  << listOf(device->refused));
            stepIndex++;
        }
        checked++;
    }
    return checked;
}

// --- Exact numbers (sections 4.1, 20.1) ------------------------------------------------------------------------

int numberCases()
{
    int checked = 0;
    context() = "a number's text as millionths, and the writers' one form";
    struct Case
    {
        const char *text;
        bool valid;
        int64_t micro;
        const char *written;
    } const cases[] = {
        {"0.1", true, 100000, "0.1"},
        {"60", true, 60000000, "60"},
        {"2.1125e1", true, 21125000, "21.125"},
        {"1.000000", true, 1000000, "1"},
        {"1.0000000000000000000000000", true, 1000000, "1"},
        {"-0", true, 0, "0"},
        {"-0.000000", true, 0, "0"},
        {"0e-999999", true, 0, "0"},
        {"-0.5", true, -500000, "-0.5"},
        {"0.000001", true, 1, "0.000001"},
        {"1E+2", true, 100000000, "100"},
        {"4294967295.999999", true, 4294967295999999LL, "4294967295.999999"},
        {"-4294967295.999999", true, -4294967295999999LL, "-4294967295.999999"},
        {"1e-7", false, 0, NULL},
        {"0.0000001", false, 0, NULL},
        {"4294967296", false, 0, NULL},
        {"1e10", false, 0, NULL},
        {"123456789012345678901234567890", false, 0, NULL},
        {"1e999999999", false, 0, NULL},
    };
    for (const Case &number : cases)
    {
        int64_t micro = 0;
        const bool valid = nivaloParseMicro(number.text, std::strlen(number.text), &micro);
        V11_CHECK(valid == number.valid && (!valid || micro == number.micro), number.text << ": " << valid << " " << micro);
        if (valid)
        {
            char written[24];
            V11_CHECK(nivaloFormatMicro(micro, written, sizeof(written)) > 0U && std::strcmp(written, number.written) == 0,
                      number.text << " written " << written);
        }
        checked++;
    }

    // 0.1 through a float: the variable holds the nearest float, the device reports 0.1, then and after a restart.
    context() = "0.1 stays 0.1 through a float";
    nvs().reset();
    NivaloDeviceStore store;
    V11_CHECK(store.initializeIdentity(DeviceId), "claim");
    for (int start = 0; start < 2; start++)
    {
        float gain = 1.0f;
        NivaloSettings settings;
        V11_CHECK(settings.declare("gain", NIVALO_SETTING_IS_FLOAT, &gain, 0.0, 10.0, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.prepare(),
                  "declared");
        settings.start(store, DeviceId);
        settings.catalog(3U);
        if (start == 0)
        {
            std::vector<uint8_t> buffer;
            NivaloSettingsSet set;
            V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"gain\":0.1}}", buffer, &set) &&
                          settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings),
                      "taken");
        }
        (void)settings.apply();
        V11_CHECK(gain == 0.1f, "start " << start << ": the float holds " << gain);
        V11_CHECK(pollSettings(settings) == "{\"cat\":3,\"rev\":1,\"values\":{\"gain\":0.1}}",
                  "start " << start << ": " << pollSettings(settings));
    }
    checked++;

    // A float's default becomes its nearest millionth, which is what the definition states.
    context() = "a float's default in the definition";
    {
        float interval = 0.1f;
        NivaloSettings settings;
        V11_CHECK(settings.declare("interval", NIVALO_SETTING_IS_FLOAT, &interval, NAN, NAN, "s", "Measure every") ==
                      NIVALO_SETTING_DECLARED,
                  "declared");
        char text[256];
        NivaloJsonWriter writer(text, sizeof(text));
        settings.writeDefinition(0U, writer);
        V11_CHECK(!writer.failed() && std::strcmp(text, "{\"type\":\"number\",\"default\":0.1,\"unit\":\"s\",\"label\":\"Measure every\"}") == 0,
                  text);
    }
    checked++;

    // Numbers with exponents and more decimals than six on the wire: such a set isn't valid, so it is dropped.
    context() = "a set's numbers are read exactly";
    {
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"gain\":2.1125e1}}", buffer, &set) &&
                      set.entries[0].number == 21125000,
                  "an exponent");
        V11_CHECK(!parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"gain\":0.0000001}}", buffer, &set),
                  "seven decimals were taken");
        V11_CHECK(!parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"gain\":4294967296}}", buffer, &set),
                  "a number past the range was taken");
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"a\":\"x\",\"b\":0.25,\"c\":true}}",
                           buffer, &set) &&
                      set.count == 3U && set.entries[1].number == 250000 && set.entries[2].number == 1 &&
                      std::strcmp(set.entries[0].text, "x") == 0,
                  "each value at its place");
    }
    checked++;

    // The largest decimals, which a double reads as more than they are (4294967295.9999995), are taken and reported
    // exactly: the range is the exact reading's.
    context() = "the largest decimals are taken";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        double high = 0;
        double low = 0;
        NivaloSettings settings;
        V11_CHECK(settings.declare("high", NIVALO_SETTING_IS_DOUBLE, &high, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.declare("low", NIVALO_SETTING_IS_DOUBLE, &low, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.prepare(),
                  "declared");
        settings.start(store, DeviceId);
        settings.catalog(3U);
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"high\":4294967295.999999,"
                           "\"low\":-4294967295.999999}}",
                           buffer, &set) &&
                      set.entries[0].number == NivaloMaxMicro && set.entries[1].number == -NivaloMaxMicro,
                  "dropped off x/down");
        V11_CHECK(settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings) &&
                      pollText(settings).find(
                          "\"settings\":{\"cat\":3,\"rev\":1,\"values\":{\"high\":4294967295.999999,\"low\":-4294967295.999999}}") !=
                          std::string::npos,
                  pollText(settings));
        (void)pollSettings(settings);
    }
    checked++;

    // A float's default is its shortest decimal (100.1f is 100.1), so a bound of that decimal takes it, and the value
    // the sketch gets back from the server's set of that default is the same float, bit for bit.
    context() = "a float comes back as it was written";
    {
        float limit = 100.1f;
        NivaloSettings settings;
        V11_CHECK(settings.declare("limit", NIVALO_SETTING_IS_FLOAT, &limit, 100.1, 200, NULL, NULL) == NIVALO_SETTING_DECLARED,
                  "100.1f with min 100.1 was refused");
        char text[256];
        NivaloJsonWriter writer(text, sizeof(text));
        settings.writeDefinition(0U, writer);
        V11_CHECK(std::strcmp(text, "{\"type\":\"number\",\"min\":100.1,\"max\":200,\"default\":100.1}") == 0, text);
        float third = 1.0f / 3.0f;
        (void)settings.declare("third", NIVALO_SETTING_IS_FLOAT, &third, NAN, NAN, NULL, NULL);
        NivaloJsonWriter thirds(text, sizeof(text));
        settings.writeDefinition(1U, thirds);
        V11_CHECK(std::strcmp(text, "{\"type\":\"number\",\"default\":0.333333}") == 0, text);
        // A whole float above 2^24: 868100000.0f is 868099968 as a double, 868100000 as its shortest decimal.
        float hz = 868100000.0f;
        V11_CHECK(settings.declare("hz", NIVALO_SETTING_IS_FLOAT, &hz, 868100000.0, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED,
                  "868100000.0f with min 868100000 was refused");
        NivaloJsonWriter hertz(text, sizeof(text));
        settings.writeDefinition(2U, hertz);
        V11_CHECK(std::strcmp(text, "{\"type\":\"number\",\"min\":868100000,\"default\":868100000}") == 0, text);
    }
    {
        // Decimals of up to six places, as a sketch writes them (a float with no such decimal, 1.0f / 3, takes the
        // nearest millionth, 0.333333, as a double does).
        std::vector<float> floats = {0.1f, 0.3f, 100.1f, 3.14159f, 0.000001f, 2.5f, -2.5f, 123456.7f, 16777217.0f,
                                     4.0e9f, -4294967040.0f, 0.0f, 0.7f, 0.000007f, 868100000.0f};
        uint32_t seed = 12345U;
        for (int i = 0; i < 400; i++)
        {
            seed = seed * 1103515245U + 12345U;
            const int places = (int)((seed >> 8) % 7U);
            seed = seed * 1103515245U + 12345U;
            const long digits = (long)((seed >> 4) % 10000000U);
            long scale = 1L;
            for (int p = 0; p < places; p++) scale *= 10L;
            char decimal[32];
            if (places == 0)
                std::snprintf(decimal, sizeof(decimal), "%s%ld", i % 5 == 0 ? "-" : "", digits);
            else
                std::snprintf(decimal, sizeof(decimal), "%s%ld.%0*ld", i % 5 == 0 ? "-" : "", digits / scale, places,
                              digits % scale);
            floats.push_back(std::strtof(decimal, NULL));
        }
        size_t different = 0U;
        std::string first;
        for (const float written : floats)
        {
            nvs().reset();
            NivaloDeviceStore store;
            V11_CHECK(store.initializeIdentity(DeviceId), "claim");
            float value = written;
            NivaloSettings settings;
            V11_CHECK(settings.declare("value", NIVALO_SETTING_IS_FLOAT, &value, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                          settings.prepare(),
                      "declared " << written);
            // The default as the definition states it, its text as written.
            char text[256];
            NivaloJsonWriter writer(text, sizeof(text));
            settings.writeDefinition(0U, writer);
            const std::string definition = text;
            const size_t at = definition.find("\"default\":");
            const std::string defaultText =
                at == std::string::npos ? "" : definition.substr(at + 10U, definition.find_first_of(",}", at) - at - 10U);
            settings.start(store, DeviceId);
            settings.catalog(1U);
            value = 12.0f;
            std::vector<uint8_t> buffer;
            NivaloSettingsSet set;
            V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":1,\"rev\":1,\"values\":{\"value\":" + defaultText + "}}", buffer,
                               &set) &&
                          settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings),
                      "the default " << defaultText);
            uint32_t was = 0U, now = 0U;
            std::memcpy(&was, &written, sizeof(was));
            std::memcpy(&now, &value, sizeof(now));
            if (was != now && different++ == 0U) first = defaultText;
        }
        V11_CHECK(different == 0U, different << " floats came back different, the first from " << first);
    }
    checked++;
    return checked;
}

// --- Whole or not at all (S1) ----------------------------------------------------------------------------------

// A power cut at any byte of a write leaves the generation before it: the new one torn after k bytes, with the
// rest of the slot as it was (the older generation's bytes) or erased, and a bit flipped anywhere in it.
int powerCutCases()
{
    int checked = 0;
    context() = "a power cut at every byte of a set's write";
    const char *const values[] = {"{\"interval\":60,\"mode\":\"eco\",\"on\":true}", "{\"interval\":90,\"mode\":\"fast\",\"on\":false}",
                                  "{\"interval\":45,\"mode\":\"\\\"quoted\\\"\",\"on\":true}"};
    // The device takes revisions 1 and 2, then revision 3 is cut.
    std::vector<uint8_t> written;
    std::vector<uint8_t> overwritten;
    int target = -1;
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        double interval = 30;
        String mode = "eco";
        bool on = false;
        NivaloSettings settings;
        V11_CHECK(settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, "s", NULL) == NIVALO_SETTING_DECLARED &&
                      settings.declare("mode", NIVALO_SETTING_IS_STRING, &mode, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.declare("on", NIVALO_SETTING_IS_BOOL, &on, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.prepare(),
                  "declared");
        settings.start(store, DeviceId);
        settings.catalog(3U);
        for (int rev = 1; rev <= 3; rev++)
        {
            std::vector<uint8_t> buffer;
            NivaloSettingsSet set;
            const std::map<std::string, FakeNvs::Entry> before = nvs().entries;
            V11_CHECK(parseSet(std::string("{\"kind\":\"settings\",\"cat\":3,\"rev\":") + std::to_string(rev) +
                                   ",\"values\":" + values[rev - 1] + "}",
                               buffer, &set) &&
                          settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings),
                      "revision " << rev);
            if (rev == 3)
            {
                target = changedSlot(before);
                written = nvs().entries[SlotKeys[target]].bytes;
                overwritten = before.at(SlotKeys[target]).bytes;
            }
        }
    }
    V11_CHECK(target >= 0 && !written.empty(), "revision 3 was written");
    const std::map<std::string, FakeNvs::Entry> taken = nvs().entries;
    const auto startsWith = [&](const char *expected) {
        NivaloDeviceStore store;
        (void)store.begin();
        double interval = 30;
        String mode = "eco";
        bool on = false;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, "s", NULL);
        (void)settings.declare("mode", NIVALO_SETTING_IS_STRING, &mode, NAN, NAN, NULL, NULL);
        (void)settings.declare("on", NIVALO_SETTING_IS_BOOL, &on, NAN, NAN, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.catalog(3U);
        (void)settings.apply();
        return pollSettings(settings) == expected;
    };
    const char Revision2[] = "{\"cat\":3,\"rev\":2,\"values\":{\"interval\":90,\"mode\":\"fast\",\"on\":false}}";
    const char Revision3[] = "{\"cat\":3,\"rev\":3,\"values\":{\"interval\":45,\"mode\":\"\\\"quoted\\\"\",\"on\":true}}";
    V11_CHECK(startsWith(Revision3), "the whole write");
    for (size_t cut = 0U; cut < written.size(); cut++)
    {
        // Torn after cut bytes: the rest erased, or the older generation's bytes still there.
        for (int rest = 0; rest < 2; rest++)
        {
            nvs().entries = taken;
            std::vector<uint8_t> torn(written.begin(), written.begin() + (long)cut);
            if (rest == 1)
                for (size_t i = cut; i < overwritten.size(); i++) torn.push_back(overwritten[i]);
            nvs().entries[SlotKeys[target]].bytes = torn;
            if (torn.empty()) nvs().entries.erase(SlotKeys[target]);
            V11_CHECK(startsWith(Revision2), "torn after " << cut << " bytes (" << (rest == 1 ? "older bytes after" : "nothing after") << ")");
        }
        // One bit off in the whole record.
        for (int bit = 0; bit < 8; bit++)
        {
            nvs().entries = taken;
            nvs().entries[SlotKeys[target]].bytes[cut] ^= (uint8_t)(1U << bit);
            V11_CHECK(startsWith(Revision2), "byte " << cut << " bit " << bit << " flipped");
        }
    }
    checked++;

    // A write that fails refuses the set with storage; the next one goes into the same generation.
    context() = "a failed write leaves the present set, and the next write the newest generation";
    nvs().entries = taken;
    {
        NivaloDeviceStore store;
        (void)store.begin();
        double interval = 30;
        String mode = "eco";
        bool on = false;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, "s", NULL);
        (void)settings.declare("mode", NIVALO_SETTING_IS_STRING, &mode, NAN, NAN, NULL, NULL);
        (void)settings.declare("on", NIVALO_SETTING_IS_BOOL, &on, NAN, NAN, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.catalog(3U);
        const std::vector<uint8_t> newest = nvs().entries[SlotKeys[target]].bytes;
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":4,\"values\":{\"interval\":5,\"mode\":\"x\",\"on\":true}}",
                           buffer, &set) &&
                      settings.check(set) == NIVALO_SETTINGS_WRITE,
                  "checked");
        nvs().writeErrors[SlotKeys[1 - target]] = ESP_FAIL;
        V11_CHECK(settings.write() == NIVALO_SETTINGS_REFUSED, "a failed write was taken");
        nvs().writeErrors.clear();
        V11_CHECK(nvs().entries[SlotKeys[target]].bytes == newest, "the newest generation was written over");
        V11_CHECK(pollSettings(settings) ==
                      "{\"cat\":3,\"rev\":3,\"values\":{\"interval\":45,\"mode\":\"\\\"quoted\\\"\",\"on\":true},\"refused\":{\"rev\":4,\"why\":{\"interval\":\"storage\",\"mode\":\"storage\",\"on\":\"storage\"}}}",
                  pollSettings(settings));
        V11_CHECK(settings.check(set) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN &&
                      nvs().entries[SlotKeys[target]].bytes == newest,
                  "the retry was written over the newest");
    }
    checked++;

    // A generation that can't be read at the start: which is newest is unknown, so nothing is written, and a set is
    // refused with storage.
    context() = "an unreadable generation writes nothing";
    nvs().entries = taken;
    nvs().unreadable.insert(SlotKeys[0]);
    {
        NivaloDeviceStore store;
        (void)store.begin();
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, "s", NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        const size_t writes = nvs().writes.size();
        settings.catalog(4U);
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":4,\"rev\":1,\"values\":{\"interval\":7}}", buffer, &set) &&
                      settings.check(set) == NIVALO_SETTINGS_REFUSED && nvs().writes.size() == writes,
                  "written with a generation unread");
    }
    nvs().unreadable.clear();
    checked++;
    return checked;
}

// --- What a value is (S3), whose it is (S4), and what a sketch without settings costs (S5) ---------------------

int declarationCases()
{
    int checked = 0;
    context() = "declarations a sketch can't make";
    {
        int count = 1;
        long big = 1;
        bool flag = false;
        String text = "ok";
        double share = 0.5;
        NivaloSettings settings;
        V11_CHECK(settings.declare("count", NIVALO_SETTING_IS_INT, &count, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED, "count");
        V11_CHECK(settings.declare("Count", NIVALO_SETTING_IS_INT, &count, NAN, NAN, NULL, NULL) == NIVALO_SETTING_BAD_NAME, "a case twin");
        V11_CHECK(settings.declare("a234567890123456789012345", NIVALO_SETTING_IS_INT, &count, NAN, NAN, NULL, NULL) ==
                      NIVALO_SETTING_BAD_NAME,
                  "25 bytes");
        V11_CHECK(settings.declare("1st", NIVALO_SETTING_IS_INT, &count, NAN, NAN, NULL, NULL) == NIVALO_SETTING_BAD_NAME, "a digit first");
        V11_CHECK(settings.declare("flag", NIVALO_SETTING_IS_BOOL, &flag, 0, 1, NULL, NULL) == NIVALO_SETTING_BAD_RANGE, "a range on a bool");
        V11_CHECK(settings.declare("text", NIVALO_SETTING_IS_STRING, &text, NAN, NAN, "s", NULL) == NIVALO_SETTING_BAD_RANGE, "a unit on a String");
        V11_CHECK(settings.declare("share", NIVALO_SETTING_IS_DOUBLE, &share, 1, 0, NULL, NULL) == NIVALO_SETTING_BAD_RANGE, "min above max");
        V11_CHECK(settings.declare("share", NIVALO_SETTING_IS_DOUBLE, &share, 1, 2, NULL, NULL) == NIVALO_SETTING_BAD_RANGE, "default below min");
        V11_CHECK(settings.declare("share", NIVALO_SETTING_IS_DOUBLE, &share, NAN, 1e12, NULL, NULL) == NIVALO_SETTING_BAD_RANGE, "max past the range");
        V11_CHECK(settings.declare("share", NIVALO_SETTING_IS_DOUBLE, &share, NAN, NAN, " s", NULL) == NIVALO_SETTING_BAD_TEXT, "a unit with a space first");
        text = std::string(65U, 'x').c_str();
        V11_CHECK(settings.declare("text", NIVALO_SETTING_IS_STRING, &text, NAN, NAN, NULL, NULL) == NIVALO_SETTING_BAD_TEXT, "65 bytes");
        text = "line\nbreak";
        V11_CHECK(settings.declare("text", NIVALO_SETTING_IS_STRING, &text, NAN, NAN, NULL, NULL) == NIVALO_SETTING_BAD_TEXT, "a control character");
        if (sizeof(long) > 4U)
        {
            big = 4294967296L;
            V11_CHECK(settings.declare("big", NIVALO_SETTING_IS_LONG, &big, NAN, NAN, NULL, NULL) == NIVALO_SETTING_BAD_RANGE,
                      "a long past the range");
        }
        V11_CHECK(settings.count() == 1U && settings.prepare(), "only count");
        V11_CHECK(settings.declare("late", NIVALO_SETTING_IS_INT, &count, NAN, NAN, NULL, NULL) == NIVALO_SETTING_TOO_LATE, "after begin");
    }
    checked++;

    // An int holds whole numbers within its own range, which its definition states; anything else is out of range.
    context() = "an int setting";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        int steps = 3;
        int level = 2;
        NivaloSettings settings;
        V11_CHECK(settings.declare("steps", NIVALO_SETTING_IS_INT, &steps, NAN, NAN, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.declare("level", NIVALO_SETTING_IS_INT, &level, 0.5, 9.5, NULL, NULL) == NIVALO_SETTING_DECLARED &&
                      settings.prepare(),
                  "declared");
        char text[256];
        NivaloJsonWriter steps0(text, sizeof(text));
        settings.writeDefinition(0U, steps0);
        V11_CHECK(std::strcmp(text, "{\"type\":\"number\",\"min\":-2147483648,\"max\":2147483647,\"default\":3}") == 0, text);
        NivaloJsonWriter level1(text, sizeof(text));
        settings.writeDefinition(1U, level1);
        V11_CHECK(std::strcmp(text, "{\"type\":\"number\",\"min\":1,\"max\":9,\"default\":2}") == 0, text);
        settings.start(store, DeviceId);
        settings.catalog(2U);
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":2,\"rev\":1,\"values\":{\"steps\":1.5,\"level\":10}}", buffer, &set) &&
                      settings.check(set) == NIVALO_SETTINGS_REFUSED &&
                      pollSettings(settings) ==
                          "{\"cat\":2,\"rev\":0,\"values\":{\"steps\":3,\"level\":2},\"refused\":{\"rev\":1,\"why\":{\"level\":\"range\",\"steps\":\"range\"}}}",
                  pollSettings(settings));
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":2,\"rev\":2,\"values\":{\"steps\":-2147483648,\"level\":9}}", buffer, &set) &&
                      settings.check(set) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN &&
                      settings.apply() && settings.taken() && steps == INT32_MIN && level == 9,
                  "taken: " << steps << " " << level);
    }
    checked++;

    // A stored generation that a new firmware reads: what it still takes stays, the rest is the default; a record
    // the declarations don't take whole is revision 0 for the catalog, written before it is reported.
    context() = "new declarations read a stored generation";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        {
            double interval = 30;
            String mode = "eco";
            NivaloSettings settings;
            (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
            (void)settings.declare("mode", NIVALO_SETTING_IS_STRING, &mode, NAN, NAN, NULL, NULL);
            (void)settings.prepare();
            settings.start(store, DeviceId);
            settings.catalog(3U);
            std::vector<uint8_t> buffer;
            NivaloSettingsSet set;
            V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":5,\"values\":{\"interval\":600,\"mode\":\"fast\"}}", buffer, &set) &&
                          settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings),
                      "taken");
        }
        int interval = 30;
        bool mode = false;
        NivaloSettings settings;
        // interval now an int up to 300 (600 no longer fits), mode a bool (another type).
        (void)settings.declare("interval", NIVALO_SETTING_IS_INT, &interval, 5, 300, NULL, NULL);
        (void)settings.declare("mode", NIVALO_SETTING_IS_BOOL, &mode, NAN, NAN, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        (void)settings.apply();
        V11_CHECK(interval == 30 && !mode, "the sketch before the catalog: " << interval);
        const size_t writes = nvs().writes.size();
        settings.catalog(4U);
        V11_CHECK(nvs().writes.size() == writes + 1U, "revision 0 for catalog 4 wasn't written");
        V11_CHECK(pollSettings(settings) == "{\"cat\":4,\"rev\":0,\"values\":{\"interval\":30,\"mode\":false}}", pollSettings(settings));
    }
    checked++;

    // A record damaged beyond its checksum's reach can't be: every byte counts. One of another identity is none.
    context() = "settings belong to their identity";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(OtherDeviceId), "claim of the earlier owner");
        {
            double interval = 30;
            NivaloSettings settings;
            (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
            (void)settings.prepare();
            settings.start(store, OtherDeviceId);
            settings.catalog(3U);
            std::vector<uint8_t> buffer;
            NivaloSettingsSet set;
            V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":5,\"values\":{\"interval\":90}}", buffer, &set) &&
                          settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings),
                      "the earlier owner's set");
        }
        // A claim cut short before the settings are erased: the earlier owner's generation names that owner.
        const std::map<std::string, FakeNvs::Entry> earlier = nvs().entries;
        nvs().eraseErrors["nivalo-dev/settings0"] = ESP_FAIL;
        V11_CHECK(!store.initializeIdentity(DeviceId), "a claim cut short finished");
        nvs().eraseErrors.clear();
        V11_CHECK(nvs().entries.count("nivalo-dev/settings0") == 1U, "the earlier generation went");
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.catalog(1U);
        (void)settings.apply();
        V11_CHECK(interval == 30 && pollSettings(settings) == "{\"cat\":1,\"rev\":0,\"values\":{\"interval\":30}}",
                  "the new identity started with the earlier owner's: " << pollSettings(settings));
        // A whole claim erases them.
        nvs().entries = earlier;
        V11_CHECK(store.initializeIdentity(DeviceId) && nvs().entries.count("nivalo-dev/settings0") == 0U &&
                      nvs().entries.count("nivalo-dev/settings1") == 0U,
                  "a claim kept the earlier owner's settings");
    }
    checked++;

    // A sketch without settings writes none, and no settings' names beside its catalog.
    context() = "a sketch without settings costs nothing in storage";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        struct OneVariable : public NivaloCatalogSource
        {
            size_t capabilityCount() const override { return 1U; }
            NivaloCapabilityKind capabilityKind(size_t) const override { return NIVALO_KIND_VARIABLE; }
            const char *capabilityName(size_t) const override { return "temp"; }
            void writeDefinition(size_t, NivaloJsonWriter &writer) const override { writer.raw("{\"dataType\":\"number\"}", 21U); }
        } catalog;
        NivaloCatalogState next;
        NivaloCatalogSettings settings;
        bool failed = false;
        V11_CHECK(store.commitCatalog(DeviceId, catalog, NULL, &next, &failed, NULL, &settings) == NIVALO_CATALOG_CHANGED &&
                      !failed && nvs().entries.count("nivalo-dev/catalogSet") == 0U,
                  "a sketch without settings named some");
    }
    checked++;
    return checked;
}

// --- On trial (sections 11.5 step 4, 20.4 step 1) --------------------------------------------------------------

int trialCases()
{
    int checked = 0;
    context() = "a set during a trial is neither taken nor stored";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.hold(true);
        settings.catalog(3U);
        const size_t writes = nvs().writes.size();
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"interval\":90}}", buffer, &set) &&
                      settings.check(set) == NIVALO_SETTINGS_IGNORED && settings.write() == NIVALO_SETTINGS_IGNORED,
                  "a set was taken on trial");
        (void)settings.apply();
        V11_CHECK(nvs().writes.size() == writes && interval == 30 &&
                      pollSettings(settings) == "{\"cat\":3,\"rev\":0,\"values\":{\"interval\":30}}",
                  "on trial: " << pollSettings(settings));
        // Kept: the same set again is taken.
        settings.hold(false);
        V11_CHECK(settings.check(set) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN &&
                      settings.apply() && settings.taken() && interval == 90,
                  "the set after the trial");
    }
    checked++;

    // New declarations on trial: their revision 0 for the new catalog isn't written while the image may go back.
    context() = "new declarations on trial write nothing";
    {
        NivaloDeviceStore store;
        (void)store.begin();
        int interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_INT, &interval, 5, 300, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.hold(true);
        const size_t writes = nvs().writes.size();
        settings.catalog(4U);
        (void)settings.apply();
        V11_CHECK(nvs().writes.size() == writes && interval == 90 &&
                      pollSettings(settings) == "{\"cat\":4,\"rev\":0,\"values\":{\"interval\":90}}",
                  "written on trial: " << pollSettings(settings));
    }
    checked++;

    // The catalog on trial is held (NivaloDeviceStore::holdCatalog()): its settings' names are held with it.
    context() = "a held catalog writes no settings' names";
    nvs().reset();
    {
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
        store.holdCatalog(true);
        NivaloCatalogState next;
        NivaloCatalogSettings names;
        bool failed = false;
        V11_CHECK(store.commitCatalog(DeviceId, settings, NULL, &next, &failed, NULL, &names) == NIVALO_CATALOG_HELD &&
                      !failed && nvs().entries.count("nivalo-dev/catalogSet") == 0U &&
                      nvs().entries.count("nivalo-dev/catalog") == 0U,
                  "stored on trial");
        store.holdCatalog(false);
        V11_CHECK(store.commitCatalog(DeviceId, settings, NULL, &next, &failed, NULL, &names) == NIVALO_CATALOG_CHANGED &&
                      nvs().entries.count("nivalo-dev/catalogSet") == 1U,
                  "not stored once kept");
    }
    checked++;
    return checked;
}

// --- Between two rounds of loop(), all at once (S2) ------------------------------------------------------------

int handoverCases()
{
    context() = "the sketch's task never sees half a set, also on another core";
    nvs().reset();
    NivaloDeviceStore store;
    V11_CHECK(store.initializeIdentity(DeviceId), "claim");
    long a = 0, b = 0, c = 0, d = 0;
    String text = "0";
    NivaloSettings settings;
    long *const values[] = {&a, &b, &c, &d};
    const char *const names[] = {"a", "b", "c", "d"};
    for (int i = 0; i < 4; i++)
    {
        (void)settings.declare(names[i], NIVALO_SETTING_IS_LONG, values[i], NAN, NAN, NULL, NULL);
    }
    (void)settings.declare("text", NIVALO_SETTING_IS_STRING, &text, NAN, NAN, NULL, NULL);
    V11_CHECK(settings.count() == 5U && settings.prepare(), "declared");
    settings.start(store, DeviceId);
    settings.catalog(1U);
    const long Sets = 2000;
    std::atomic<bool> done{false};
    std::atomic<long> halves{0};
    std::atomic<long> applied{0};
    std::thread sketch([&] {
        while (!done.load())
        {
            if (settings.apply()) applied++;
            if (a != b || b != c || c != d || std::strcmp(text.c_str(), std::to_string(a).c_str()) != 0) halves++;
        }
        (void)settings.apply();
    });
    for (long rev = 1; rev <= Sets; rev++)
    {
        const std::string value = std::to_string(rev);
        std::vector<uint8_t> buffer;
        NivaloSettingsSet set;
        V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":1,\"rev\":" + value + ",\"values\":{\"a\":" + value + ",\"b\":" +
                               value + ",\"c\":" + value + ",\"d\":" + value + ",\"text\":\"" + value + "\"}}",
                           buffer, &set) &&
                      settings.check(set) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN,
                  "revision " << rev);
    }
    done.store(true);
    sketch.join();
    V11_CHECK(halves.load() == 0, halves.load() << " passes saw half a set");
    V11_CHECK(a == Sets && d == Sets && applied.load() > 0, "the last set: " << a << ", " << applied.load() << " applied");
    return 1;
}

// --- Taken once the sketch has it (S2, section 20.4 step 3) -----------------------------------------------------

// Sleep (section 8.5 with 20.4): a set is on its way to the sketch from its check until taken(), and the sleep poll
// waits for it (settling()), so that the board goes only with the set reported, or gets it again at the next wake.
int settlingCases()
{
    int checked = 0;
    context() = "a set is settling from its check until the sketch has copied it and the device has taken it";
    nvs().reset();
    NivaloDeviceStore store;
    V11_CHECK(store.initializeIdentity(DeviceId), "claim");
    double interval = 30;
    NivaloSettings settings;
    (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
    (void)settings.prepare();
    settings.start(store, DeviceId);
    settings.catalog(3U);
    (void)settings.apply();
    V11_CHECK(!settings.settling(), "settling with no set");
    static std::vector<uint8_t> buffer;
    static NivaloSettingsSet set;
    V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":1,\"values\":{\"interval\":60}}", buffer, &set) &&
                  settings.check(set) == NIVALO_SETTINGS_WRITE,
              "revision 1");
    V11_CHECK(settings.settling(), "not settling once checked");
    V11_CHECK(settings.write() == NIVALO_SETTINGS_WRITTEN && settings.settling(), "not settling once written");
    V11_CHECK(settings.apply() && interval == 60 && settings.settling(), "not settling once copied, before taken()");
    V11_CHECK(settings.taken() && !settings.settling(), "still settling once taken");
    // A set refused whole changes nothing: nothing settles.
    V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":2,\"values\":{\"interval\":1000}}", buffer, &set) &&
                  settings.check(set) == NIVALO_SETTINGS_REFUSED && !settings.settling(),
              "a refused set settles");
    checked++;
    return checked;
}

int takenCases()
{
    int checked = 0;
    context() = "a set is taken once the sketch has copied it";
    nvs().reset();
    NivaloDeviceStore store;
    V11_CHECK(store.initializeIdentity(DeviceId), "claim");
    {
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.catalog(3U);
        // Nothing stored: the first values of a boot go to the sketch all the same, and polls report them once it has
        // them.
        V11_CHECK(!settings.reportable() && !settings.apply() && settings.reportable(), "the defaults at the start");
        const auto receive = [&](const std::string &values, uint32_t rev) {
            static std::vector<uint8_t> buffer;
            static NivaloSettingsSet set;
            const bool parsed = parseSet("{\"kind\":\"settings\",\"cat\":3,\"rev\":" + std::to_string(rev) +
                                             ",\"values\":" + values + "}",
                                         buffer, &set);
            return parsed ? settings.check(set) : NIVALO_SETTINGS_IGNORED;
        };
        V11_CHECK(receive("{\"interval\":60}", 1U) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN,
                  "revision 1");
        // Written, not yet copied: polls report the one before, and its repeat waits for the sketch (no poll).
        V11_CHECK(!settings.taken() && pollSettings(settings) == "{\"cat\":3,\"rev\":0,\"values\":{\"interval\":30}}",
                  "reported before the sketch had it: " << pollSettings(settings));
        V11_CHECK(receive("{\"interval\":60}", 1U) == NIVALO_SETTINGS_IGNORED, "a repeat of the set the sketch hasn't copied");
        // A newer one replaces it: the sketch skips revision 1.
        V11_CHECK(receive("{\"interval\":90}", 2U) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN,
                  "revision 2");
        V11_CHECK(settings.apply() && interval == 90 && settings.taken() && !settings.taken() &&
                      pollSettings(settings) == "{\"cat\":3,\"rev\":2,\"values\":{\"interval\":90}}",
                  "revision 2 once copied: " << interval << " " << pollSettings(settings));
        V11_CHECK(receive("{\"interval\":90}", 2U) == NIVALO_SETTINGS_POLL, "the present set's repeat");
        // The same values under a new revision: copied all the same, then taken.
        V11_CHECK(receive("{\"interval\":90}", 3U) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN &&
                      !settings.taken() && !settings.apply() && settings.taken() &&
                      pollSettings(settings) == "{\"cat\":3,\"rev\":3,\"values\":{\"interval\":90}}",
                  "revision 3: " << pollSettings(settings));
        // A refusal stays until a newer set is taken.
        V11_CHECK(receive("{\"interval\":1000}", 4U) == NIVALO_SETTINGS_REFUSED, "revision 4 out of range");
        V11_CHECK(receive("{\"interval\":120}", 5U) == NIVALO_SETTINGS_WRITE && settings.write() == NIVALO_SETTINGS_WRITTEN &&
                      pollSettings(settings) ==
                          "{\"cat\":3,\"rev\":3,\"values\":{\"interval\":90},\"refused\":{\"rev\":4,\"why\":{\"interval\":\"range\"}}}",
                  "revision 5 before the sketch has it: " << pollSettings(settings));
        V11_CHECK(settings.apply() && settings.taken() &&
                      pollSettings(settings) == "{\"cat\":3,\"rev\":5,\"values\":{\"interval\":120}}",
                  "revision 5: " << pollSettings(settings));
    }
    checked++;

    // A default finer than a millionth is rounded (0.0000004 is 0): the sketch gets the rounded value at the start, so
    // what it holds is what polls report, also after a restart with a stored 0.
    context() = "the first values of a boot reach the sketch, also equal to the defaults";
    {
        NivaloDeviceStore deadbandStore;
        (void)deadbandStore.begin();
        for (int start = 0; start < 2; start++)
        {
            float deadband = 0.0000004f;
            NivaloSettings settings;
            V11_CHECK(settings.declare("deadband", NIVALO_SETTING_IS_FLOAT, &deadband, NAN, NAN, NULL, NULL) ==
                              NIVALO_SETTING_DECLARED &&
                          settings.prepare(),
                      "declared");
            settings.start(deadbandStore, OtherDeviceId);
            settings.catalog(1U);
            V11_CHECK(!settings.reportable() && settings.apply() && deadband == 0.0f && settings.reportable(),
                      "start " << start << ": the sketch kept " << deadband);
            if (start == 0)
            {
                // 0 chosen and confirmed: the next start reads it stored.
                std::vector<uint8_t> buffer;
                NivaloSettingsSet set;
                V11_CHECK(parseSet("{\"kind\":\"settings\",\"cat\":1,\"rev\":1,\"values\":{\"deadband\":0}}", buffer, &set) &&
                              settings.check(set) == NIVALO_SETTINGS_WRITE && writeAndTake(settings),
                          "0 taken");
            }
        }
    }
    checked++;

    // A restart: the stored values are offered to the sketch at once (no catalog, no connection), and polls report
    // them only once it has them. The device's start reading them again offers nothing new.
    context() = "the stored values reach the sketch before any connection";
    {
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        V11_CHECK(settings.apply() && interval == 120, "the sketch before the catalog: " << interval);
        settings.start(store, DeviceId);
        settings.catalog(3U);
        V11_CHECK(!settings.apply() && settings.reportable() &&
                      pollSettings(settings) == "{\"cat\":3,\"rev\":5,\"values\":{\"interval\":120}}",
                  "the second read: " << pollSettings(settings));
    }
    {
        double interval = 30;
        NivaloSettings settings;
        (void)settings.declare("interval", NIVALO_SETTING_IS_DOUBLE, &interval, 5, 600, NULL, NULL);
        (void)settings.prepare();
        settings.start(store, DeviceId);
        settings.catalog(3U);
        V11_CHECK(!settings.reportable(), "reported before the sketch had the stored values");
        (void)settings.apply();
        V11_CHECK(settings.reportable() && interval == 120, "not reportable once copied");
    }
    checked++;
    return checked;
}

// --- The settings' names beside the catalog (finding: an unreadable record isn't an absent one) -----------------

int namesCases()
{
    int checked = 0;
    context() = "settings' names that can't be read aren't taken as none";
    nvs().reset();
    NivaloDeviceStore store;
    V11_CHECK(store.initializeIdentity(DeviceId), "claim");
    NivaloCatalogSettings names;
    V11_CHECK(store.findCatalogSettings() == NIVALO_STORE_MISSING &&
                  store.loadCatalogSettings(DeviceId, &names) == NIVALO_STORE_MISSING,
              "none stored");
    NivaloCatalogSettings stored;
    std::snprintf(stored.owner, sizeof(stored.owner), "%s", DeviceId);
    stored.liveCount = 1U;
    std::snprintf(stored.live[0].name, sizeof(stored.live[0].name), "Mode");
    std::vector<uint8_t> blob(NivaloCatalogSettingsBlobBytes);
    blob.resize(nivaloEncodeCatalogSettings(stored, blob.data(), blob.size()));
    V11_CHECK(!blob.empty(), "encode");
    FakeNvs::Entry entry;
    entry.isBlob = true;
    entry.bytes = blob;
    nvs().entries["nivalo-dev/catalogSet"] = entry;
    V11_CHECK(store.findCatalogSettings() == NIVALO_STORE_OK && store.loadCatalogSettings(DeviceId, &names) == NIVALO_STORE_OK &&
                  std::strcmp(names.live[0].name, "Mode") == 0,
              "stored");
    V11_CHECK(store.loadCatalogSettings(OtherDeviceId, &names) == NIVALO_STORE_MISSING, "another identity's");
    nvs().lookupErrors["nivalo-dev/catalogSet"] = ESP_FAIL;
    V11_CHECK(store.findCatalogSettings() == NIVALO_STORE_UNREADABLE &&
                  store.loadCatalogSettings(DeviceId, &names) == NIVALO_STORE_UNREADABLE,
              "a failed lookup read as none");
    nvs().lookupErrors.clear();
    nvs().unreadable.insert("nivalo-dev/catalogSet");
    V11_CHECK(store.loadCatalogSettings(DeviceId, &names) == NIVALO_STORE_UNREADABLE, "a failed read read as none");
    nvs().unreadable.clear();
    nvs().entries["nivalo-dev/catalogSet"].bytes[5] ^= 1U;
    V11_CHECK(store.loadCatalogSettings(DeviceId, &names) == NIVALO_STORE_CORRUPT, "a damaged record read as none");
    checked++;
    return checked;
}

void writeSamples()
{
    const char *path = std::getenv("NIVALO_SETTINGS_SAMPLES");
    if (path == NULL || path[0] == '\0') return;
    DynamicJsonDocument document(4U * 1024U * 1024U);
    JsonArray list = document.to<JsonArray>();
    for (const std::string &payload : samples())
    {
        JsonObject sample = list.createNestedObject();
        sample["topic"] = std::string("nivalo/v1.1/devices/") + DeviceId + "/x/up";
        sample["payload"] = payload;
        sample["receivedAt"] = "2026-11-24T12:00:06Z";
    }
    std::ofstream output(path, std::ios::binary);
    serializeJson(document, output);
}
} // namespace

int main()
{
    int checked = 0;
    checked += deviceVectorCases();
    checked += numberCases();
    checked += powerCutCases();
    checked += declarationCases();
    checked += trialCases();
    checked += handoverCases();
    checked += takenCases();
    checked += settlingCases();
    checked += namesCases();
    writeSamples();
    return finish("v1.2 settings", checked);
}
