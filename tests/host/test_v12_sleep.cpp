// Sleep (protocol v1.2, specs/cloud-mqtt-v1.1.md section 8.5 with 8.1's end and 18.2), the device's side: the
// poll's and the end's backBy as fixtures/v1.2/vectors/sleep.json has them, the device's answer to every welcome
// those vectors give a sleep poll, and what NivaloSleep decides on its own: when it may ask (only with nothing
// left), when it may go, when a board that can't reach Nivalo sleeps all the same, and for how long.

#include "NivaloDownlink.h"
#include "NivaloSleep.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"
#include "v11_test_support.h"

#include <memory>
#include <string>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
// 2026-11-24T12:00:00Z, the vectors' day.
const int64_t Noon = 1795521600000LL;

int64_t utc(const char *text)
{
    int64_t ms = 0;
    V11_CHECK(nivaloParseUtc(text, &ms), "not a time: " << text);
    return ms;
}

const char *actionName(NivaloSleep::Action action)
{
    switch (action)
    {
    case NivaloSleep::STAY: return "stay";
    case NivaloSleep::POLL: return "poll";
    case NivaloSleep::END_AND_SLEEP: return "end and sleep";
    case NivaloSleep::SLEEP_SILENT: return "sleep silent";
    case NivaloSleep::RECONNECT: return "reconnect";
    }
    return "?";
}

// A claimed board, online in a welcomed connection that agreed sleep, with nothing of its own left: what lets it ask.
NivaloSleepFacts ready(int64_t nowMs)
{
    NivaloSleepFacts facts;
    facts.nowMs = nowMs;
    facts.claimed = true;
    facts.clockValid = true;
    facts.utcMs = Noon + nowMs;
    facts.connected = true;
    facts.welcomed = true;
    facts.sleepAgreed = true;
    return facts;
}

// A welcome as the server publishes it on x/down, through the device's parser.
bool parsedWelcome(const std::string &payload, NivaloWelcome *welcome)
{
    const std::string envelope =
        std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000aa\",\"deviceId\":\"") +
        DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"session\":{\"boot\":8,\"connection\":1},\"payload\":" +
        payload + "}";
    NivaloTopics topics;
    topics.configure(DeviceId);
    std::vector<uint8_t> writable(envelope.begin(), envelope.end());
    return nivaloParseXDown(topics, topics.xDown(), writable.data(), writable.size(), welcome) == NIVALO_XDOWN_WELCOME;
}

NivaloWelcome welcomeOf(uint32_t q, const char *work, int64_t backByMs)
{
    char backBy[NivaloV11::UtcCapacity] = {0};
    std::string payload = std::string("{\"kind\":\"welcome\",\"q\":") + std::to_string(q) +
                          ",\"features\":[\"settings\",\"sleep\",\"store\",\"trial\"],\"work\":\"" + work + "\"";
    if (backByMs != 0 && nivaloFormatUtc(backByMs, backBy, sizeof(backBy)))
    {
        payload += std::string(",\"backBy\":\"") + backBy + "\"";
    }
    payload += "}";
    NivaloWelcome welcome;
    V11_CHECK(parsedWelcome(payload, &welcome), "welcome not taken: " << payload);
    return welcome;
}

// A sleep that has asked and sent its poll q at nowMs; the poll's backBy is returned.
int64_t asked(NivaloSleep &sleep, uint32_t q, int64_t nowMs)
{
    const NivaloSleep::Action action = sleep.decide(ready(nowMs));
    V11_CHECK(action == NivaloSleep::POLL, "asked for no poll: " << actionName(action));
    const int64_t backBy = sleep.pollBackByMs();
    sleep.polled(q, nowMs, true);
    return backBy;
}

// --- The vectors ---------------------------------------------------------------------------------------------------

// The poll's and the end's backBy, built by the device, against every poll and end with backBy in the vectors (the
// device writes milliseconds, so the values are compared, the rest byte for byte).
int wireCases(JsonObjectConst root)
{
    int checked = 0;
    for (JsonObjectConst testCase : root["cases"].as<JsonArrayConst>())
    {
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            context() = std::string("sleep.json ") + str(testCase["id"]) + " " + str(step["do"]);
            const bool poll = std::string(str(step["do"])) == "poll" && !step["poll"]["backBy"].isNull();
            const bool end = std::string(str(step["do"])) == "availability" &&
                             std::string(str(step["payload"]["kind"])) == "end" && !step["payload"]["backBy"].isNull();
            if (!poll && !end)
            {
                continue;
            }
            JsonObjectConst expected = poll ? step["poll"].as<JsonObjectConst>() : step["payload"].as<JsonObjectConst>();
            const int64_t backBy = utc(str(expected["backBy"]));
            char payload[NivaloEndPayloadCapacity + 64U];
            size_t length = 0U;
            if (poll)
            {
                NivaloPoll built;
                built.q = expected["q"].as<uint32_t>();
                built.backByMs = backBy;
                length = nivaloPollPayload(built, payload, sizeof(payload));
            }
            else
            {
                NivaloEpoch epoch;
                epoch.boot = expected["boot"].as<uint32_t>();
                epoch.connection = expected["connection"].as<uint32_t>();
                V11_CHECK(std::string(str(expected["reason"])) == "shutdown", "a Will with backBy in the vectors");
                V11_CHECK(nivaloEndPayload(epoch, false, payload, sizeof(payload), backBy) == 0U,
                          "a Will was built with backBy");
                length = nivaloEndPayload(epoch, true, payload, sizeof(payload), backBy);
            }
            V11_CHECK(length > 0U, "not built");
            DynamicJsonDocument built(1024);
            V11_CHECK(!deserializeJson(built, payload, length), "not JSON: " << std::string(payload, length));
            V11_CHECK(utc(str(built["backBy"])) == backBy, "backBy " << str(built["backBy"]));
            built.remove("backBy");
            DynamicJsonDocument rest(1024);
            rest.set(expected);
            rest.remove("backBy");
            V11_CHECK(compact(built.as<JsonVariantConst>()) == compact(rest.as<JsonVariantConst>()),
                      compact(built.as<JsonVariantConst>()) << " expected " << compact(rest.as<JsonVariantConst>()));
            checked++;
        }
    }
    // The largest end fits its buffer.
    context() = "the largest end";
    NivaloEpoch largest;
    largest.boot = 4294967295UL;
    largest.connection = 4294967295UL;
    char end[NivaloEndPayloadCapacity];
    V11_CHECK(nivaloEndPayload(largest, true, end, sizeof(end), utc("2099-12-31T23:59:59.999Z")) > 0U,
              "doesn't fit NivaloEndPayloadCapacity");
    checked++;
    return checked;
}

