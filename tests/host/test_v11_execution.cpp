// Replays nivalo-protocol fixtures/v1.1/vectors/command-execution.json against the firmware's
// downlink parser, executor and journal (specs/cloud-mqtt-v1.1.md sections 9, 10.4 and 11.4).
// Power loss is simulated by an exception thrown from the fake storage; the durable state of the
// fake survives it and the next boot step builds a new executor from that state, as a reset would.

#include "NivaloArguments.h"
#include "NivaloDownlink.h"
#include "NivaloExecutor.h"
#include "NivaloJournal.h"
#include "NivaloOtaPolicy.h"
#include "v11_test_support.h"

#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iomanip>
#include <map>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
const int64_t MonotonicBaseUs = 5000000000LL;

struct PowerCut
{
};

int64_t utc(JsonVariantConst value)
{
    int64_t ms = 0;
    if (!nivaloParseUtc(str(value), &ms))
    {
        V11_CHECK(false, "bad fixture timestamp " << str(value));
    }
    return ms;
}

int64_t monotonic(JsonVariantConst elapsedSeconds)
{
    return MonotonicBaseUs + (int64_t)std::llround(elapsedSeconds.as<double>() * 1000000.0);
}

NivaloClockReading reading(JsonVariantConst spec, bool defaultValid = true)
{
    NivaloClockReading result;
    result.valid = spec["valid"].isNull() ? defaultValid : spec["valid"].as<bool>();
    result.utcMs = spec["now"].isNull() ? 0 : utc(spec["now"]);
    result.utcUs = result.utcMs * 1000LL;
    result.monotonicUs = spec["elapsed"].isNull() ? MonotonicBaseUs : monotonic(spec["elapsed"]);
    return result;
}

// Enough JSON Schema for the vector's handler argument schemas.
bool schemaAccepts(JsonVariantConst schema, JsonVariantConst value)
{
    const char *type = str(schema["type"], NULL);
    if (type != NULL)
    {
        const std::string t(type);
        if ((t == "object" && !value.is<JsonObjectConst>()) || (t == "boolean" && !value.is<bool>()) ||
            (t == "string" && !value.is<const char *>()) || (t == "integer" && !value.is<long long>()) ||
            (t == "number" && !(value.is<double>() || value.is<long long>())) ||
            (t == "array" && !value.is<JsonArrayConst>()))
        {
            return false;
        }
    }
    if (!value.is<JsonObjectConst>())
    {
        return true;
    }
    JsonObjectConst object = value.as<JsonObjectConst>();
    for (JsonVariantConst required : schema["required"].as<JsonArrayConst>())
    {
        if (!object.containsKey(str(required)))
        {
            return false;
        }
    }
    JsonObjectConst properties = schema["properties"].as<JsonObjectConst>();
    for (JsonPairConst member : object)
    {
        if (!properties.isNull() && properties.containsKey(member.key().c_str()))
        {
            if (!schemaAccepts(properties[member.key().c_str()], member.value()))
            {
                return false;
            }
        }
        else if (schema["additionalProperties"].is<bool>() && !schema["additionalProperties"].as<bool>())
        {
            return false;
        }
    }
    return true;
}

enum Stage
{
    STAGE_IDLE,
    STAGE_CLAIMED,
    STAGE_DOWNLOADED,
    STAGE_PENDING
};

class FakeDevice : public NivaloExecutorPlatform
{
public:
    // Durable state, kept across simulated resets.
    bool journalStored = false;
    NivaloJournal journal;
    bool pendingStored = false;
    NivaloPendingRecord pending;
    uint32_t floor = 0U;

    // Effects observed during one step.
    std::vector<NivaloAck> acks;
    int handlerCalls = 0;
    int refreshes = 0;
    int activations = 0;
    int discards = 0;
    // The update slot holds a verified image that no activation selected (download() verified it and
    // no discardImage() removed it): one a bootloader fallback could start.
    bool slotHoldsImage = false;
    // Platform calls in order ("prepare", "clock", "claim", "done", "invoke", "activate", "discard", ...).
    std::vector<std::string> calls;
    // The invocation token handed to the last handler or download.
    uint32_t lastToken = 0U;
    // The arguments object the validator and the handler received, as prepared once.
    NivaloPreparedArguments prepared;
    // Focused cases: a handler and validator of their own instead of the fixture's schema.
    std::function<bool(JsonObjectConst)> validator;
    std::function<NivaloFunctionOutcome(JsonObjectConst)> customHandler;
    // Storage failures that return false (not a reset).
    bool failTerminalWrite = false;
    bool failBootJournalWrite = false;
    bool powerCutOnClearPending = false;
    // The pending record's write fails after storing it (possibly partly written).
    bool failPendingWrite = false;
    // discardImage(): whether the slot then holds no image, and a reset during it.
    bool discardClears = true;
    bool powerCutOnDiscard = false;
    // How a stored pending record and the floor read (OK reads the stored value).
    NivaloStoreRead pendingReadResult = NIVALO_STORE_OK;
    NivaloStoreRead floorReadResult = NIVALO_STORE_OK;
    // The token armed for the next handler call.
    uint32_t armedToken = 0U;
    // OTA phases reported to the application, in order ("starting", "failed", "restarting").
    std::vector<std::string> otaPhases;

    // Behaviour of the current step.
    std::string handler;
    JsonObjectConst functions;
    JsonVariantConst clock;
    Stage stage = STAGE_IDLE;
    std::vector<std::pair<int64_t, int64_t>> syncs;
    bool booting = false;
    std::string interrupt;
    std::string slot;
    bool hasSlot = false;
    NivaloExecutor *executor = NULL;
    NivaloOperationClass activeClass = NIVALO_OPERATION_COMMAND;

    void beginStep(JsonVariantConst step)
    {
        acks.clear();
        handlerCalls = refreshes = activations = discards = 0;
        handler = str(step["handler"]);
        clock = step["clock"];
        // Synchronisations queued in an earlier step and not yet folded stay queued, as on the
        // device, where the SNTP callback queue is drained at the next clock reading.
    }

    void queueSyncs()
    {
        for (JsonVariantConst sync : clock["syncs"].as<JsonArrayConst>())
        {
            syncs.push_back(std::make_pair(utc(sync["now"]), monotonic(sync["elapsed"])));
        }
    }

    bool writeJournal(const NivaloJournal &record) override
    {
        const bool claim = record.hasLast && record.phase == NIVALO_PHASE_CLAIMED && !booting;
        calls.push_back(claim ? "claim" : "done");
        if ((!claim && !booting && failTerminalWrite) || (booting && failBootJournalWrite))
        {
            return false;
        }
        if (claim && handler == "powerLossBeforeClaim")
        {
            throw PowerCut();
        }
        // The production store encodes, writes and reads back; so does the fake.
        uint8_t blob[NivaloJournalBlobBytes];
        const size_t length = nivaloEncodeJournal(record, blob, sizeof(blob));
        NivaloJournal decoded;
        V11_CHECK(length > 0U && nivaloDecodeJournal(blob, length, &decoded), "journal codec round trip");
        journal = decoded;
        journalStored = true;
        if (claim)
        {
            stage = STAGE_CLAIMED;
            activeClass = (NivaloOperationClass)record.operationClass;
            queueSyncs();
            if (handler == "powerLossAfterClaim")
            {
                throw PowerCut();
            }
        }
        if (booting && interrupt == "afterJournal")
        {
            throw PowerCut();
        }
        return true;
    }

    bool writePending(const NivaloPendingRecord &record) override
    {
        uint8_t blob[NivaloPendingBlobBytes];
        const size_t length = nivaloEncodePending(record, blob, sizeof(blob));
        NivaloPendingRecord decoded;
        V11_CHECK(length > 0U && nivaloDecodePending(blob, length, &decoded), "pending codec round trip");
        pending = decoded;
        pendingStored = true;
        stage = STAGE_PENDING;
        if (handler == "powerLossAfterPending")
        {
            throw PowerCut();
        }
        return !failPendingWrite;
    }

    bool clearPending() override
    {
        calls.push_back("clearPending");
        if (powerCutOnClearPending)
        {
            throw PowerCut();
        }
        pendingStored = false;
        return true;
    }

    bool writeFloor(uint32_t value) override
    {
        calls.push_back("writeFloor");
        floor = value;
        if (booting && interrupt == "afterFloor")
        {
            throw PowerCut();
        }
        return true;
    }

