// Stored readings (specs/cloud-mqtt-v1.1.md section 19): the protocol's device vectors
// (fixtures/v1.2/vectors/stored.json, "device") run on the readings log on a model of NOR flash. Every sealed body is
// compared with the vector's (times as instants: the device writes milliseconds always) and must fit the largest
// envelope (section 4).
#include "flash_model.h"
#include "stored_test_support.h"

#include <NivaloJsonStrict.h>
#include <NivaloReadingsLog.h>
#include <NivaloUplink.h>
#include <NivaloWire.h>

#include <cmath>
#include <random>
#include <string>

using storedtest::context;
using storedtest::loadFixture;

namespace
{
const char *const DeviceId = "99999999-9999-4999-8999-999999999999";
const char *const NewDeviceId = "99999999-9999-4999-8999-99999999999a";

std::mt19937 &randomSource()
{
    static std::mt19937 source(7U);
    return source;
}
void randomBytes(uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)randomSource()();
}

std::string str(JsonVariantConst value) { return value.isNull() ? std::string() : std::string(value.as<const char *>()); }

int64_t utc(const char *text)
{
    int64_t ms = 0;
    return text != nullptr && nivaloParseUtc(text, &ms) ? ms : -1;
}

// Two bodies are the same batch: the same members, times as the same instants, numbers as the same values.
bool same(JsonVariantConst a, JsonVariantConst b, const std::string &key)
{
    if (a.is<JsonObjectConst>())
    {
        if (!b.is<JsonObjectConst>()) return false;
        JsonObjectConst ao = a.as<JsonObjectConst>();
        JsonObjectConst bo = b.as<JsonObjectConst>();
        if (ao.size() != bo.size()) return false;
        for (JsonPairConst pair : ao)
        {
            if (!bo.containsKey(pair.key().c_str()) || !same(pair.value(), bo[pair.key().c_str()], pair.key().c_str()))
                return false;
        }
        return true;
    }
    if (a.is<JsonArrayConst>())
    {
        if (!b.is<JsonArrayConst>() || a.size() != b.size()) return false;
        for (size_t i = 0U; i < a.size(); ++i)
        {
            if (!same(a[i], b[i], key)) return false;
        }
        return true;
    }
    if ((key == "at" || key == "from" || key == "to") && a.is<const char *>() && b.is<const char *>())
        return utc(a.as<const char *>()) == utc(b.as<const char *>()) && utc(a.as<const char *>()) >= 0;
    if (a.is<double>() && b.is<double>()) return a.as<double>() == b.as<double>();
    if (a.is<const char *>() && b.is<const char *>()) return std::string(a.as<const char *>()) == b.as<const char *>();
    return false;
}

// The body in the largest envelope (milliseconds, the largest session) passes the message checks of section 4.
bool fitsLargestEnvelope(const char *body, size_t length)
{
    NivaloEpoch session;
    session.boot = 4294967295U;
    session.connection = 4294967295U;
    NivaloEnvelopeExtras extras;
    extras.session = &session;
    static char envelope[4096];
    const size_t built = nivaloBuildEnvelope(DeviceId, "00000000-0000-4000-8000-000000000002", 4102444799999LL, nullptr,
                                             nullptr, body, length, envelope, sizeof(envelope), &extras);
    NivaloJsonScan scan;
    const NivaloJsonRule rule = built > 0U ? nivaloScanJson(envelope, built, NivaloV11::MaxDepth, NivaloV11::MaxValues, &scan)
                                           : NIVALO_JSON_SYNTAX;
    return built > 0U && built <= NivaloV11::MaxUplinkBytes && rule == NIVALO_JSON_OK;
}

const char *receiptName(NivaloLogReceipt result)
{
    switch (result)
    {
    case NIVALO_LOG_RECEIPT_ERASED: return "erased";
    case NIVALO_LOG_RECEIPT_KEPT: return "kept";
    case NIVALO_LOG_RECEIPT_POLL: return "poll";
    case NIVALO_LOG_RECEIPT_IGNORED: return "ignored";
    default: return "failed";
    }
}

// Cuts the power at the next write or erase of the given kind (any when 0) once armed.
struct CutPlan
{
    bool armed = false;
};
} // namespace