// Every welcome the vectors give a sleep poll in a connection that agreed sleep, as the device takes it: only sleep
// with the poll's backBy lets it go (8.5 item 2); wait, none and anything else keep it, and it asks again once
// 5 s have passed without a downlink (item 3); no answer at all lets it go 15 s after the poll (item 4). The device's
// own backBy stands in for the vector's.
int answerCases(JsonObjectConst root)
{
    int checked = 0;
    for (JsonObjectConst testCase : root["cases"].as<JsonArrayConst>())
    {
        bool sleepOn = false;
        for (JsonVariantConst feature : testCase["switchedOn"].as<JsonArrayConst>())
        {
            sleepOn = sleepOn || std::string(str(feature)) == "sleep";
        }
        unsigned index = 0U;
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            index++;
            if (std::string(str(step["do"])) != "poll" || step["poll"]["backBy"].isNull() || !sleepOn)
            {
                continue;
            }
            context() = std::string("sleep.json ") + str(testCase["id"]) + " step " + std::to_string(index);
            NivaloSleep sleep;
            sleep.begin(0);
            (void)sleep.request(3600U, 0);
            const uint32_t q = step["poll"]["q"].as<uint32_t>();
            const int64_t ours = asked(sleep, q, 1000);
            JsonVariantConst answer = step["expect"]["answer"];
            if (answer.isNull())
            {
                V11_CHECK(sleep.decide(ready(1000 + NivaloSleep::AnswerWaitMs - 1)) == NivaloSleep::STAY,
                          "went before 15 s without an answer");
                V11_CHECK(sleep.decide(ready(1000 + NivaloSleep::AnswerWaitMs)) == NivaloSleep::END_AND_SLEEP &&
                              sleep.endBackByMs() == ours,
                          "didn't go 15 s after its unanswered poll");
                checked++;
                continue;
            }
            const std::string work = str(answer["work"]);
            const bool sameBackBy = !answer["backBy"].isNull() &&
                                    utc(str(answer["backBy"])) == utc(str(step["poll"]["backBy"]));
            NivaloWelcome welcome = welcomeOf(answer["q"].as<uint32_t>(), work.c_str(), sameBackBy ? ours : 0);
            sleep.welcomed(welcome, 2000);
            const NivaloSleep::Action action = sleep.decide(ready(2000));
            if (work == "sleep" && sameBackBy)
            {
                V11_CHECK(action == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == ours,
                          "a grant didn't let it go: " << actionName(action));
            }
            else
            {
                V11_CHECK(action == NivaloSleep::STAY, work << " let it go: " << actionName(action));
                V11_CHECK(sleep.decide(ready(2000 + NivaloSleep::QuietMs - 1)) == NivaloSleep::STAY,
                          "asked again within 5 s");
                V11_CHECK(sleep.decide(ready(2000 + NivaloSleep::QuietMs)) == NivaloSleep::POLL,
                          "didn't ask again once quiet");
            }
            checked++;
        }
    }
    return checked;
}

// --- The rest of 8.5, and the SDK's own rules (S1 to S5) -----------------------------------------------------------

int requestCases()
{
    int checked = 0;
    context() = "S1: limited to 5 s - 7 days; the latest call counts; 0 takes it back";
    {
        NivaloSleep sleep;
        V11_CHECK(sleep.request(3U, 0) == NivaloSleep::RAISED && sleep.requestedSeconds() == 5U, "3 s");
        V11_CHECK(sleep.request(8U * 24U * 3600U, 0) == NivaloSleep::LOWERED &&
                      sleep.requestedSeconds() == NivaloSleep::MaximumSeconds,
                  "8 days");
        V11_CHECK(sleep.request(900U, 0) == NivaloSleep::AS_ASKED && sleep.requestedSeconds() == 900U, "900 s");
        V11_CHECK(sleep.request(0U, 0) == NivaloSleep::AS_ASKED && sleep.requestedSeconds() == 0U, "taken back");
        checked++;
    }
    context() = "S1: taken back while the sleep poll is open, its grant starts a new connection";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        (void)sleep.request(0U, 1500);
        V11_CHECK(sleep.decide(ready(1600)) == NivaloSleep::STAY, "went after it was taken back");
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 2000);
        V11_CHECK(sleep.decide(ready(2000)) == NivaloSleep::RECONNECT, "the unused grant kept the connection");
        V11_CHECK(sleep.decide(ready(3000)) == NivaloSleep::STAY, "asked again without a request");
        checked++;
    }
    return checked;
}