    NivaloStoreRead readPending(NivaloPendingRecord *out) override
    {
        if (!pendingStored)
        {
            return NIVALO_STORE_MISSING;
        }
        if (pendingReadResult != NIVALO_STORE_OK)
        {
            return pendingReadResult;
        }
        *out = pending;
        return NIVALO_STORE_OK;
    }

    NivaloStoreRead readFloor(uint32_t *value) override
    {
        if (floorReadResult != NIVALO_STORE_OK)
        {
            return floorReadResult;
        }
        *value = floor;
        return NIVALO_STORE_OK;
    }

    NivaloClockReading readClock() override
    {
        calls.push_back("clock");
        for (size_t i = 0; i < syncs.size(); i++)
        {
            executor->onClockSample(syncs[i].first * 1000LL, syncs[i].second);
        }
        syncs.clear();
        NivaloClockReading claim = reading(clock);
        switch (stage)
        {
        case STAGE_IDLE:
            return claim;
        case STAGE_CLAIMED:
            if (activeClass == NIVALO_OPERATION_COMMAND)
            {
                // A generic handler starts at the claim instant unless the step gives a reading.
                return clock["start"].isNull() ? claim : reading(clock["start"]);
            }
            return claim;
        case STAGE_DOWNLOADED:
            return clock["downloaded"].isNull() ? claim : reading(clock["downloaded"]);
        case STAGE_PENDING:
            V11_CHECK(!clock["start"].isNull(), "an OTA activation needs a fresh reading after the pending write");
            return reading(clock["start"]);
        }
        return claim;
    }

    void publishAck(const NivaloAck &ack) override { acks.push_back(ack); }

    bool hasFunction(const char *name) override { return customHandler ? true : functions.containsKey(name); }

    // The production preparation: the original argument bytes, parsed once.
    bool prepareFunction(const NivaloOperation &operation) override
    {
        calls.push_back("prepare");
        if (!prepared.prepare(operation.arguments, operation.argumentsLength))
        {
            return false;
        }
        const bool accepted = validator ? validator(prepared.object())
                                        : schemaAccepts(functions[operation.command], prepared.object());
        if (!accepted)
        {
            prepared.release();
        }
        return accepted;
    }

    bool armPrepared(uint32_t token) override
    {
        calls.push_back("arm");
        armedToken = token;
        return prepared.ready();
    }

    NivaloFunctionOutcome invokePrepared() override
    {
        calls.push_back("invoke");
        handlerCalls++;
        lastToken = armedToken;
        V11_CHECK(prepared.ready() && armedToken != 0U, "the handler runs only armed, with prepared arguments");
        return customHandler ? customHandler(prepared.object()) : outcome(handler);
    }

    void disarmPrepared() override
    {
        calls.push_back("disarm");
        armedToken = 0U;
    }

    void releasePrepared() override { prepared.release(); }

    NivaloFunctionOutcome outcome(const std::string &name)
    {
        if (name == "powerLossAfterEffect")
        {
            throw PowerCut();
        }
        if (name == "runs")
        {
            return NIVALO_FUNCTION_PENDING;
        }
        if (name == "failed")
        {
            return NIVALO_FUNCTION_FAILED;
        }
        if (name == "unknown")
        {
            return NIVALO_FUNCTION_UNKNOWN;
        }
        V11_CHECK(name.empty() || name == "succeeded", "unknown handler outcome " << name);
        return NIVALO_FUNCTION_SUCCEEDED;
    }

    NivaloRefreshOutcome refreshCatalog() override
    {
        refreshes++;
        return NIVALO_REFRESH_COMPLETE;
    }

    NivaloDownloadOutcome downloadImage(const NivaloOperation &, uint32_t token) override
    {
        lastToken = token;
        downloads++;
        return download(handler);
    }
    int downloads = 0;

    NivaloDownloadOutcome download(const std::string &name)
    {
        if (name == "downloading")
        {
            return NIVALO_DOWNLOAD_PENDING;
        }
        if (name == "powerLossDuringDownload")
        {
            throw PowerCut();
        }
        if (name == "imageRejected")
        {
            return NIVALO_DOWNLOAD_REJECTED;
        }
        if (name == "downloadUncertain")
        {
            return NIVALO_DOWNLOAD_UNCERTAIN;
        }
        stage = STAGE_DOWNLOADED;
        slotHoldsImage = true;
        return NIVALO_DOWNLOAD_VERIFIED;
    }

    NivaloActivationOutcome activateImage() override
    {
        calls.push_back("activate");
        activations++;
        if (handler == "activationRejected")
        {
            return NIVALO_ACTIVATION_REJECTED;
        }
        if (handler == "activationUncertain")
        {
            return NIVALO_ACTIVATION_UNCERTAIN;
        }
        // Selected: the bootloader starts it at the restart, which boot reconciliation expects.
        slotHoldsImage = false;
        return NIVALO_ACTIVATION_SELECTED;
    }

    bool discardImage() override
    {
        calls.push_back("discard");
        discards++;
        V11_CHECK(slotHoldsImage, "discard without a verified image in the slot");
        if (powerCutOnDiscard)
        {
            throw PowerCut();
        }
        slotHoldsImage = !discardClears;
        return discardClears;
    }

    bool hashRunningSlot(uint32_t sizeBytes, char output[65]) override
    {
        if (!hasSlot || slot.size() < sizeBytes)
        {
            // No vector image in the slot, or one it can't hold: an answer (another image), as on the chip
            // (NivaloExecutorPlatform::hashRunningSlot()). A slot that can't be read is test_v12_trial's (hashFails).
            output[0] = '\0';
            return true;
        }
        const std::string digest = sha256Hex(slot.substr(0, sizeBytes));
        std::memcpy(output, digest.c_str(), 65U);
        return true;
    }

    void restart() override { throw PowerCut(); }

    bool otaPhase(NivaloOtaPhase phase) override
    {
        otaPhases.push_back(phase == NIVALO_OTA_PHASE_STARTING   ? "starting"
                            : phase == NIVALO_OTA_PHASE_FAILED   ? "failed"
                                                                 : "restarting");
        // An application holds its outputs safe before anything is downloaded or activated.
        if (phase == NIVALO_OTA_PHASE_STARTING)
        {
            V11_CHECK(stage != STAGE_DOWNLOADED && activations == 0, "starting reported after the download");
            return startingTold;
        }
        return true;
    }
    // The application was told STARTING in time (the starter API's handoff waits for the sketch).
    bool startingTold = true;
    // Room to hand an OTA job's phases over (the starter API's handoff).
    bool otaPhaseRoom = true;
    bool roomForOtaPhases() override { return otaPhaseRoom; }
};

std::string ackText(const NivaloAck &ack)
{
    std::ostringstream text;
    text << "{" << ack.seq << " " << nivaloAckStatusName(ack.result.status);
    if (ack.result.code != NIVALO_CODE_NONE)
    {
        text << " " << nivaloAckCodeName(ack.result.code);
    }
    if (ack.deferred)
    {
        text << " deferred";
    }
    text << "}";
    return text.str();
}

std::string expectedAckText(JsonVariantConst ack)
{
    std::ostringstream text;
    text << "{" << ack["commandSeq"].as<unsigned long>() << " " << str(ack["status"]);
    if (!ack["code"].isNull())
    {
        text << " " << str(ack["code"]);
    }
    if (ack["deferred"].is<bool>() && ack["deferred"].as<bool>())
    {
        text << " deferred";
    }
    text << "}";
    return text.str();
}

std::string resultText(const NivaloResult &result)
{
    std::string text = nivaloAckStatusName(result.status) == NULL ? "?" : nivaloAckStatusName(result.status);
    if (result.code != NIVALO_CODE_NONE)
    {
        text += std::string("/") + nivaloAckCodeName(result.code);
    }
    return text;
}

std::string expectedResultText(JsonVariantConst result)
{
    std::string text = str(result["status"]);
    if (!result["code"].isNull())
    {
        text += std::string("/") + str(result["code"]);
    }
    return text;
}

NivaloResult resultFrom(JsonVariantConst result)
{
    static const char *const Statuses[] = {"", "accepted", "running", "succeeded", "failed", "indeterminate"};
    NivaloResult value;
    for (uint8_t i = 1; i <= 5; i++)
    {
        if (std::strcmp(str(result["status"]), Statuses[i]) == 0)
        {
            value.status = i;
        }
    }
    for (uint8_t code = NIVALO_CODE_EXPIRED; code <= NIVALO_CODE_REPLAY_SUPPRESSED; code++)
    {
        if (!result["code"].isNull() && std::strcmp(str(result["code"]), nivaloAckCodeName(code)) == 0)
        {
            value.code = code;
        }
    }
    return value;
}