int main()
{
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.2/vectors/stored.json");
    int checked = 0;
    for (JsonObjectConst testCase : (*document)["device"].as<JsonArrayConst>())
    {
        const std::string id = str(testCase["id"]);
        FlashModel flash(32U, 11U);
        NivaloReadingsLog log(flash, randomBytes);
        JsonObjectConst initial = testCase["initial"];
        log.limitReadings(initial["capacity"].as<uint32_t>());
        log.beginWith(initial["stream"].as<const char *>(), initial["erased"] | 0U, initial["total"] | 0ULL);
        uint32_t boot = 1U;
        const char *device = DeviceId;
        STORED_CHECK(log.open(device, boot) == NIVALO_LOG_BLANK, id << ": a blank partition");
        bool restarted = false;
        int step = 0;
        for (JsonObjectConst action : testCase["steps"].as<JsonArrayConst>())
        {
            ++step;
            context() = "stored.json device " + id + " step " + std::to_string(step) + " (" + str(action["do"]) + ")";
            const std::string what = str(action["do"]);
            JsonObjectConst expect = action["expect"];
            if (what == "capture")
            {
                JsonObjectConst row = action["row"];
                NivaloLogReading reading;
                char text[600];
                if (row.containsKey("at"))
                {
                    reading.dated = true;
                    reading.atMs = utc(row["at"]);
                }
                else
                {
                    reading.dated = false;
                    reading.atMs = row["ms"].as<int64_t>();
                }
                reading.name = row["name"];
                reading.unit = row["unit"].isNull() ? nullptr : row["unit"].as<const char *>();
                if (row.containsKey("raw"))
                {
                    reading.raw = true;
                    reading.text = row["raw"];
                    reading.textLength = strlen(reading.text);
                }
                else
                {
                    STORED_CHECK(nivaloFormatDecimal(row["value"].as<double>(), text, sizeof(text)), "a value");
                    reading.text = text;
                    reading.textLength = strlen(text);
                }
                const NivaloLogCapture result = log.capture(reading, 0);
                const std::string got = result == NIVALO_LOG_STORED ? "stored" : (result == NIVALO_LOG_COUNTED ? "counted" : "refused");
                STORED_CHECK(got == str(expect["result"]), "capture " << got << ", expected " << str(expect["result"]));
            }
            else if (what == "seal")
            {
                static char body[3072];
                NivaloLogBatch batch;
                const bool sealedNow = log.batch(body, sizeof(body), &batch);
                if (expect["body"].isNull())
                {
                    STORED_CHECK(!sealedNow, "nothing to seal, got " << std::string(body, sealedNow ? batch.length : 0U));
                }
                else
                {
                    STORED_CHECK(sealedNow, "a batch");
                    if (sealedNow)
                    {
                        DynamicJsonDocument got(16384);
                        STORED_CHECK(deserializeJson(got, static_cast<const char *>(body), batch.length) == DeserializationError::Ok, "the body parses");
                        STORED_CHECK(same(got.as<JsonVariantConst>(), expect["body"], ""),
                                  "body " << std::string(body, batch.length));
                        STORED_CHECK(batch.n == expect["body"]["n"].as<uint32_t>() &&
                                      batch.total == expect["body"]["total"].as<uint64_t>(),
                                  "n " << batch.n << " total " << batch.total);
                        STORED_CHECK(fitsLargestEnvelope(body, batch.length), "fits the largest envelope");
                    }
                }
            }
            else if (what == "receipt")
            {
                JsonObjectConst saved = action["saved"];
                const bool present = action["present"] | true;
                const std::string interrupt = str(action["interrupt"]);
                std::string got;
                if (!present)
                {
                    // The device takes a receipt only in the present connection: this one never reaches the log.
                    got = "ignored";
                }
                else if (!interrupt.empty())
                {
                    // beforeCheckpoint cuts the checkpoint's write; afterCheckpoint and duringReclaim cut the first
                    // write or erase behind it (the log reclaims sectors only when it takes them again).
                    flash.cutWritesNothing = interrupt == "beforeCheckpoint";
                    if (interrupt == "beforeCheckpoint") flash.cutAt = flash.ops + 1;
                    else flash.cutAt = flash.ops + 2;
                    try
                    {
                        (void)log.receipt(saved["stream"], saved["through"].as<uint32_t>());
                        if (interrupt != "beforeCheckpoint")
                        {
                            // Nothing behind the checkpoint: the cut comes right after it.
                            flash.cutAt = -1;
                        }
                    }
                    catch (const FlashModel::Cut &)
                    {
                    }
                    flash.cutAt = -1;
                    flash.cutWritesNothing = false;
                    got = "cut";
                    ++boot;
                    STORED_CHECK(log.open(device, boot) == NIVALO_LOG_READY, "ready after the cut");
                    restarted = true;
                }
                else
                {
                    got = receiptName(log.receipt(saved["stream"], saved["through"].as<uint32_t>()));
                }
                STORED_CHECK(got == str(expect["result"]), "receipt " << got << ", expected " << str(expect["result"]));
            }
            else if (what == "clock")
            {
                log.clock(utc(action["at"]), action["ms"].as<int64_t>());
            }
            else if (what == "boot")
            {
                if (!restarted)
                {
                    ++boot;
                    STORED_CHECK(log.open(device, boot) != NIVALO_LOG_NOT_OURS, "the log after a restart");
                }
                restarted = false;
            }
            else if (what == "claim")
            {
                device = NewDeviceId;
                STORED_CHECK(log.startOver(device, action["stream"]), "start over");
            }
            if (!expect["spool"].isNull())
            {
                const NivaloLogSpool spool = log.spool();
                STORED_CHECK(spool.exists && str(expect["spool"]["stream"]) == spool.stream &&
                              spool.erased == expect["spool"]["erased"].as<uint32_t>() &&
                              spool.total == expect["spool"]["total"].as<uint64_t>(),
                          "spool " << spool.stream << " " << spool.erased << " " << spool.total);
            }
            if (what != "boot" && what != "receipt") restarted = false;
            ++checked;
        }
    }
    return storedtest::finish("stored.json device vectors", checked);
}