int onlyWhenNothingIsLeftCases()
{
    int checked = 0;
    struct Blocker
    {
        const char *name;
        void (*set)(NivaloSleepFacts &facts);
    };
    const Blocker blockers[] = {
        {"busy", [](NivaloSleepFacts &f) { f.busy = true; }},
        {"a result not yet published", [](NivaloSleepFacts &f) { f.resultUnsent = true; }},
        {"a set being written", [](NivaloSleepFacts &f) { f.writingSet = true; }},
        {"readings not yet handed over", [](NivaloSleepFacts &f) { f.readingsUnsent = true; }},
        {"a poll open", [](NivaloSleepFacts &f) { f.pollOpen = true; }},
        {"no valid clock", [](NivaloSleepFacts &f) { f.clockValid = false; }},
        {"on trial", [](NivaloSleepFacts &f) { f.onTrial = true; }},
        {"no claim", [](NivaloSleepFacts &f) { f.claimed = false; }},
        {"setup open", [](NivaloSleepFacts &f) { f.setupOpen = true; }},
    };
    for (const Blocker &blocker : blockers)
    {
        context() = std::string("S2/S4: no sleep poll with ") + blocker.name;
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(1000);
        blocker.set(facts);
        const NivaloSleep::Action action = sleep.decide(facts);
        V11_CHECK(action == NivaloSleep::STAY && sleep.pollBackByMs() == 0, actionName(action));
        V11_CHECK(sleep.decide(ready(2000)) == NivaloSleep::POLL, "didn't ask once it was clear");
        checked++;
    }

    context() = "S2: something that began after the poll keeps the board: the unused grant starts a new connection";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        NivaloSleepFacts facts = ready(1500);
        facts.busy = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::RECONNECT, "went while busy");
        checked++;
    }

    context() = "S2: a result or readings that came after the poll don't hold a grant (they go before the end)";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        NivaloSleepFacts facts = ready(1500);
        facts.resultUnsent = true;
        facts.readingsUnsent = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP, "held");
        checked++;
    }

    context() = "8.5 item 2: sleep with another backBy doesn't let it go";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy + 1000), 1500);
        V11_CHECK(sleep.decide(ready(1500)) == NivaloSleep::STAY, "another backBy let it go");
        checked++;
    }

    context() = "8.5 item 2: a grant whose backBy is too close by now: the board stays, in a new connection";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(5U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        // backBy itself is the limit: once it is here, no sleep ends before it.
        const int64_t late = 1000 + (backBy - (Noon + 1000));
        V11_CHECK(sleep.decide(ready(late)) == NivaloSleep::RECONNECT, "went too late");
        checked++;
    }

    context() = "8.5 item 3: a downlink after wait puts the next sleep poll 5 s after it";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        (void)asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "wait", 0), 1500);
        sleep.downlink(4000);
        V11_CHECK(sleep.decide(ready(8999)) == NivaloSleep::STAY, "asked within 5 s of the downlink");
        V11_CHECK(sleep.decide(ready(9000)) == NivaloSleep::POLL, "didn't ask 5 s after it");
        checked++;
    }

    context() = "8.5: a welcome for another q doesn't answer the sleep poll";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(3U, "sleep", backBy), 1500);
        V11_CHECK(sleep.decide(ready(1500)) == NivaloSleep::STAY, "another q let it go");
        checked++;
    }

    context() = "8.5 item 4: no answer, but busy at 15 s: it waits, and goes once clear";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        NivaloSleepFacts facts = ready(16000);
        facts.busy = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went while busy");
        V11_CHECK(sleep.decide(ready(20000)) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == backBy,
                  "didn't go once clear");
        checked++;
    }

    context() = "8.5 item 5 / 18.2: the connection ends with its sleep poll: nothing of it counts in the next";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.connectionEnded();
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        V11_CHECK(sleep.decide(ready(1500)) == NivaloSleep::POLL, "a grant of the ended connection counted");
        checked++;
    }

    context() = "8.5: without sleep agreed the board still sleeps, with an end without backBy";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(1000);
        facts.sleepAgreed = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0 &&
                      sleep.timerMs() == 899000,
                  "didn't go without backBy");
        checked++;
    }
    return checked;
}

int offlineCases()
{
    int checked = 0;
    context() = "S3: claimed but never welcomed: a minute after the call, without a word, keeping the rhythm";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 2000);
        NivaloSleepFacts facts = ready(61999);
        facts.connected = false;
        facts.welcomed = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went within the minute");
        // A call on every pass doesn't move the minute.
        (void)sleep.request(900U, 61999);
        facts.nowMs = 62000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT && sleep.timerMs() == 2000 + 900000 - 62000,
                  "didn't go silently, or lost the rhythm: " << sleep.timerMs());
        checked++;
    }
    context() = "S3: connected but never welcomed (the server away): a plain end after the minute";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(59999);
        facts.welcomed = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went within the minute");
        facts.nowMs = 60000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0,
                  "stayed for a server that is away, or told a sleep it wasn't granted");
        checked++;
    }
    context() = "S3: the minute counts from the device's start when the call came before it";
    {
        NivaloSleep sleep;
        (void)sleep.request(900U, 1000);
        sleep.begin(30000);
        NivaloSleepFacts facts = ready(89999);
        facts.connected = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went within a minute of the start");
        facts.nowMs = 90000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT, "didn't go a minute after the start");
        checked++;
    }
    context() = "S3: offline, what runs on the board finishes first; a result in the journal doesn't hold it";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(70000);
        facts.connected = false;
        facts.busy = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went while busy");
        // The minute counts again from the end of the work; the result in the journal goes at the next start.
        facts.busy = false;
        facts.resultUnsent = true;
        facts.readingsUnsent = true;
        facts.nowMs = 130000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT, "an unsent result held it");
        checked++;
    }
    context() = "S3: a start longer than the interval sleeps the shortest sleep";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(30U, 0);
        NivaloSleepFacts facts = ready(60000);
        facts.connected = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT && sleep.timerMs() == NivaloSleep::ShortestSleepMs,
                  "timer " << sleep.timerMs());
        checked++;
    }
    context() = "S4: without a claim, or with setup open, it never sleeps, also offline";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(600000);
        facts.connected = false;
        facts.claimed = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "slept without a claim");
        facts.claimed = true;
        facts.setupOpen = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "slept with setup open");
        checked++;
    }
    return checked;
}