void hexToBytes(const std::string &hex, uint8_t *output)
{
    for (size_t i = 0; i < hex.size() / 2U; i++)
    {
        output[i] = (uint8_t)std::strtoul(hex.substr(i * 2U, 2U).c_str(), NULL, 16);
    }
}

NivaloPendingRecord pendingFrom(JsonVariantConst value)
{
    NivaloPendingRecord record;
    record.commandSeq = value["commandSeq"].as<uint32_t>();
    std::strncpy(record.productId, str(value["productId"]), 36U);
    record.securityVersion = value["securityVersion"].as<uint32_t>();
    record.sizeBytes = value["sizeBytes"].as<uint32_t>();
    std::strncpy(record.sha256, str(value["sha256"]), 64U);
    return record;
}

bool samePending(const NivaloPendingRecord &left, const NivaloPendingRecord &right)
{
    return left.commandSeq == right.commandSeq && std::strcmp(left.productId, right.productId) == 0 &&
           left.securityVersion == right.securityVersion && left.sizeBytes == right.sizeBytes &&
           std::strcmp(left.sha256, right.sha256) == 0;
}

std::string envelopeFor(const std::string &correlationId, const std::string &payloadText)
{
    return std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000ee\",") +
           "\"deviceId\":\"" + DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"correlationId\":\"" +
           correlationId + "\",\"payload\":" + payloadText + "}";
}

struct Harness
{
    FakeDevice device;
    std::unique_ptr<NivaloExecutor> executor;
    NivaloOtaDevice ota;
    std::vector<NivaloFirmwareSigningKey> keys;
    std::vector<std::string> pems;
    std::vector<std::string> keyIds;
    std::string productId, apiOrigin;
    NivaloImageIdentity runningImage;
    NivaloTopics topics;
    bool powered = true;

    Harness(JsonObjectConst root, JsonObjectConst testCase)
    {
        device.functions = root["functions"].as<JsonObjectConst>();
        JsonObjectConst otaSpec = root["ota"].as<JsonObjectConst>();
        productId = str(otaSpec["productId"]);
        apiOrigin = str(otaSpec["apiOrigin"]);
        for (JsonPairConst key : otaSpec["trustedKeys"].as<JsonObjectConst>())
        {
            keyIds.push_back(key.key().c_str());
            pems.push_back(pemFromSpkiBase64(str(key.value())));
        }
        for (size_t i = 0; i < pems.size(); i++)
        {
            NivaloFirmwareSigningKey key = {keyIds[i].c_str(), pems[i].c_str()};
            keys.push_back(key);
        }
        ota.keys = keys.data();
        ota.keyCount = keys.size();
        ota.productId = productId.c_str();
        ota.runningSecurityVersion = otaSpec["compiledSecurityVersion"].as<uint32_t>();
        ota.committedFloor = otaSpec["committedFloor"].as<uint32_t>();
        ota.maxImageBytes = otaSpec["maxImageBytes"].as<uint32_t>();
        ota.apiOrigin = apiOrigin.c_str();
        device.floor = ota.committedFloor;
        std::strncpy(runningImage.productId, productId.c_str(), 36U);
        runningImage.securityVersion = ota.runningSecurityVersion;
        topics.configure(DeviceId);

        JsonObjectConst journalSpec = testCase["journal"].as<JsonObjectConst>();
        NivaloJournal journal = nivaloFreshJournal(DeviceId);
        journal.highWater = journalSpec["highWater"].as<uint32_t>();
        JsonObjectConst last = journalSpec["last"].as<JsonObjectConst>();
        if (!last.isNull())
        {
            journal.hasLast = true;
            journal.seq = last["seq"].as<uint32_t>();
            std::strncpy(journal.commandId, str(last["commandId"]), 36U);
            journal.operationClass =
                std::strcmp(str(last["class"]), "ota") == 0 ? NIVALO_OPERATION_OTA : NIVALO_OPERATION_COMMAND;
            const std::string text = last["payloadText"].is<const char *>() ? std::string(str(last["payloadText"]))
                                                                             : compact(last["payload"]);
            hexToBytes(sha256Hex(text), journal.fingerprint);
            journal.phase = std::strcmp(str(last["phase"]), "claimed") == 0 ? NIVALO_PHASE_CLAIMED : NIVALO_PHASE_DONE;
            if (journal.phase == NIVALO_PHASE_DONE)
            {
                journal.result = resultFrom(last["result"]);
            }
        }
        device.journal = journal;
        device.journalStored = true;
        if (!testCase["pending"].isNull())
        {
            device.pending = pendingFrom(testCase["pending"]);
            device.pendingStored = true;
        }
        if (journal.hasLast && journal.phase == NIVALO_PHASE_CLAIMED)
        {
            // An operation was in flight when the case starts: the first step is the boot that
            // reconciles it.
            powered = false;
            return;
        }
        // The device as it is at the start of the case: already booted and connected.
        boot(NULL, true);
    }

    void boot(const NivaloImageIdentity *image, bool initial)
    {
        executor.reset(new NivaloExecutor(device));
        device.executor = executor.get();
        device.stage = STAGE_IDLE;
        ota.committedFloor = device.floor;
        if (image != NULL)
        {
            ota.runningSecurityVersion = image->securityVersion;
        }
        device.booting = true;
        NivaloJournal journal = device.journal;
        try
        {
            executor->begin(DeviceId, device.journalStored ? &journal : NULL, &ota,
                            image != NULL ? *image : runningImage);
            powered = true;
        }
        catch (const PowerCut &)
        {
            powered = false;
        }
        device.booting = false;
        device.interrupt.clear();
        if (initial)
        {
            device.acks.clear();
        }
    }

    void deliver(JsonVariantConst step)
    {
        const bool ota = std::strcmp(str(step["route"]), "ota") == 0;
        const std::string commandId = str(step["commandId"]);
        const std::string correlationId = step["correlationId"].is<const char *>() ? std::string(str(step["correlationId"]))
                                                                                    : commandId;
        const std::string payloadText = step["payloadText"].is<const char *>() ? std::string(str(step["payloadText"]))
                                                                                : compact(step["payload"]);
        const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + (ota ? "/ota/" : "/commands/") + commandId;
        const std::string envelope = envelopeFor(correlationId, payloadText);
        NivaloOperation operation;
        const NivaloDownlinkOutcome outcome =
            nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()),
                                envelope.size(), &operation);
        if (outcome != NIVALO_DOWNLINK_IDENTIFIED)
        {
            return;
        }
        char fingerprint[65];
        nivaloHexEncode(operation.fingerprint, 32U, fingerprint);
        V11_CHECK(sha256Hex(payloadText) == fingerprint, "fingerprint is not the SHA-256 of the payload bytes");
        executor->deliver(operation);
    }

    void complete()
    {
        if (device.activeClass == NIVALO_OPERATION_OTA)
        {
            device.queueSyncs();
            V11_CHECK(executor->completeDownload(device.lastToken,
                                                 device.download(device.handler.empty() ? "installed" : device.handler)),
                      "completion of the running download refused");
        }
        else
        {
            V11_CHECK(executor->completeFunction(device.lastToken, device.outcome(device.handler)),
                      "completion of the running handler refused");
        }
    }
};