// A wake without Wi-Fi (#189): the first such wake has its minute; from the second in a row, a wake without a join
// sleeps again after 10 s, but every eighth (the 9th, 17th...) has its minute too; a join gives the minute back; what
// RTC memory keeps of the count, and what a start takes.
int noWifiCases()
{
    int checked = 0;
    // A wake that didn't join: no address yet, no clock, no connection.
    const auto unjoined = [](int64_t nowMs) {
        NivaloSleepFacts facts = ready(nowMs);
        facts.clockValid = false;
        facts.connected = false;
        facts.welcomed = false;
        facts.sleepAgreed = false;
        return facts;
    };
    context() = "#189: the first wake without Wi-Fi has its minute";
    {
        NivaloSleep sleep;
        sleep.begin(0, 0U);
        (void)sleep.request(900U, 0);
        V11_CHECK(sleep.decide(unjoined(59999)) == NivaloSleep::STAY, "the first wake without Wi-Fi went within the minute");
        V11_CHECK(sleep.decide(unjoined(60000)) == NivaloSleep::SLEEP_SILENT && !sleep.gaveUpWithoutWifi(),
                  "the first wake without Wi-Fi didn't go after its minute, or said it gave up after 10 s");
        checked++;
    }
    context() = "#189: from the second wake in a row without Wi-Fi, 10 s";
    {
        for (uint32_t before : {1U, 3U, 7U, 9U})
        {
            NivaloSleep sleep;
            sleep.begin(0, before);
            (void)sleep.request(900U, 0);
            V11_CHECK(sleep.decide(unjoined(9999)) == NivaloSleep::STAY, "went within 10 s");
            V11_CHECK(sleep.decide(unjoined(10000)) == NivaloSleep::SLEEP_SILENT && sleep.gaveUpWithoutWifi() &&
                          sleep.timerMs() == 900000 - 10000,
                      "didn't go silently 10 s after the start, or lost the rhythm: " << sleep.timerMs());
        }
        checked++;
    }
    context() = "#189: every eighth wake in a row without Wi-Fi, the 9th and the 17th, has its minute";
    {
        for (uint32_t before : {8U, 16U})
        {
            NivaloSleep sleep;
            sleep.begin(0, before);
            (void)sleep.request(900U, 0);
            V11_CHECK(sleep.decide(unjoined(10000)) == NivaloSleep::STAY && sleep.decide(unjoined(59999)) == NivaloSleep::STAY,
                      "the wake after " << before << " without Wi-Fi went within its minute");
            V11_CHECK(sleep.decide(unjoined(60000)) == NivaloSleep::SLEEP_SILENT && !sleep.gaveUpWithoutWifi(),
                      "the wake after " << before << " without Wi-Fi didn't go after its minute, or said 10 s");
        }
        checked++;
    }
    context() = "#189: a join gives the minute back, also one that comes after a few seconds";
    {
        NivaloSleep sleep;
        sleep.begin(0, 4U);
        (void)sleep.request(900U, 0);
        V11_CHECK(sleep.decide(unjoined(5000)) == NivaloSleep::STAY, "went within 10 s");
        NivaloSleepFacts joined = unjoined(10000);
        joined.wifiJoined = true;
        V11_CHECK(sleep.decide(joined) == NivaloSleep::STAY, "a wake that joined went after 10 s");
        joined.nowMs = 59999;
        V11_CHECK(sleep.decide(joined) == NivaloSleep::STAY, "a wake that joined went within the minute");
        joined.nowMs = 60000;
        V11_CHECK(sleep.decide(joined) == NivaloSleep::SLEEP_SILENT && !sleep.gaveUpWithoutWifi(),
                  "a wake that joined didn't go after its minute, or said it gave up after 10 s");
        checked++;
    }
    context() = "#189: a join seen at the last look takes the short give-up back";
    {
        NivaloSleep sleep;
        sleep.begin(0, 2U);
        (void)sleep.request(900U, 0);
        V11_CHECK(sleep.decide(unjoined(10000)) == NivaloSleep::SLEEP_SILENT && sleep.gaveUpWithoutWifi(),
                  "the third wake without Wi-Fi didn't give up after 10 s");
        NivaloSleepFacts joined = unjoined(10050);
        joined.wifiJoined = true;
        V11_CHECK(sleep.lastLook(joined, NivaloSleep::SLEEP_SILENT) == NivaloSleep::STAY && !sleep.gaveUpWithoutWifi(),
                  "a join at the last look didn't take the short give-up back");
        joined.nowMs = 59999;
        V11_CHECK(sleep.decide(joined) == NivaloSleep::STAY, "after a join at the last look, the wake went within its minute");
        // Without a join the short sleep goes; and a join doesn't hold a silent sleep after the minute.
        NivaloSleep other;
        other.begin(0, 2U);
        (void)other.request(900U, 0);
        V11_CHECK(other.decide(unjoined(10000)) == NivaloSleep::SLEEP_SILENT &&
                      other.lastLook(unjoined(10050), NivaloSleep::SLEEP_SILENT) == NivaloSleep::SLEEP_SILENT,
                  "the short sleep didn't go at the last look without a join");
        NivaloSleep minute;
        minute.begin(0, 0U);
        (void)minute.request(900U, 0);
        joined.nowMs = 60000;
        V11_CHECK(minute.decide(joined) == NivaloSleep::SLEEP_SILENT &&
                      minute.lastLook(joined, NivaloSleep::SLEEP_SILENT) == NivaloSleep::SLEEP_SILENT,
                  "a wake that joined and had its minute didn't go at the last look");
        checked++;
    }
    context() = "#189: the count through the sleep, and what a start takes of it";
    {
        V11_CHECK(NivaloWifiMisses::after(0U, false).taken(true) == 1U && NivaloWifiMisses::after(3U, false).taken(true) == 4U,
                  "a wake without a join wasn't counted");
        V11_CHECK(NivaloWifiMisses::after(3U, true).taken(true) == 0U, "a join didn't set the count back to 0");
        V11_CHECK(NivaloWifiMisses::after(0xFFFFFFFFUL, false).taken(true) == 0xFFFFFFFFUL, "the count wrapped");
        // A start that isn't the wake from a deep sleep (a power cut, a reset), a broken value, or nothing kept: none.
        V11_CHECK(NivaloWifiMisses::after(3U, false).taken(false) == 0U, "a start that isn't a wake took the count");
        NivaloWifiMisses broken = NivaloWifiMisses::after(3U, false);
        broken.count = 5U;
        V11_CHECK(broken.taken(true) == 0U, "a broken count was taken");
        broken = NivaloWifiMisses::after(3U, false);
        broken.magic ^= 1U;
        V11_CHECK(broken.taken(true) == 0U, "a record without its mark was taken");
        const NivaloWifiMisses none = NivaloWifiMisses();
        V11_CHECK(none.taken(true) == 0U, "an empty record was taken as a count");
        checked++;
    }
    return checked;
}

int backByCases()
{
    int checked = 0;
    // For every interval: the poll's backBy is 5 s to 7 days after its sentAt (back-by), in whole seconds, and a
    // grant's timer, at the slow clock's worst, still leaves the join allowance before backBy.
    const uint32_t intervals[] = {5U, 60U, 900U, 3600U, 86400U, NivaloSleep::MaximumSeconds};
    for (uint32_t interval : intervals)
    {
        context() = std::string("S5: backBy and the timer for ") + std::to_string(interval) + " s";
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(interval, 0);
        const int64_t nowMs = 8000;
        const int64_t sentAt = Noon + nowMs;
        const int64_t backBy = asked(sleep, 2U, nowMs);
        V11_CHECK(backBy % 1000 == 0, "not whole seconds");
        V11_CHECK(backBy >= sentAt + 5000 && backBy <= sentAt + (int64_t)NivaloSleep::MaximumSeconds * 1000LL,
                  "backBy " << (backBy - sentAt) << " ms after sentAt");
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), nowMs + 300);
        V11_CHECK(sleep.decide(ready(nowMs + 300)) == NivaloSleep::END_AND_SLEEP, "didn't go");
        const int64_t timer = sleep.timerMs();
        const int64_t worst = timer + timer * (int64_t)NivaloSleep::ClockErrorPermille / 1000LL;
        V11_CHECK(Noon + nowMs + 300 + worst <= backBy, "past backBy at the clock's worst: timer " << timer);
        // Below 7 days, backBy leaves the next start its join allowance after the planned wake.
        V11_CHECK(interval == NivaloSleep::MaximumSeconds ||
                      backBy - (Noon + nowMs + 300 + timer) >= NivaloSleep::JoinAllowanceMs,
                  "no room to join: " << (backBy - (Noon + nowMs + 300 + timer)));
        // The rhythm: the next start is due at this start plus the interval (from the start, not from the sleep),
        // unless that is beyond what backBy allows.
        const int64_t fromStart = (int64_t)interval * 1000LL - (nowMs + 300);
        const int64_t planned = fromStart >= NivaloSleep::ShortestSleepMs ? fromStart : NivaloSleep::ShortestSleepMs;
        V11_CHECK(timer <= planned && (interval == NivaloSleep::MaximumSeconds || timer == planned),
                  "timer " << timer << " for a planned " << planned);
        checked++;
    }
    return checked;
}