void checkExpectations(Harness &harness, JsonObjectConst expect)
{
    FakeDevice &device = harness.device;
    std::string actualAcks, expectedAcks;
    for (size_t i = 0; i < device.acks.size(); i++)
    {
        actualAcks += ackText(device.acks[i]);
    }
    for (JsonVariantConst ack : expect["acks"].as<JsonArrayConst>())
    {
        expectedAcks += expectedAckText(ack);
    }
    V11_CHECK(actualAcks == expectedAcks, "acks " << actualAcks << " expected " << expectedAcks);
    if (!expect["handlerCalls"].isNull())
    {
        V11_CHECK(device.handlerCalls == expect["handlerCalls"].as<int>(),
                  "handlerCalls " << device.handlerCalls << " expected " << expect["handlerCalls"].as<int>());
    }
    if (!expect["catalogRefreshes"].isNull())
    {
        V11_CHECK(device.refreshes == expect["catalogRefreshes"].as<int>(), "catalogRefreshes " << device.refreshes);
    }
    if (!expect["otaActivations"].isNull())
    {
        V11_CHECK(device.activations == expect["otaActivations"].as<int>(), "otaActivations " << device.activations);
    }
    JsonObjectConst journal = expect["journal"].as<JsonObjectConst>();
    if (!journal.isNull())
    {
        V11_CHECK(device.journal.highWater == journal["highWater"].as<uint32_t>(),
                  "highWater " << device.journal.highWater << " expected " << journal["highWater"].as<uint32_t>());
        if (journal.containsKey("phase"))
        {
            const char *phase = device.journal.phase == NIVALO_PHASE_CLAIMED ? "claimed" : "done";
            V11_CHECK(device.journal.hasLast && std::strcmp(phase, str(journal["phase"])) == 0,
                      "phase " << phase << " expected " << str(journal["phase"]));
            if (journal["result"].isNull())
            {
                V11_CHECK(device.journal.phase == NIVALO_PHASE_CLAIMED, "a claimed record has no result");
            }
            else
            {
                V11_CHECK(resultText(device.journal.result) == expectedResultText(journal["result"]),
                          "result " << resultText(device.journal.result) << " expected "
                                    << expectedResultText(journal["result"]));
            }
        }
        else
        {
            V11_CHECK(!device.journal.hasLast, "unexpected journal record");
        }
    }
    if (expect.containsKey("pending"))
    {
        if (expect["pending"].isNull())
        {
            V11_CHECK(!device.pendingStored, "pending record should be cleared");
        }
        else
        {
            V11_CHECK(device.pendingStored && samePending(device.pending, pendingFrom(expect["pending"])),
                      "pending record differs");
        }
    }
    if (!expect["floor"].isNull())
    {
        V11_CHECK(device.floor == expect["floor"].as<uint32_t>(),
                  "floor " << device.floor << " expected " << expect["floor"].as<uint32_t>());
    }
}

NivaloImageIdentity imageFrom(JsonVariantConst spec, FakeDevice &device)
{
    NivaloImageIdentity image;
    std::strncpy(image.productId, str(spec["productId"]), 36U);
    image.securityVersion = spec["securityVersion"].as<uint32_t>();
    device.slot = std::string(str(spec["slotAscii"])) + std::string(spec["erasedTailBytes"].as<size_t>(), '\xff');
    device.hasSlot = true;
    return image;
}

int runCases(JsonObjectConst root)
{
    int checked = 0;
    for (JsonObjectConst testCase : root["cases"].as<JsonArrayConst>())
    {
        Harness harness(root, testCase);
        int stepIndex = 0;
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            context() = std::string(str(testCase["id"])) + " step " + std::to_string(stepIndex++) + " " + str(step["action"]);
            const std::string action = str(step["action"]);
            harness.device.beginStep(step);
            if (action == "boot")
            {
                NivaloImageIdentity image;
                const bool hasImage = !step["runningImage"].isNull();
                if (hasImage)
                {
                    image = imageFrom(step["runningImage"], harness.device);
                }
                else
                {
                    harness.device.hasSlot = false;
                }
                harness.device.interrupt = str(step["interrupt"]);
                harness.boot(hasImage ? &image : NULL, false);
                if (harness.powered)
                {
                    // ACKs the device publishes after its next birth.
                    harness.executor->republishResult();
                }
            }
            else
            {
                V11_CHECK(harness.powered, "a power-loss step must be followed by boot");
                try
                {
                    if (action == "deliver")
                    {
                        harness.device.stage = harness.executor->busy() ? harness.device.stage : STAGE_IDLE;
                        harness.deliver(step);
                    }
                    else if (action == "complete")
                    {
                        harness.complete();
                    }
                    else if (action == "heartbeat")
                    {
                        harness.executor->republishResult();
                    }
                    else
                    {
                        V11_CHECK(false, "unknown action " << action);
                    }
                }
                catch (const PowerCut &)
                {
                    harness.powered = false;
                }
            }
            checkExpectations(harness, step["expect"].as<JsonObjectConst>());
            checked++;
        }
    }
    return checked;
}

int clockValidityCases(JsonObjectConst root)
{
    int checked = 0;
    for (JsonObjectConst sample : root["clockValidity"].as<JsonArrayConst>())
    {
        context() = std::string("clockValidity: ") + str(sample["description"]);
        NivaloClock clock;
        const int64_t base = 1000000;
        const int64_t utcBase = 1795000000000LL;
        int64_t now = base;
        if (sample["syncedThisBoot"].as<bool>())
        {
            clock.onSync(utcBase, base);
            const double step = sample["backwardStepSeconds"].as<double>();
            if (step > 0)
            {
                // A second synchronisation 10 s later that steps back by step seconds.
                const int64_t later = base + 10000000;
                clock.onSync(utcBase + 10000 - (int64_t)std::llround(step * 1000.0), later);
                now = later;
            }
        }
        now += (int64_t)std::llround(sample["secondsSinceSync"].as<double>() * 1000000.0);
        V11_CHECK(clock.valid(now) == sample["valid"].as<bool>(), "valid " << clock.valid(now));
        checked++;
    }
    return checked;
}

int fingerprintCases(JsonObjectConst root)
{
    int checked = 0;
    NivaloTopics topics;
    topics.configure(DeviceId);
    for (JsonObjectConst sample : root["fingerprints"].as<JsonArrayConst>())
    {
        context() = std::string("fingerprint: ") + str(sample["description"]);
        const std::string envelope = str(sample["envelope"]);
        DynamicJsonDocument parsed(8192);
        deserializeJson(parsed, envelope);
        const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + "/commands/" + str(parsed["correlationId"]);
        NivaloOperation operation;
        const NivaloDownlinkOutcome outcome = nivaloParseDownlink(
            topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()), envelope.size(), &operation);
        char hex[65];
        nivaloHexEncode(operation.fingerprint, 32U, hex);
        V11_CHECK(outcome == NIVALO_DOWNLINK_IDENTIFIED && std::string(hex) == str(sample["sha256"]),
                  "fingerprint " << hex);
        checked++;
    }
    return checked;
}

// --- Focused regressions -------------------------------------------------------------------------

const char FirmwareMember[] = ",\"firmware\":{\"version\":\"1.0.0\",\"hardware\":\"esp32-standalone\",\"targets\":[\"esp32\"]}";

std::string commandIdFor(uint32_t seq)
{
    char id[37];
    std::snprintf(id, sizeof(id), "44444444-4444-4444-8444-4444%08lx", (unsigned long)seq);
    return id;
}

// One identified downlink through the real parser; extra is spliced into the envelope.
NivaloOperation parsed(const std::string &route, const std::string &id, const std::string &payload,
                       const std::string &extra = "")
{
    std::string envelope = envelopeFor(id, payload);
    envelope.insert(envelope.size() - 1U, extra);
    const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + "/" + route + "/" + id;
    NivaloTopics topics;
    topics.configure(DeviceId);
    NivaloOperation operation;
    V11_CHECK(nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()),
                                  envelope.size(), &operation) == NIVALO_DOWNLINK_IDENTIFIED,
              "downlink not identified");
    return operation;
}

NivaloOperation commandOperation(uint32_t seq, const std::string &arguments, const std::string &extra = "")
{
    const std::string payload = "{\"commandSeq\":" + std::to_string(seq) +
                                ",\"issuedAt\":\"2026-11-24T12:00:00Z\",\"expiresAt\":\"2026-11-24T12:05:00Z\","
                                "\"command\":\"configure\",\"arguments\":" + arguments + "}";
    return parsed("commands", commandIdFor(seq), payload, extra);
}

// A device already booted with an empty journal, its clock at 12:00:30.
struct Focus
{
    DynamicJsonDocument caseDocument{256};
    DynamicJsonDocument stepDocument{1024};
    std::unique_ptr<Harness> harness;