// The coordinator's answer to the first step: the interval from the call, every wait for Nivalo ends, backBy as the
// timer's only limit, and the outage access point.
int answerToFirstStepCases()
{
    int checked = 0;
    context() = "the interval counts from the call: an hour asked after three hours awake is an hour";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        const int64_t threeHours = 3LL * 3600000LL;
        (void)sleep.request(3600U, threeHours);
        const int64_t backBy = asked(sleep, 2U, threeHours + 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), threeHours + 1500);
        V11_CHECK(sleep.decide(ready(threeHours + 1500)) == NivaloSleep::END_AND_SLEEP &&
                      sleep.timerMs() == 3600000 - 1500,
                  "timer " << sleep.timerMs());
        checked++;
    }
    context() = "the same value again keeps the rhythm; another value counts from its own call";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        (void)sleep.request(900U, 50000);
        NivaloSleepFacts facts = ready(60000);
        facts.sleepAgreed = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.timerMs() == 900000 - 60000,
                  "a repeated call moved the wake: " << sleep.timerMs());
        // "Seconds until the next quarter", asked on every pass: the wake stays on the quarter.
        NivaloSleep quarter;
        quarter.begin(0);
        (void)quarter.request(890U, 10000);
        (void)quarter.request(880U, 20000);
        facts.nowMs = 30000;
        V11_CHECK(quarter.decide(facts) == NivaloSleep::END_AND_SLEEP && quarter.timerMs() == 900000 - 30000,
                  "timer " << quarter.timerMs());
        checked++;
    }
    context() = "every wait ends: a poll of the connection that is never answered";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        sleep.downlink(2000);
        NivaloSleepFacts facts = ready(61999);
        facts.pollOpen = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "gave up within a minute of the last message");
        facts.nowMs = 62000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0,
                  "kept waiting for an answer, or told a sleep it wasn't granted");
        checked++;
    }
    context() = "every wait ends: a receipt that doesn't come";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        sleep.downlink(5000);
        NivaloSleepFacts facts = ready(64999);
        facts.readingsUnsent = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "gave up too early");
        facts.nowMs = 65000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0, "kept waiting");
        checked++;
    }
    context() = "every wait ends: a clock that never gets valid, without a connection";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(60000);
        facts.connected = false;
        facts.welcomed = false;
        facts.clockValid = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT, "kept waiting for the clock");
        checked++;
    }
    context() = "a short drop after a long time awake isn't a silent sleep at once";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(300000);
        facts.readingsUnsent = true;
        sleep.downlink(300000);
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went with readings unsent");
        sleep.connectionEnded();
        facts.connected = false;
        facts.welcomed = false;
        facts.nowMs = 300600;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "slept at once after the drop");
        facts.nowMs = 360000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT, "didn't go a minute after the last message");
        checked++;
    }
    context() = "the board's own work and the server's wait hold it longer than a minute";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(120000);
        facts.connected = false;
        facts.busy = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went while busy");
        // wait after wait, two minutes long: each answer is a message, so the board stays and asks again.
        NivaloSleep waiting;
        waiting.begin(0);
        (void)waiting.request(900U, 0);
        // Each round: the sleep poll, wait 200 ms later, and the next poll once 5 s have passed without a downlink;
        // asked() checks that the board asks again every time instead of going.
        uint32_t q = 2U;
        int64_t answeredAt = 0;
        for (int64_t at = 1000; at < 121000; at = answeredAt + NivaloSleep::QuietMs)
        {
            (void)asked(waiting, q, at);
            answeredAt = at + 200;
            waiting.welcomed(welcomeOf(q, "wait", 0), answeredAt);
            q++;
        }
        V11_CHECK(waiting.decide(ready(answeredAt + 1000)) == NivaloSleep::STAY, "went while the server said wait");
        checked++;
    }
    context() = "settings: a set that comes with the sleep poll's wait is copied and reported before the board goes";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        (void)asked(sleep, 2U, 1000);
        // wait: a set is to be sent, and it comes right after the welcome.
        sleep.welcomed(welcomeOf(2U, "wait", 0), 1200);
        sleep.downlink(1300);
        NivaloSleepFacts facts = ready(6300);
        facts.writingSet = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "asked to sleep with a set the sketch hasn't copied");
        // Copied and taken at 7 s: the settings' own poll reports it, and its answer comes at 7.2 s.
        sleep.welcomed(welcomeOf(3U, "none", 0), 7200);
        V11_CHECK(sleep.decide(ready(12199)) == NivaloSleep::STAY, "asked within 5 s of the report's answer");
        const int64_t backBy = asked(sleep, 4U, 12200);
        sleep.welcomed(welcomeOf(4U, "sleep", backBy), 12400);
        V11_CHECK(sleep.decide(ready(12400)) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == backBy,
                  "didn't go once the set was reported");
        checked++;
    }
    context() = "settings: a set the sketch never copies holds the board a minute at most; it comes again at the next wake";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        (void)asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "wait", 0), 1200);
        sleep.downlink(1300);
        NivaloSleepFacts facts = ready(61299);
        facts.writingSet = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "gave up within a minute of the set");
        facts.nowMs = 61300;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0,
                  "the set held the board past the minute, or a sleep was told that wasn't granted");
        checked++;
    }
    context() = "backBy is the timer's only limit: 15 s without an answer still sleeps a short interval";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(5U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        V11_CHECK(sleep.decide(ready(16000)) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == backBy &&
                      sleep.timerMs() == NivaloSleep::ShortestSleepMs,
                  "timer " << sleep.timerMs());
        checked++;
    }
    context() = "the outage access point holds the board only with a station joined";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(60000);
        facts.connected = false;
        facts.welcomed = false;
        facts.outageAccessPointJoined = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "slept while somebody changes the network");
        facts.outageAccessPointJoined = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT, "the outage access point alone held it");
        checked++;
    }
    return checked;
}

// The deep review's first round: the first welcome's pass, stored readings and the snapshot before the sleep poll;
// work that comes at the decision; a request taken back at the last look; the 15 s from the first send the socket
// took.
int firstRoundCases()
{
    int checked = 0;
    context() = "1: the pass of the connection's first welcome never asks; the next one may";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(3000);
        facts.firstWelcomeThisPass = true;
        facts.firstWelcomeAtMs = 3000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "asked in the first welcome's pass");
        facts.nowMs = 3010;
        facts.firstWelcomeThisPass = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::POLL, "didn't ask in the next pass");
        checked++;
    }
    context() = "1: a wake with stored readings and variables: welcome, batches and receipts, snapshot, poll 2";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        // What goes on the wire, pass by pass: the board's own messages and, when it may, the sleep poll.
        std::vector<std::string> wire;
        struct Pass
        {
            int64_t atMs;
            const char *sent;
            bool firstWelcome;
            bool stored;
            bool snapshotOwed;
        };
        // The welcome agreed store; the spool has two batches; the reporter owes the snapshot from the welcome on.
        const Pass passes[] = {
            {3000, "welcome", true, true, true},     {3020, "batch 1", false, true, true},
            {3300, "receipt 1", false, true, true},  {4320, "batch 2", false, true, true},
            {4600, "receipt 2", false, false, true}, {4700, "snapshot", false, false, true},
            {4710, "", false, false, false},
        };
        for (const Pass &pass : passes)
        {
            if (pass.sent[0] != '\0') wire.push_back(pass.sent);
            NivaloSleepFacts facts = ready(pass.atMs);
            facts.firstWelcomeThisPass = pass.firstWelcome;
            facts.firstWelcomeAtMs = 3000;
            facts.storedWaiting = pass.stored;
            facts.readingsUnsent = pass.snapshotOwed;
            if (sleep.decide(facts) == NivaloSleep::POLL)
            {
                wire.push_back("poll 2");
                break;
            }
        }
        const std::vector<std::string> expected = {"welcome",   "batch 1",  "receipt 1", "batch 2",
                                                   "receipt 2", "snapshot", "poll 2"};
        std::string order;
        for (const std::string &each : wire) order += each + "; ";
        V11_CHECK(wire == expected, "the order on the wire: " << order);
        checked++;
    }
    context() = "1: stored readings hold the sleep poll for a minute after the first welcome, no longer";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        // The welcome, and nothing from the server after it.
        sleep.downlink(3000);
        NivaloSleepFacts facts = ready(3000 + NivaloSleep::StoredDrainMs - 1);
        facts.firstWelcomeAtMs = 3000;
        facts.storedWaiting = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "asked with stored readings waiting");
        facts.nowMs = 3000 + NivaloSleep::StoredDrainMs;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::POLL, "stored readings held it past the minute");
        checked++;
    }
    context() = "3: a call that comes in the pass of a grant runs in a new connection; the board sleeps after its result";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        V11_CHECK(sleep.decide(ready(1500)) == NivaloSleep::END_AND_SLEEP, "the grant didn't let it go");
        // The call is in the inbox at the last look.
        NivaloSleepFacts facts = ready(1510);
        facts.busy = true;
        V11_CHECK(sleep.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::RECONNECT,
                  "slept with a call in the inbox, or kept the granted connection");
        sleep.connectionEnded();
        // The new connection: the call runs, then its result goes, then the sleep poll.
        facts = ready(4000);
        facts.firstWelcomeAtMs = 4000;
        facts.firstWelcomeThisPass = true;
        facts.busy = true;
        sleep.downlink(4000);
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "asked in the first welcome's pass");
        facts.firstWelcomeThisPass = false;
        for (int64_t at = 4010; at < 9000; at += 500)
        {
            facts.nowMs = at;
            facts.utcMs = Noon + at;
            V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went while the call ran, at " << at);
        }
        facts.busy = false;
        facts.resultUnsent = true;
        facts.nowMs = 9000;
        facts.utcMs = Noon + 9000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "asked before the call's result was out");
        facts.resultUnsent = false;
        facts.nowMs = 9100;
        facts.utcMs = Noon + 9100;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::POLL, "didn't ask once the result was out");
        const int64_t again = sleep.pollBackByMs();
        sleep.polled(2U, 9100, true);
        sleep.welcomed(welcomeOf(2U, "sleep", again), 9300);
        V11_CHECK(sleep.decide(ready(9300)) == NivaloSleep::END_AND_SLEEP &&
                      sleep.lastLook(ready(9300), NivaloSleep::END_AND_SLEEP) == NivaloSleep::END_AND_SLEEP,
                  "the new grant didn't let it go");
        checked++;
    }
    context() = "3: a call that comes as the minute's plain end is decided runs first, and the board stays for it";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(60000);
        facts.welcomed = false;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0, "no plain end");
        facts.busy = true;
        V11_CHECK(sleep.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::STAY, "slept with a call waiting");
        facts.nowMs = 90000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went while the call ran");
        facts.busy = false;
        facts.nowMs = 90010;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went as the call ended, not a minute after");
        facts.nowMs = 150000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP &&
                      sleep.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::END_AND_SLEEP,
                  "didn't go a minute after the call was done");
        checked++;
    }
    context() = "5: a request taken back after the decision: a granted connection starts anew, otherwise it stays";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        const int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        V11_CHECK(sleep.decide(ready(1500)) == NivaloSleep::END_AND_SLEEP, "the grant didn't let it go");
        NivaloSleepFacts facts = ready(1510);
        facts.stillAsked = false;
        V11_CHECK(sleep.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::RECONNECT,
                  "slept on a grant the sketch took back");
        // The plain end and the silent sleep: the board stays.
        NivaloSleep plain;
        plain.begin(0);
        (void)plain.request(900U, 0);
        facts = ready(60000);
        facts.welcomed = false;
        V11_CHECK(plain.decide(facts) == NivaloSleep::END_AND_SLEEP, "no plain end");
        facts.stillAsked = false;
        V11_CHECK(plain.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::STAY, "slept with a plain end");
        NivaloSleep silent;
        silent.begin(0);
        (void)silent.request(900U, 0);
        facts = ready(60000);
        facts.connected = false;
        facts.welcomed = false;
        V11_CHECK(silent.decide(facts) == NivaloSleep::SLEEP_SILENT, "no silent sleep");
        facts.stillAsked = false;
        V11_CHECK(silent.lastLook(facts, NivaloSleep::SLEEP_SILENT) == NivaloSleep::STAY, "slept silently");
        // Taken back through the class as well (sleepFor(0) passed on before the last look).
        NivaloSleep taken;
        taken.begin(0);
        (void)taken.request(900U, 0);
        facts = ready(60000);
        facts.connected = false;
        facts.welcomed = false;
        V11_CHECK(taken.decide(facts) == NivaloSleep::SLEEP_SILENT, "no silent sleep");
        (void)taken.request(0U, 60001);
        V11_CHECK(taken.lastLook(ready(60001), NivaloSleep::SLEEP_SILENT) == NivaloSleep::STAY,
                  "slept after sleepFor(0)");
        checked++;
    }
    context() = "11: the 15 s count from the first send the socket took, a repeat included";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        V11_CHECK(sleep.decide(ready(1000)) == NivaloSleep::POLL, "didn't ask");
        const int64_t backBy = sleep.pollBackByMs();
        // The socket took none of the first send; the repeat at 7 s it took.
        sleep.polled(2U, 1000, false);
        NivaloSleepFacts facts = ready(16000);
        facts.pollOpen = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went 15 s after a send the socket didn't take");
        sleep.sent(7000);
        sleep.sent(9000);
        facts.nowMs = 21999;
        facts.utcMs = Noon + 21999;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went within 15 s of the repeat");
        facts.nowMs = 22000;
        facts.utcMs = Noon + 22000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == backBy,
                  "no end with backBy 15 s after the repeat");
        checked++;
    }
    context() = "11: a sleep poll the socket never took: the minute's plain end, no backBy";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        V11_CHECK(sleep.decide(ready(1000)) == NivaloSleep::POLL, "didn't ask");
        sleep.polled(2U, 1000, false);
        NivaloSleepFacts facts = ready(59999);
        facts.pollOpen = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went within the minute");
        facts.nowMs = 60000;
        facts.utcMs = Noon + 60000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() == 0,
                  "an end told a backBy the server never saw");
        checked++;
    }
    return checked;
}