    explicit Focus(JsonObjectConst root)
    {
        deserializeJson(caseDocument, "{\"journal\":{\"highWater\":0}}");
        harness.reset(new Harness(root, caseDocument.as<JsonObjectConst>()));
        step("{\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
    }
    void step(const char *json)
    {
        stepDocument.clear();
        deserializeJson(stepDocument, json);
        device().beginStep(stepDocument.as<JsonVariantConst>());
        device().calls.clear();
    }
    FakeDevice &device() { return harness->device; }
    NivaloExecutor &executor() { return *harness->executor; }
    std::string acks() const
    {
        std::string text;
        for (const NivaloAck &ack : harness->device.acks) text += ackText(ack);
        return text;
    }
};

size_t indexOf(const std::vector<std::string> &calls, const std::string &name)
{
    for (size_t i = 0; i < calls.size(); i++)
        if (calls[i] == name) return i;
    return calls.size();
}

int asyncCompletionCases(JsonObjectConst root)
{
    int checked = 0;
    Focus focus(root);
    focus.device().validator = [](JsonObjectConst) { return true; };
    focus.device().customHandler = [](JsonObjectConst) { return NIVALO_FUNCTION_PENDING; };

    context() = "B2: a stale or unknown token completes nothing";
    focus.executor().deliver(commandOperation(43U, "{\"to\":1}"));
    const uint32_t first = focus.device().lastToken;
    V11_CHECK(first != 0U && focus.executor().busy() && focus.acks() == "{43 accepted}", focus.acks());
    focus.step("{}");
    V11_CHECK(!focus.executor().completeFunction(first + 1U, NIVALO_FUNCTION_SUCCEEDED), "unknown token accepted");
    V11_CHECK(!focus.executor().completeFunction(0U, NIVALO_FUNCTION_SUCCEEDED), "zero token accepted");
    V11_CHECK(!focus.executor().completeFunction(first, NIVALO_FUNCTION_PENDING), "pending is not a completion");
    V11_CHECK(focus.device().acks.empty() && focus.device().journal.phase == NIVALO_PHASE_CLAIMED &&
                  focus.executor().busy(),
              "a rejected completion changed the journal");
    V11_CHECK(focus.executor().completeFunction(first, NIVALO_FUNCTION_SUCCEEDED) && !focus.executor().busy() &&
                  focus.acks() == "{43 succeeded}",
              focus.acks());
    checked++;

    context() = "B2: a late duplicate completion of A cannot finish B";
    focus.step("{\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
    focus.executor().deliver(commandOperation(44U, "{\"to\":2}"));
    const uint32_t second = focus.device().lastToken;
    V11_CHECK(second != first && focus.executor().busy(), "second operation not running");
    focus.step("{}");
    V11_CHECK(!focus.executor().completeFunction(first, NIVALO_FUNCTION_FAILED), "A's token completed B");
    V11_CHECK(focus.device().acks.empty() && focus.device().journal.seq == 44U &&
                  focus.device().journal.phase == NIVALO_PHASE_CLAIMED,
              "B's claim was overwritten");
    V11_CHECK(focus.executor().completeFunction(second, NIVALO_FUNCTION_SUCCEEDED) && focus.acks() == "{44 succeeded}",
              focus.acks());
    checked++;

    context() = "B2: busy ends only once the terminal result is durable";
    focus.step("{\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
    focus.executor().deliver(commandOperation(45U, "{\"to\":3}"));
    const uint32_t third = focus.device().lastToken;
    focus.step("{\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
    focus.device().failTerminalWrite = true;
    V11_CHECK(!focus.executor().completeFunction(third, NIVALO_FUNCTION_SUCCEEDED), "undurable completion accepted");
    V11_CHECK(focus.executor().busy() && focus.executor().blocked() && focus.device().acks.empty() &&
                  focus.device().journal.phase == NIVALO_PHASE_CLAIMED,
              "busy released or result ACKed before it was durable");
    focus.executor().deliver(commandOperation(46U, "{\"to\":4}"));
    V11_CHECK(focus.device().handlerCalls == 0 && focus.device().acks.empty(), "a new operation started");
    checked++;
    return checked;
}

int argumentCases(JsonObjectConst root)
{
    int checked = 0;
    context() = "H3: a value just below a threshold reaches validator and handler unchanged";
    {
        Focus focus(root);
        double validated = -1.0, handled = -1.0;
        focus.device().validator = [&validated](JsonObjectConst arguments) {
            validated = arguments["setpoint"].as<double>();
            return arguments["setpoint"].is<double>() && validated < 1.0;
        };
        focus.device().customHandler = [&handled](JsonObjectConst arguments) {
            handled = arguments["setpoint"].as<double>();
            return NIVALO_FUNCTION_SUCCEEDED;
        };
        const NivaloOperation operation = commandOperation(43U, "{\"setpoint\":0.9999999999}");
        V11_CHECK(std::string(operation.arguments) == "{\"setpoint\":0.9999999999}", "argument bytes changed");
        focus.executor().deliver(operation);
        const double sent = std::strtod("0.9999999999", NULL);
        V11_CHECK(focus.acks() == "{43 accepted}{43 succeeded}", focus.acks());
        V11_CHECK(validated == sent && handled == sent && handled < 1.0,
                  "validator saw " << validated << ", handler saw " << handled);
        checked++;
    }

    context() = "H3: a non-finite value is refused before the claim";
    {
        Focus focus(root);
        focus.device().validator = [](JsonObjectConst) { return true; };
        focus.device().customHandler = [](JsonObjectConst) { return NIVALO_FUNCTION_SUCCEEDED; };
        focus.executor().deliver(commandOperation(43U, "{\"setpoint\":1e999}"));
        V11_CHECK(focus.acks() == "{43 failed invalid_command}" && focus.device().handlerCalls == 0 &&
                      indexOf(focus.device().calls, "claim") == focus.device().calls.size(),
                  focus.acks());
        checked++;
    }

    context() = "H3: unrepresentable numbers";
    {
        NivaloPreparedArguments arguments;
        const char *const refused[] = {"{\"v\":1e999}", "{\"v\":-1e999}", "{\"v\":1e-999}", "{\"v\":[1,2e400]}",
                                       "{\"v\":99999999999999999999}", "{\"v\":-9223372036854775809}"};
        for (const char *text : refused)
            V11_CHECK(!arguments.prepare(text, std::strlen(text)), "accepted " << text);
        const char *const accepted[] = {"{\"v\":0}", "{\"v\":-0.0}", "{\"v\":18446744073709551615}",
                                        "{\"v\":-9223372036854775808}", "{\"v\":{\"w\":[1.5,\"x\",true]}}", "{}"};
        for (const char *text : accepted)
            V11_CHECK(arguments.prepare(text, std::strlen(text)), "refused " << text);
        checked++;
    }

    context() = "H3: a number is the correctly rounded value of its original token";
    {
        struct Case
        {
            const char *text;
            double expected;
        };
        // ArduinoJson 6.21 alone yields 1, 1000000000000000 and 184467440737095516160.
        const Case cases[] = {
            {"{\"v\":1.0000000000000002220446049250313080847263336181640625}", 1.0 + DBL_EPSILON},
            {"{\"v\":1000000000000000.5}", 1000000000000000.5},
            {"{\"v\":18446744073709551616.0}", 18446744073709551616.0},
            {"{\"v\":[0.1,{\"w\":-2.5e-3}]}", 0.1},
        };
        for (const Case &sample : cases)
        {
            NivaloPreparedArguments arguments;
            const bool prepared = arguments.prepare(sample.text, std::strlen(sample.text));
            JsonVariantConst value = arguments.object()["v"];
            const double actual = value.is<JsonArrayConst>() ? value[0].as<double>() : value.as<double>();
            V11_CHECK(prepared && actual == sample.expected,
                      sample.text << " prepared as " << std::setprecision(17) << actual);
            if (value.is<JsonArrayConst>())
            {
                V11_CHECK(value[1]["w"].as<double>() == -2.5e-3, "nested value " << value[1]["w"].as<double>());
            }
        }
        checked++;
    }

    context() = "H3: a validator limit of 1 refuses 1 + 2^-52 before the claim";
    {
        Focus focus(root);
        focus.device().validator = [](JsonObjectConst arguments) {
            return arguments["setpoint"].is<double>() && arguments["setpoint"].as<double>() <= 1.0;
        };
        focus.device().customHandler = [](JsonObjectConst) { return NIVALO_FUNCTION_SUCCEEDED; };
        focus.executor().deliver(
            commandOperation(43U, "{\"setpoint\":1.0000000000000002220446049250313080847263336181640625}"));
        V11_CHECK(focus.acks() == "{43 failed invalid_command}" && focus.device().handlerCalls == 0 &&
                      indexOf(focus.device().calls, "claim") == focus.device().calls.size(),
                  "an over-limit setpoint passed: " << focus.acks());
        checked++;
    }
    return checked;
}

int orderingCases(JsonObjectConst root)
{
    int checked = 0;
    context() = "H7: the handler call directly follows the final clock reading";
    {
        Focus focus(root);
        focus.device().validator = [](JsonObjectConst) { return true; };
        focus.device().customHandler = [](JsonObjectConst) { return NIVALO_FUNCTION_SUCCEEDED; };
        focus.executor().deliver(commandOperation(43U, "{\"to\":1}"));
        const std::vector<std::string> &calls = focus.device().calls;
        const size_t prepare = indexOf(calls, "prepare"), claim = indexOf(calls, "claim"), arm = indexOf(calls, "arm"),
                     invoke = indexOf(calls, "invoke");
        std::string trace;
        for (const std::string &call : calls) trace += call + " ";
        V11_CHECK(prepare < claim && claim < arm && arm < invoke && invoke < calls.size(), trace);
        // Arming (the completion mailbox and the argument view) precedes the final reading.
        V11_CHECK(invoke > 1U && calls[invoke - 1U] == "clock" && arm < invoke - 1U,
                  "work between the final reading and the handler: " << trace);
        checked++;
    }

    context() = "H7: a rejection by the final reading withdraws the armed token";
    {
        Focus focus(root);
        focus.device().validator = [](JsonObjectConst) { return true; };
        focus.device().customHandler = [](JsonObjectConst) { return NIVALO_FUNCTION_SUCCEEDED; };
        // Claimed at 12:00:30; the final reading is past expiresAt (12:05:00).
        focus.step("{\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
                   "\"start\":{\"valid\":true,\"now\":\"2026-11-24T12:05:01Z\",\"elapsed\":271}}}");
        focus.executor().deliver(commandOperation(43U, "{\"to\":1}"));
        const std::vector<std::string> &calls = focus.device().calls;
        std::string trace;
        for (const std::string &call : calls) trace += call + " ";
        const size_t arm = indexOf(calls, "arm"), disarm = indexOf(calls, "disarm");
        V11_CHECK(arm < disarm && disarm < calls.size() && indexOf(calls, "invoke") == calls.size() &&
                      focus.device().armedToken == 0U,
                  trace);
        V11_CHECK(focus.acks() == "{43 accepted}{43 failed expired}" && !focus.executor().busy(), focus.acks());
        checked++;
    }
    return checked;
}

// The signed OTA job of the vectors (accepted by the default device).
std::string otaPayload(JsonObjectConst root, std::string *id)
{
    for (JsonObjectConst testCase : root["cases"].as<JsonArrayConst>())
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
            if (std::strcmp(str(step["route"]), "ota") == 0 && std::strcmp(str(step["handler"]), "downloading") == 0)
            {
                *id = str(step["commandId"]);
                return compact(step["payload"]);
            }
    V11_CHECK(false, "no OTA job in the vectors");
    return "";
}

int pendingCleanupCases(JsonObjectConst root)
{
    int checked = 0;
    std::string id;
    const std::string payload = otaPayload(root, &id);
    // Downloaded and pending, then the activation reading is past expiresAt.
    const char ExpiredAfterPending[] = "{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
                                       "\"start\":{\"valid\":true,\"now\":\"2026-11-24T14:00:01Z\",\"elapsed\":7171}}}";

    context() = "M11: a failed terminal write keeps the pending record";
    {
        Focus focus(root);
        focus.step(ExpiredAfterPending);
        focus.device().failTerminalWrite = true;
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.device().pendingStored && focus.device().journal.phase == NIVALO_PHASE_CLAIMED &&
                      focus.device().activations == 0 && focus.acks() == "{43 accepted}",
                  "pending discarded before the result was durable: " << focus.acks());
        focus.device().failTerminalWrite = false;
        focus.harness->boot(NULL, false);
        V11_CHECK(focus.device().journal.phase == NIVALO_PHASE_DONE && !focus.device().pendingStored &&
                      resultText(focus.device().journal.result) == "indeterminate/execution_unknown",
                  "boot did not reconcile with the kept evidence: " << resultText(focus.device().journal.result));
        checked++;
    }

    context() = "M11: an activation refusal whose result cannot be stored keeps the pending record";
    {
        Focus focus(root);
        focus.step("{\"handler\":\"activationRejected\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
                   "\"start\":{\"valid\":true,\"now\":\"2026-11-24T12:10:00Z\",\"elapsed\":570}}}");
        focus.device().failTerminalWrite = true;
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.device().activations == 1 && focus.device().pendingStored &&
                      focus.device().journal.phase == NIVALO_PHASE_CLAIMED,
                  "pending discarded before the result was durable");
        checked++;
    }

    context() = "M11: a reset after the durable result only leaves a record to clear";
    {
        Focus focus(root);
        focus.step(ExpiredAfterPending);
        focus.device().powerCutOnClearPending = true;
        try
        {
            focus.executor().deliver(parsed("ota", id, payload));
            V11_CHECK(false, "the clear was not reached");
        }
        catch (const PowerCut &)
        {
        }
        V11_CHECK(focus.device().pendingStored && resultText(focus.device().journal.result) == "failed/expired" &&
                      focus.acks() == "{43 accepted}{43 failed expired}",
                  focus.acks());
        focus.device().powerCutOnClearPending = false;
        focus.harness->boot(NULL, false);
        V11_CHECK(!focus.device().pendingStored && resultText(focus.device().journal.result) == "failed/expired",
                  "boot changed a durable result");
        checked++;
    }
    return checked;
}

// The running image of the vectors' successful activation (product 1111..., security version 7).
JsonVariantConst activatedImage(JsonObjectConst root)
{
    for (JsonObjectConst testCase : root["cases"].as<JsonArrayConst>())
        if (std::strcmp(str(testCase["id"]), "O2-activated") == 0)
            for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
                if (!step["runningImage"].isNull()) return step["runningImage"];
    V11_CHECK(false, "no activated image in the vectors");
    return JsonVariantConst();
}

// The vectors' OTA job (version 7, committed floor 6) is installed and selected; the device
// restarts with the claim and the pending record durable.
void activateAndRestart(Focus &focus, JsonObjectConst root)
{
    std::string id;
    const std::string payload = otaPayload(root, &id);
    focus.step("{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
               "\"start\":{\"valid\":true,\"now\":\"2026-11-24T12:01:30Z\",\"elapsed\":60}}}");
    try
    {
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(false, "the activation did not restart");
    }
    catch (const PowerCut &)
    {
    }
    V11_CHECK(focus.device().activations == 1 && focus.device().pendingStored &&
                  focus.device().journal.phase == NIVALO_PHASE_CLAIMED && focus.device().floor == 6U,
              "activation setup");
}

int reconciliationCases(JsonObjectConst root)
{
    int checked = 0;
    std::string id;
    const std::string payload = otaPayload(root, &id);

    context() = "N2: success is not journaled while the floor is unreadable";
    {
        Focus focus(root);
        activateAndRestart(focus, root);
        NivaloImageIdentity image = imageFrom(activatedImage(root), focus.device());
        focus.device().floorReadResult = NIVALO_STORE_UNREADABLE;
        focus.step("{}");
        focus.harness->boot(&image, false);
        focus.executor().republishResult();
        V11_CHECK(focus.device().journal.phase == NIVALO_PHASE_CLAIMED && focus.device().pendingStored &&
                      focus.executor().reconciling() && focus.executor().busy() && focus.device().acks.empty() &&
                      indexOf(focus.device().calls, "writeFloor") == focus.device().calls.size(),
                  "reconciled over an unreadable floor: " << focus.acks());
        // Meanwhile the job is still running and nothing new starts.
        focus.step("{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:02:00Z\"}}");
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.acks() == "{43 running}" && focus.device().activations == 0, focus.acks());
        focus.step("{}");
        focus.executor().retryReconciliation();
        V11_CHECK(focus.executor().reconciling() && focus.device().journal.phase == NIVALO_PHASE_CLAIMED &&
                      focus.device().pendingStored,
                  "a retry with the floor still unreadable resolved the claim");
        // The old floor (6) reads again: raised to the installed version, then success, then clear.
        focus.device().floorReadResult = NIVALO_STORE_OK;
        focus.executor().retryReconciliation();
        focus.executor().republishResult();
        V11_CHECK(!focus.executor().reconciling() && !focus.executor().busy() && focus.device().floor == 7U &&
                      focus.harness->ota.committedFloor == 7U && focus.harness->ota.floorReadable &&
                      resultText(focus.device().journal.result) == "succeeded" && !focus.device().pendingStored &&
                      focus.acks() == "{43 succeeded}",
                  "floor " << focus.device().floor << " result " << resultText(focus.device().journal.result) << " "
                           << focus.acks());
        const std::vector<std::string> &calls = focus.device().calls;
        V11_CHECK(indexOf(calls, "writeFloor") < indexOf(calls, "done") && indexOf(calls, "done") < indexOf(calls, "clearPending"),
                  "floor, result and clear out of order");
        checked++;
    }

    context() = "N2: a higher committed floor is kept";
    {
        Focus focus(root);
        activateAndRestart(focus, root);
        NivaloImageIdentity image = imageFrom(activatedImage(root), focus.device());
        focus.device().floor = 12U;
        focus.harness->boot(&image, false);
        V11_CHECK(focus.device().floor == 12U && resultText(focus.device().journal.result) == "succeeded",
                  "floor " << focus.device().floor);
        checked++;
    }

    context() = "M11: an unreadable pending record leaves the claim unresolved";
    {
        Focus focus(root);
        activateAndRestart(focus, root);
        NivaloImageIdentity image = imageFrom(activatedImage(root), focus.device());
        focus.device().pendingReadResult = NIVALO_STORE_UNREADABLE;
        focus.step("{}");
        focus.harness->boot(&image, false);
        V11_CHECK(focus.device().journal.phase == NIVALO_PHASE_CLAIMED && focus.device().pendingStored &&
                      focus.executor().reconciling() && indexOf(focus.device().calls, "clearPending") ==
                                                            focus.device().calls.size(),
                  "a pending record that did not read was resolved or cleared");
        focus.device().pendingReadResult = NIVALO_STORE_OK;
        focus.executor().retryReconciliation();
        V11_CHECK(!focus.executor().reconciling() && resultText(focus.device().journal.result) == "succeeded" &&
                      focus.device().floor == 7U && !focus.device().pendingStored,
                  "result " << resultText(focus.device().journal.result));
        checked++;
    }

    context() = "M11: a damaged pending record is cleared only after the terminal result is durable";
    {
        Focus focus(root);
        activateAndRestart(focus, root);
        NivaloImageIdentity image = imageFrom(activatedImage(root), focus.device());
        focus.device().pendingReadResult = NIVALO_STORE_CORRUPT;
        focus.device().failBootJournalWrite = true;
        focus.step("{}");
        focus.harness->boot(&image, false);
        V11_CHECK(focus.executor().blocked() && focus.device().journal.phase == NIVALO_PHASE_CLAIMED &&
                      focus.device().pendingStored,
                  "the pending record went before the terminal result was durable");
        focus.device().failBootJournalWrite = false;
        focus.harness->boot(&image, false);
        V11_CHECK(resultText(focus.device().journal.result) == "indeterminate/execution_unknown" &&
                      !focus.device().pendingStored && focus.device().floor == 6U,
                  "result " << resultText(focus.device().journal.result));
        checked++;
    }
    return checked;
}

std::string phasesText(const std::vector<std::string> &phases)
{
    std::string text;
    for (const std::string &phase : phases) text += (text.empty() ? "" : " ") + phase;
    return text;
}

// The application's OTA hook (NivaloDevice::onOta): told before the download, and told the update
// ended (failed) or is about to restart, on every path; never for a job refused before its claim.
int otaPhaseCases(JsonObjectConst root)
{
    int checked = 0;
    std::string id;
    const std::string payload = otaPayload(root, &id);
    const char Now[] = "\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}";
    struct Path
    {
        const char *handler;
        const char *phases;
        bool restarts;
        // discardImage() calls: only a verified image the job ends without selecting is discarded (#119);
        // a selected (or possibly selected) one is left for the restart, and a refused download left none.
        int discards;
    };
    const Path paths[] = {
        {"installed", "starting restarting", true, 0},
        {"activationUncertain", "starting restarting", true, 0},
        {"imageRejected", "starting failed", false, 0},
        {"downloadUncertain", "starting failed", false, 0},
        {"activationRejected", "starting failed", false, 1},
    };
    for (const Path &path : paths)
    {
        context() = std::string("OTA hook: ") + path.handler;
        Focus focus(root);
        // The activation reading after the pending write is a fresh one, ten minutes later.
        const std::string step = std::string("{\"handler\":\"") + path.handler +
                                 "\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
                                 "\"start\":{\"valid\":true,\"now\":\"2026-11-24T12:10:00Z\",\"elapsed\":570}}}";
        focus.step(step.c_str());
        bool restarted = false;
        try
        {
            focus.executor().deliver(parsed("ota", id, payload));
        }
        catch (const PowerCut &)
        {
            restarted = true;
        }
        V11_CHECK(restarted == path.restarts && phasesText(focus.device().otaPhases) == path.phases &&
                      focus.device().discards == path.discards,
                  phasesText(focus.device().otaPhases) << ", " << focus.device().discards << " discards");
        checked++;
    }

    context() = "OTA: a download that may have left a startable image ends indeterminate, without a restart (#110)";
    {
        Focus focus(root);
        focus.step((std::string("{\"handler\":\"downloadUncertain\",") + Now + "}").c_str());
        bool restarted = false;
        try
        {
            focus.executor().deliver(parsed("ota", id, payload));
        }
        catch (const PowerCut &)
        {
            restarted = true;
        }
        V11_CHECK(!restarted && focus.device().journal.phase == NIVALO_PHASE_DONE && !focus.device().pendingStored &&
                      focus.device().activations == 0 &&
                      resultText(focus.device().journal.result) == "indeterminate/execution_unknown" &&
                      focus.acks() == "{43 accepted}{43 indeterminate execution_unknown}" && !focus.executor().busy(),
                  "uncertain download: " << focus.acks() << (restarted ? ", restarted" : ""));
        focus.harness->boot(NULL, false);
        V11_CHECK(resultText(focus.device().journal.result) == "indeterminate/execution_unknown",
                  "boot changed the result to " << resultText(focus.device().journal.result));
        checked++;
    }

    context() = "OTA hook: the activation reading is past expiresAt";
    {
        Focus focus(root);
        focus.step("{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
                   "\"start\":{\"valid\":true,\"now\":\"2026-11-24T14:00:01Z\",\"elapsed\":7171}}}");
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(phasesText(focus.device().otaPhases) == "starting failed" && focus.device().activations == 0,
                  phasesText(focus.device().otaPhases));
        checked++;
    }

    context() = "OTA hook: an asynchronous download that is refused";
    {
        Focus focus(root);
        focus.step((std::string("{\"handler\":\"downloading\",") + Now + "}").c_str());
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(phasesText(focus.device().otaPhases) == "starting", phasesText(focus.device().otaPhases));
        const uint32_t token = focus.device().lastToken;
        focus.step((std::string("{") + Now + "}").c_str());
        V11_CHECK(focus.executor().completeDownload(token, NIVALO_DOWNLOAD_REJECTED) &&
                      phasesText(focus.device().otaPhases) == "starting failed",
                  phasesText(focus.device().otaPhases));
        checked++;
    }

    context() = "OTA hook: the application is not told STARTING in time: nothing is downloaded, and the job fails";
    {
        Focus focus(root);
        focus.step((std::string("{\"handler\":\"installed\",") + Now + "}").c_str());
        focus.device().startingTold = false;
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.device().downloads == 0 && focus.device().activations == 0 && !focus.device().pendingStored &&
                      phasesText(focus.device().otaPhases) == "starting failed" &&
                      focus.acks() == "{43 accepted}{43 failed ota_rejected}" && !focus.executor().busy(),
                  phasesText(focus.device().otaPhases) << " " << focus.acks() << ", " << focus.device().downloads
                                                       << " downloads");
        checked++;
    }