// The deep review's second round: a set the sketch never copies, through decide() and the last look; the minute
// from the end of the board's own work.
int secondRoundCases()
{
    int checked = 0;
    context() = "4: a set the sketch never copies: a grant isn't used, through decide() and the last look";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        int64_t backBy = asked(sleep, 2U, 1000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 1500);
        NivaloSleepFacts facts = ready(1500);
        facts.writingSet = true;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::RECONNECT, "went on a grant with a set waiting");
        // The set comes as the grant is decided: the last look doesn't use the grant either.
        sleep.connectionEnded();
        backBy = asked(sleep, 2U, 3000);
        sleep.welcomed(welcomeOf(2U, "sleep", backBy), 3200);
        V11_CHECK(sleep.decide(ready(3200)) == NivaloSleep::END_AND_SLEEP, "the grant didn't let it go");
        facts = ready(3210);
        facts.writingSet = true;
        V11_CHECK(sleep.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::RECONNECT,
                  "slept on a grant with a set waiting");
        checked++;
    }
    context() = "4: a set the sketch never copies: the minute's plain end and the silent sleep go, through the last look";
    {
        NivaloSleep plain;
        plain.begin(0);
        (void)plain.request(900U, 0);
        plain.downlink(1300);
        NivaloSleepFacts facts = ready(61299);
        facts.welcomed = false;
        facts.writingSet = true;
        V11_CHECK(plain.decide(facts) == NivaloSleep::STAY, "gave up within the minute");
        facts.nowMs = 61300;
        facts.utcMs = Noon + 61300;
        V11_CHECK(plain.decide(facts) == NivaloSleep::END_AND_SLEEP && plain.endBackByMs() == 0, "no plain end");
        V11_CHECK(plain.lastLook(facts, NivaloSleep::END_AND_SLEEP) == NivaloSleep::END_AND_SLEEP,
                  "the set vetoed the minute's plain end");
        NivaloSleep silent;
        silent.begin(0);
        (void)silent.request(900U, 0);
        facts = ready(60000);
        facts.connected = false;
        facts.welcomed = false;
        facts.writingSet = true;
        V11_CHECK(silent.decide(facts) == NivaloSleep::SLEEP_SILENT, "no silent sleep");
        V11_CHECK(silent.lastLook(facts, NivaloSleep::SLEEP_SILENT) == NivaloSleep::SLEEP_SILENT,
                  "the set vetoed the silent sleep");
        checked++;
    }
    context() = "mine: five minutes of the board's own work without a connection, then nothing: a minute more, then sleep";
    {
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(900U, 0);
        NivaloSleepFacts facts = ready(0);
        facts.connected = false;
        facts.welcomed = false;
        facts.busy = true;
        for (int64_t at = 1000; at <= 300000; at += 1000)
        {
            facts.nowMs = at;
            facts.utcMs = Noon + at;
            V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "went during the work, at " << at);
        }
        facts.busy = false;
        facts.nowMs = 300001;
        facts.utcMs = Noon + 300001;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "slept as the work ended");
        facts.nowMs = 359999;
        facts.utcMs = Noon + 359999;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::STAY, "slept within a minute of the work's end");
        facts.nowMs = 360000;
        facts.utcMs = Noon + 360000;
        V11_CHECK(sleep.decide(facts) == NivaloSleep::SLEEP_SILENT, "didn't sleep a minute after the work");
        // The work the device reports itself (an update's download, where decide() doesn't run) counts the same.
        NivaloSleep download;
        download.begin(0);
        (void)download.request(900U, 0);
        facts.nowMs = 1000;
        facts.utcMs = Noon + 1000;
        V11_CHECK(download.decide(facts) == NivaloSleep::STAY, "went before the minute");
        download.workSeen(240000);
        facts.nowMs = 240010;
        facts.utcMs = Noon + 240010;
        V11_CHECK(download.decide(facts) == NivaloSleep::STAY, "slept as the download returned");
        facts.nowMs = 300000;
        facts.utcMs = Noon + 300000;
        V11_CHECK(download.decide(facts) == NivaloSleep::SLEEP_SILENT, "didn't sleep a minute after the download");
        checked++;
    }
    return checked;
}
} // namespace

int main()
{
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.2/vectors/sleep.json");
    JsonObjectConst root = document->as<JsonObjectConst>();
    int checked = 0;
    checked += wireCases(root);
    checked += answerCases(root);
    checked += requestCases();
    checked += onlyWhenNothingIsLeftCases();
    checked += offlineCases();
    checked += noWifiCases();
    checked += backByCases();
    checked += answerToFirstStepCases();
    checked += firstRoundCases();
    checked += secondRoundCases();
    return finish("sleep", checked);
}