    context() = "OTA hook: a job is not consumed while its phases have no room; it runs once they do";
    {
        Focus focus(root);
        focus.step((std::string("{\"handler\":\"imageRejected\",") + Now + "}").c_str());
        focus.device().otaPhaseRoom = false;
        const uint32_t highWater = focus.executor().journal().highWater;
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.acks().empty() && focus.device().otaPhases.empty() && focus.device().downloads == 0 &&
                      !focus.executor().busy() && focus.executor().journal().highWater == highWater,
                  "consumed without room: " << focus.acks() << " " << phasesText(focus.device().otaPhases));
        focus.device().otaPhaseRoom = true;
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(phasesText(focus.device().otaPhases) == "starting failed" && focus.device().downloads == 1,
                  phasesText(focus.device().otaPhases));
        checked++;
    }

    context() = "OTA hook: a job refused before its claim reports nothing";
    {
        Focus focus(root);
        focus.step("{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T14:00:01Z\"}}");
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.device().otaPhases.empty() && focus.acks() == "{43 failed expired}",
                  phasesText(focus.device().otaPhases) << " " << focus.acks());
        checked++;
    }
    return checked;
}

// #119: a job that ends with its verified image unselected discards it from the update slot before the
// result is stored, so a bootloader fallback can't start it later. The result stands only when the slot
// then holds no image; otherwise the job ends indeterminate/execution_unknown, still without a restart.
int unselectedImageCases(JsonObjectConst root)
{
    int checked = 0;
    std::string id;
    const std::string payload = otaPayload(root, &id);
    struct Path
    {
        const char *name;
        // The step: the claim at 12:00:30, then the activation reading ("start"), when there is one.
        const char *step;
        bool failPendingWrite;
        // activateImage() calls: none when the job ends before the activation.
        int activations;
        // The terminal ACK once the image is discarded, and when it can't be.
        const char *discarded;
        const char *kept;
    };
    const Path paths[] = {
        {"the pending record can't be written",
         "{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}", true, 0,
         "{43 failed storage_error}", "{43 indeterminate execution_unknown}"},
        {"the activation reading is past expiresAt",
         "{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
         "\"start\":{\"valid\":true,\"now\":\"2026-11-24T14:00:01Z\",\"elapsed\":7171}}}",
         false, 0, "{43 failed expired}", "{43 indeterminate execution_unknown}"},
        {"the clock is not valid at the activation reading",
         "{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
         "\"start\":{\"valid\":false,\"elapsed\":60}}}",
         false, 0, "{43 failed clock_unsynced deferred}", "{43 indeterminate execution_unknown deferred}"},
        {"the activation is rejected",
         "{\"handler\":\"activationRejected\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\","
         "\"start\":{\"valid\":true,\"now\":\"2026-11-24T12:10:00Z\",\"elapsed\":570}}}",
         false, 1, "{43 failed ota_rejected}", "{43 indeterminate execution_unknown}"},
    };
    for (const Path &path : paths)
    {
        for (int clears = 1; clears >= 0; clears--)
        {
            context() = std::string("#119: ") + path.name + (clears ? ", image discarded" : ", image not discarded");
            Focus focus(root);
            focus.step(path.step);
            focus.device().failPendingWrite = path.failPendingWrite;
            focus.device().discardClears = clears != 0;
            bool restarted = false;
            try
            {
                focus.executor().deliver(parsed("ota", id, payload));
            }
            catch (const PowerCut &)
            {
                restarted = true;
            }
            const std::vector<std::string> &calls = focus.device().calls;
            const std::string expected = std::string("{43 accepted}") + (clears ? path.discarded : path.kept);
            V11_CHECK(!restarted && focus.device().discards == 1 && focus.device().activations == path.activations &&
                          focus.acks() == expected &&
                          focus.device().slotHoldsImage == !clears && !focus.executor().busy() &&
                          focus.device().journal.phase == NIVALO_PHASE_DONE && !focus.device().pendingStored &&
                          phasesText(focus.device().otaPhases) == "starting failed",
                      focus.acks() << " expected " << expected << ", " << focus.device().discards << " discards"
                                   << (restarted ? ", restarted" : ""));
            // The discard comes first: no definite failure is stored while the image may still be startable.
            V11_CHECK(indexOf(calls, "discard") < indexOf(calls, "done") &&
                          indexOf(calls, "done") < indexOf(calls, "clearPending"),
                      "discard, result and clear out of order");
            // ...and after the single activation call, when there is one.
            if (path.activations == 1)
            {
                V11_CHECK(indexOf(calls, "activate") < indexOf(calls, "discard"), "discarded before the activation");
            }
            const std::string result = resultText(focus.device().journal.result);
            focus.harness->boot(NULL, false);
            V11_CHECK(resultText(focus.device().journal.result) == result && focus.device().discards == 1,
                      "boot changed the result to " << resultText(focus.device().journal.result));
            checked++;
        }
    }

    // A reset during the discard leaves the claim and the pending record to boot reconciliation, whichever
    // image the bootloader then starts: the old one (indeterminate), or the candidate, when otadata selects
    // its slot and the erase hadn't reached it (succeeded, with the floor raised: that image does run).
    for (int candidateBoots = 0; candidateBoots <= 1; candidateBoots++)
    {
        context() = std::string("#119: a reset during the discard, then the ") +
                    (candidateBoots ? "candidate" : "old image") + " boots";
        Focus focus(root);
        focus.step(paths[1].step);
        focus.device().powerCutOnDiscard = true;
        try
        {
            focus.executor().deliver(parsed("ota", id, payload));
            V11_CHECK(false, "the discard was not reached");
        }
        catch (const PowerCut &)
        {
        }
        V11_CHECK(focus.device().journal.phase == NIVALO_PHASE_CLAIMED && focus.device().pendingStored &&
                      focus.acks() == "{43 accepted}",
                  "a result was stored before the discard finished: " << focus.acks());
        focus.device().powerCutOnDiscard = false;
        NivaloImageIdentity candidate;
        if (candidateBoots)
        {
            candidate = imageFrom(activatedImage(root), focus.device());
        }
        focus.harness->boot(candidateBoots ? &candidate : NULL, false);
        const std::string expected = candidateBoots ? "succeeded" : "indeterminate/execution_unknown";
        V11_CHECK(resultText(focus.device().journal.result) == expected && !focus.device().pendingStored &&
                      focus.device().floor == (candidateBoots ? 7U : 6U),
                  "result " << resultText(focus.device().journal.result) << ", floor " << focus.device().floor);
        checked++;
    }

    context() = "#119: an asynchronous download completed as verified and then expired is discarded too";
    {
        Focus focus(root);
        focus.step("{\"handler\":\"downloading\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
        focus.executor().deliver(parsed("ota", id, payload));
        const uint32_t token = focus.device().lastToken;
        focus.step(paths[1].step);
        V11_CHECK(focus.executor().completeDownload(token, focus.device().download("installed")) &&
                      focus.device().discards == 1 && !focus.device().slotHoldsImage &&
                      focus.acks() == "{43 failed expired}",
                  focus.acks() << ", " << focus.device().discards << " discards");
        checked++;
    }

    context() = "#119: a job that never verified an image discards nothing";
    {
        Focus focus(root);
        focus.step("{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
        focus.device().startingTold = false;
        focus.executor().deliver(parsed("ota", id, payload));
        V11_CHECK(focus.device().downloads == 0 && focus.device().discards == 0 &&
                      focus.acks() == "{43 accepted}{43 failed ota_rejected}",
                  focus.acks());
        checked++;
    }

    context() = "#119: a platform without its own discard confirms nothing, so no definite failure follows";
    {
        Focus focus(root);
        V11_CHECK(!focus.device().NivaloExecutorPlatform::discardImage(), "the default discard claims an empty slot");
        checked++;
    }
    return checked;
}

int firmwarePlacementCases(JsonObjectConst root)
{
    int checked = 0;
    context() = "M1: firmware metadata on a command is invalid, with no effect";
    {
        Focus focus(root);
        focus.device().validator = [](JsonObjectConst) { return true; };
        focus.device().customHandler = [](JsonObjectConst) { return NIVALO_FUNCTION_SUCCEEDED; };
        const NivaloOperation operation = commandOperation(43U, "{\"to\":1}", FirmwareMember);
        V11_CHECK(!operation.valid, "firmware placement accepted");
        focus.executor().deliver(operation);
        V11_CHECK(focus.acks() == "{43 failed invalid_command}" && focus.device().handlerCalls == 0, focus.acks());
        checked++;
    }
    context() = "M1: firmware metadata on an OTA job is invalid, with no effect";
    {
        Focus focus(root);
        focus.step("{\"handler\":\"installed\",\"clock\":{\"valid\":true,\"now\":\"2026-11-24T12:00:30Z\"}}");
        std::string id;
        const std::string payload = otaPayload(root, &id);
        const NivaloOperation operation = parsed("ota", id, payload, FirmwareMember);
        V11_CHECK(!operation.valid, "firmware placement accepted");
        focus.executor().deliver(operation);
        V11_CHECK(focus.acks() == "{43 failed invalid_command}" && focus.device().activations == 0 &&
                      !focus.device().pendingStored,
                  focus.acks());
        checked++;
    }
    return checked;
}
} // namespace
int main()
{
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.1/vectors/command-execution.json");
    JsonObjectConst root = document->as<JsonObjectConst>();
    int checked = clockValidityCases(root);
    checked += fingerprintCases(root);
    checked += runCases(root);
    checked += asyncCompletionCases(root);
    checked += argumentCases(root);
    checked += orderingCases(root);
    checked += pendingCleanupCases(root);
    checked += reconciliationCases(root);
    checked += firmwarePlacementCases(root);
    checked += otaPhaseCases(root);
    checked += unselectedImageCases(root);
    return finish("command-execution vectors", checked);
}
