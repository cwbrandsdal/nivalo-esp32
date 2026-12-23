// Updates on trial (protocol v1.2, specs/cloud-mqtt-v1.1.md sections 10.5, 11.4 and 11.5): replays
// fixtures/v1.2/vectors/trial.json against the firmware's executor, trial guard, image descriptor scanner and
// update check, and ACK builder. The board around them is a model: two application slots and the boot loader's
// view of the new one, the records (written through the journal codec, as the store does), the last reset's cause
// and a power cut (an exception) at a restart. The OTA job is the signed one of the v1.1 command-execution
// vectors (commandSeq 43, security version 7 over a floor of 6), so the executor's own precheck takes it.

#include "NivaloDownlink.h"
#include "NivaloExecutor.h"
#include "NivaloJournal.h"
#include "NivaloLayout.h"
#include "NivaloOtaPolicy.h"
#include "NivaloTrialGuard.h"
#include "NivaloUpdateCheck.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"
#include "v11_test_support.h"

#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";

struct PowerCut
{
};

std::string hexBytes(const std::string &hex)
{
    std::string bytes;
    for (size_t i = 0; i + 1U < hex.size(); i += 2U)
    {
        bytes.push_back((char)std::strtoul(hex.substr(i, 2U).c_str(), NULL, 16));
    }
    return bytes;
}

enum Candidate
{
    NO_IMAGE,
    WRITTEN,
    SELECTED,
    VALID,
    INVALID
};

const char *candidateName(Candidate candidate)
{
    static const char *const Names[] = {NULL, "written", "pending", "valid", "invalid"};
    return Names[candidate];
}

// The board: what survives a reset, and how this program's run behaves.
class Board : public NivaloExecutorPlatform
{
public:
    // Durable.
    bool journalStored = false;
    NivaloJournal journal;
    bool pendingStored = false;
    NivaloPendingRecord pending;
    uint32_t floor = 6U;
    bool reasonStored = false;
    uint8_t reason = NIVALO_REASON_NONE;
    bool runningNew = false;
    Candidate candidate = NO_IMAGE;
    std::string jobSha256;
    std::string lastReset;

    // This run.
    bool recordsUnreadable = false;
    bool storageOk = true;
    std::string interrupt;
    std::string image;
    std::vector<NivaloAck> acks;

    bool writeJournal(const NivaloJournal &record) override
    {
        if (!storageOk)
        {
            return false;
        }
        // Encoded and read back, as the store does: a went_back or confirmed result takes format 2.
        uint8_t blob[NivaloJournalBlobBytes + 8U];
        const size_t length = nivaloEncodeJournal(record, blob, sizeof(blob));
        NivaloJournal decoded;
        V11_CHECK(length > 0U && nivaloDecodeJournal(blob, length, &decoded), "journal codec");
        journal = decoded;
        journalStored = true;
        return true;
    }
    bool writePending(const NivaloPendingRecord &record) override
    {
        if (!storageOk)
        {
            return false;
        }
        pending = record;
        pendingStored = true;
        return true;
    }
    bool clearPending() override
    {
        if (!storageOk)
        {
            return false;
        }
        pendingStored = false;
        return true;
    }
    bool writeFloor(uint32_t value) override
    {
        if (!storageOk)
        {
            return false;
        }
        floor = value;
        return true;
    }
    NivaloStoreRead readPending(NivaloPendingRecord *record) override
    {
        if (recordsUnreadable)
        {
            return NIVALO_STORE_UNREADABLE;
        }
        if (!pendingStored)
        {
            return NIVALO_STORE_MISSING;
        }
        *record = pending;
        return NIVALO_STORE_OK;
    }
    NivaloStoreRead readFloor(uint32_t *value) override
    {
        *value = floor;
        return NIVALO_STORE_OK;
    }
    NivaloClockReading readClock() override
    {
        // Half a minute after the job was issued; it expires at 14:00.
        NivaloClockReading reading;
        reading.valid = true;
        V11_CHECK(nivaloParseUtc("2026-11-24T12:00:30Z", &reading.utcMs), "clock");
        reading.utcUs = reading.utcMs * 1000LL;
        reading.monotonicUs = 5000000000LL;
        return reading;
    }
    void publishAck(const NivaloAck &ack) override { acks.push_back(ack); }
    bool hasFunction(const char *) override { return false; }
    bool prepareFunction(const NivaloOperation &) override { return false; }
    bool armPrepared(uint32_t) override { return false; }
    NivaloFunctionOutcome invokePrepared() override { return NIVALO_FUNCTION_FAILED; }
    void disarmPrepared() override {}
    void releasePrepared() override {}
    NivaloRefreshOutcome refreshCatalog() override { return NIVALO_REFRESH_COMPLETE; }

    // 11.4 step 1 as the device decides it from the image's bytes: its descriptor's identity is the manifest's,
    // and a device with trial takes it only if its trailer says it handles the trial (nivaloCheckUpdate()).
    NivaloDownloadOutcome downloadImage(const NivaloOperation &operation, uint32_t) override
    {
        NivaloImageDescriptorScanner scanner;
        scanner.update(reinterpret_cast<const uint8_t *>(image.data()), image.size());
        NivaloImageIdentity identity;
        char profile[33];
        bool portable = false;
        static const NivaloAppPartition App0 = {true, NivaloOtaSubtype0, 0x10000U, 0x1E0000U};
        static const NivaloAppPartition App1 = {true, NivaloOtaSubtype1, 0x1F0000U, 0x1E0000U};
        if (!scanner.identity(&identity) || std::strcmp(identity.productId, operation.manifest.productId) != 0 ||
            identity.securityVersion != operation.manifest.securityVersion ||
            nivaloCheckUpdate(scanner, "esp32s3", false, nivaloPortableLayout(), App0, App1, profile, portable, true) !=
                NIVALO_UPDATE_ALLOWED)
        {
            return NIVALO_DOWNLOAD_REJECTED;
        }
        candidate = WRITTEN;
        jobSha256 = operation.manifest.sha256;
        return NIVALO_DOWNLOAD_VERIFIED;
    }
    // The selection itself is the vector's activate step (a power cut can come before it).
    NivaloActivationOutcome activateImage() override { return NIVALO_ACTIVATION_SELECTED; }
    bool discardImage() override
    {
        candidate = NO_IMAGE;
        return true;
    }
    bool hashRunningSlot(uint32_t, char output[65]) override
    {
        const std::string digest = runningNew ? jobSha256 : sha256Hex("the previous program");
        std::memcpy(output, digest.c_str(), 65U);
        return true;
    }
    void restart() override { throw PowerCut(); }

    NivaloImageState runningImageState() override
    {
        if (!runningNew)
        {
            return NIVALO_IMAGE_SETTLED;
        }
        return candidate == SELECTED ? NIVALO_IMAGE_UNCONFIRMED : candidate == VALID ? NIVALO_IMAGE_CONFIRMED : NIVALO_IMAGE_SETTLED;
    }
    bool markRunningValid() override
    {
        V11_CHECK(runningNew && candidate == SELECTED, "marked valid while not unconfirmed");
        candidate = VALID;
        if (interrupt == "afterValid")
        {
            throw PowerCut();
        }
        return true;
    }
    void goBack() override
    {
        V11_CHECK(runningNew && candidate == SELECTED, "went back from an image that isn't unconfirmed");
        candidate = INVALID;
        runningNew = false;
        lastReset = "software";
        throw PowerCut();
    }
    bool otherSlotRejected(const NivaloPendingRecord &record) override
    {
        return !runningNew && candidate == INVALID && jobSha256 == record.sha256;
    }
    NivaloStoreRead readTrialReason(uint8_t *value) override
    {
        *value = reasonStored ? reason : (uint8_t)NIVALO_REASON_NONE;
        return reasonStored ? NIVALO_STORE_OK : NIVALO_STORE_MISSING;
    }
    bool writeTrialReason(uint8_t value) override
    {
        if (!storageOk)
        {
            return false;
        }
        reason = value;
        reasonStored = true;
        return true;
    }
    bool clearTrialReason() override
    {
        reasonStored = false;
        return true;
    }
    uint8_t lastResetReason() override
    {
        return lastReset == "watchdog" ? (uint8_t)NIVALO_REASON_WATCHDOG
               : lastReset == "panic" || lastReset == "power" || lastReset == "brownout" ? (uint8_t)NIVALO_REASON_RESET
                                                                                          : (uint8_t)NIVALO_REASON_UNKNOWN;
    }
};

std::string envelopeFor(const std::string &correlationId, const std::string &payloadText)
{
    return std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000ee\",") +
           "\"deviceId\":\"" + DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"correlationId\":\"" + correlationId +
           "\",\"payload\":" + payloadText + "}";
}

// The model of one case: the board, the program running on it, and the job.
struct Model
{
    Board board;
    std::unique_ptr<NivaloExecutor> executor;
    NivaloTrialGuard guard;
    NivaloOtaDevice ota;
    std::vector<NivaloFirmwareSigningKey> keys;
    std::vector<std::string> pems, keyIds;
    std::string productId, apiOrigin, commandId, payload;
    bool hasCheck = false;
    bool powered = true;
    bool poll = false;

    Model(JsonObjectConst execution, bool check) : hasCheck(check)
    {
        JsonObjectConst otaSpec = execution["ota"].as<JsonObjectConst>();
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
        ota.maxImageBytes = otaSpec["maxImageBytes"].as<uint32_t>();
        ota.apiOrigin = apiOrigin.c_str();
        for (JsonObjectConst testCase : execution["cases"].as<JsonArrayConst>())
            for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
                if (payload.empty() && std::strcmp(str(step["route"]), "ota") == 0 &&
                    std::strcmp(str(step["handler"]), "downloading") == 0)
                {
                    commandId = str(step["commandId"]);
                    payload = compact(step["payload"]);
                }
        V11_CHECK(!payload.empty(), "no signed OTA job in the v1.1 vectors");
        board.journal = nivaloFreshJournal(DeviceId);
        board.journalStored = true;
        boot(false);
    }

    // A program starts: the boot loader's view of the running image decides whether its trial runs, before
    // anything reads storage (section 11.5 step 2); then the executor reconciles (11.4 step 4), and after the
    // birth the journaled result goes out again.
    void boot(bool recordsUnreadable)
    {
        board.recordsUnreadable = recordsUnreadable;
        board.storageOk = true;
        board.interrupt.clear();
        powered = true;
        if (board.runningImageState() == NIVALO_IMAGE_UNCONFIRMED)
        {
            guard.begin(hasCheck);
        }
        else
        {
            guard.end();
        }
        executor.reset(new NivaloExecutor(board));
        NivaloImageIdentity running;
        std::strncpy(running.productId, productId.c_str(), 36U);
        running.securityVersion = board.runningNew ? 7U : 6U;
        ota.runningSecurityVersion = running.securityVersion;
        NivaloJournal journal = board.journal;
        try
        {
            executor->begin(DeviceId, board.journalStored && !recordsUnreadable ? &journal : NULL, &ota, running);
            executor->holdForTrial(guard.active() && !executor->onTrial());
            executor->republishResult();
        }
        catch (const PowerCut &)
        {
            stopped();
        }
    }

    void stopped()
    {
        powered = false;
        guard.end();
    }

    NivaloOperation operation()
    {
        const std::string envelope = envelopeFor(commandId, payload);
        const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + "/ota/" + commandId;
        NivaloTopics topics;
        topics.configure(DeviceId);
        NivaloOperation parsed;
        V11_CHECK(nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()),
                                      envelope.size(), &parsed) == NIVALO_DOWNLINK_IDENTIFIED,
                  "the signed OTA job not identified");
        return parsed;
    }

    void step(JsonObjectConst step, const std::map<std::string, std::string> &images)
    {
        board.acks.clear();
        poll = false;
        const std::string action = str(step["action"]);
        const int64_t atMs = (int64_t)std::llround(step["at"].as<double>() * 1000.0);
        if (action == "download")
        {
            V11_CHECK(images.count(str(step["image"])) == 1U, "unknown image " << str(step["image"]));
            board.image = images.at(str(step["image"]));
            try
            {
                executor->deliver(operation());
            }
            catch (const PowerCut &)
            {
                // The activation call, then the restart into whatever the boot loader selects (the next step).
                stopped();
            }
            return;
        }
        if (action == "activate")
        {
            // Without a power cut first, the boot loader starts the selected image, unconfirmed.
            if (std::strcmp(str(step["interrupt"]), "powerCut") != 0)
            {
                board.candidate = SELECTED;
                board.runningNew = true;
            }
            stopped();
            return;
        }
        if (action == "boot")
        {
            boot(std::strcmp(str(step["records"]), "unreadable") == 0);
            return;
        }
        if (action == "reset")
        {
            // A crash, a watchdog or a power cut: the boot loader rejects an unconfirmed image at the next boot.
            board.lastReset = str(step["cause"]);
            if (board.runningNew && board.candidate == SELECTED)
            {
                board.candidate = INVALID;
                board.runningNew = false;
            }
            stopped();
            return;
        }
        V11_CHECK(powered && guard.active(), action << " without a running trial");
        board.storageOk = step["storageOk"].isNull() || step["storageOk"].as<bool>();
        board.interrupt = str(step["interrupt"]);
        if (action == "connect")
        {
            guard.connected();
        }
        else if (action == "disconnect")
        {
            guard.disconnected();
        }
        else if (action == "welcome")
        {
            guard.welcomed();
        }
        else if (action == "check")
        {
            const bool yes = std::strcmp(str(step["result"]), "yes") == 0;
            guard.answer(step["asked"].as<uint32_t>(), yes ? NIVALO_TRIAL_GOOD : NIVALO_TRIAL_GO_BACK);
        }
        else if (action == "loop")
        {
            guard.loopSeen(atMs);
        }
        else
        {
            V11_CHECK(action == "tick", "unknown action " << action);
        }
        try
        {
            const NivaloTrialGuard::Outcome outcome = guard.service(*executor, atMs);
            poll = outcome == NivaloTrialGuard::CONFIRMED && guard.confirmedUpdate();
        }
        catch (const PowerCut &)
        {
            stopped();
        }
    }
};

// One ACK as it goes on the wire (the device's builder, which refuses what 10.5 doesn't allow), against the
// vector's.
void checkAck(const NivaloAck &ack, JsonObjectConst expected)
{
    char payload[NivaloAckPayloadCapacity];
    const size_t length = nivaloAckPayload(ack.seq, ack.result, NULL, -1, payload, sizeof(payload));
    V11_CHECK(length > 0U, "the ACK builder refused a result");
    StaticJsonDocument<512> wire;
    V11_CHECK(!deserializeJson(wire, payload, length), "ACK payload");
    for (JsonPairConst member : expected)
    {
        V11_CHECK(compact(wire[member.key().c_str()]) == compact(member.value()),
                  "ACK " << member.key().c_str() << ": " << payload);
    }
    for (JsonPairConst member : wire.as<JsonObjectConst>())
    {
        V11_CHECK(expected.containsKey(member.key().c_str()), "ACK has " << member.key().c_str() << ": " << payload);
    }
}

void checkResult(const NivaloResult &result, JsonVariantConst expected, const std::string &what)
{
    if (expected.isNull())
    {
        return;
    }
    const char *status = nivaloAckStatusName(result.status);
    V11_CHECK(status != NULL && std::strcmp(status, str(expected["status"])) == 0,
              what << " status " << (status == NULL ? "none" : status));
    const char *code = nivaloAckCodeName(result.code);
    V11_CHECK(expected["code"].isNull() ? code == NULL : code != NULL && std::strcmp(code, str(expected["code"])) == 0,
              what << " code " << (code == NULL ? "none" : code));
    const char *reason = nivaloReasonName(result.reason);
    V11_CHECK(expected["reason"].isNull() ? reason == NULL
                                          : reason != NULL && std::strcmp(reason, str(expected["reason"])) == 0,
              what << " reason " << (reason == NULL ? "none" : reason));
    V11_CHECK(result.confirmed == (!expected["confirmed"].isNull() && expected["confirmed"].as<bool>()),
              what << " confirmed");
}

void checkExpect(const Model &model, JsonObjectConst expect)
{
    const Board &board = model.board;
    if (!expect["acks"].isNull())
    {
        // The vectors start from the claim: its accepted ACK, and running for a redelivery, aren't in them.
        std::vector<NivaloAck> results;
        for (const NivaloAck &ack : board.acks)
        {
            if (ack.result.status != NIVALO_ACK_ACCEPTED && ack.result.status != NIVALO_ACK_RUNNING)
            {
                results.push_back(ack);
            }
        }
        JsonArrayConst acks = expect["acks"].as<JsonArrayConst>();
        V11_CHECK(results.size() == acks.size(), "acks: " << results.size() << " results, expected " << acks.size());
        for (size_t i = 0; i < results.size() && i < acks.size(); i++)
        {
            checkAck(results[i], acks[i].as<JsonObjectConst>());
        }
    }
    if (expect.containsKey("candidate"))
    {
        const char *name = candidateName(board.candidate);
        V11_CHECK(expect["candidate"].isNull() ? name == NULL
                                               : name != NULL && std::strcmp(name, str(expect["candidate"])) == 0,
                  "candidate " << (name == NULL ? "none" : name));
    }
    if (!expect["running"].isNull())
    {
        V11_CHECK(std::string(board.runningNew ? "new" : "old") == str(expect["running"]), "running");
    }
    if (!expect["onTrial"].isNull())
    {
        V11_CHECK((model.powered && model.guard.active()) == expect["onTrial"].as<bool>(), "onTrial");
    }
    if (expect.containsKey("birthTrial"))
    {
        const uint32_t seq = model.powered ? model.executor->trialSeq() : 0U;
        V11_CHECK(expect["birthTrial"].isNull() ? seq == 0U : seq == expect["birthTrial"].as<uint32_t>(),
                  "birth x.trial " << seq);
    }
    if (!expect["journal"].isNull())
    {
        JsonObjectConst journal = expect["journal"].as<JsonObjectConst>();
        V11_CHECK(board.journal.highWater == journal["highWater"].as<uint32_t>(), "journal highWater " << board.journal.highWater);
        const bool claimed = std::strcmp(str(journal["phase"]), "claimed") == 0;
        V11_CHECK(board.journal.phase == (claimed ? NIVALO_PHASE_CLAIMED : NIVALO_PHASE_DONE), "journal phase");
        if (!claimed)
        {
            checkResult(board.journal.result, journal["result"], "journal");
        }
    }
    if (!expect["floor"].isNull())
    {
        V11_CHECK(board.floor == expect["floor"].as<uint32_t>(), "floor " << board.floor);
    }
    if (!expect["pending"].isNull())
    {
        V11_CHECK(board.pendingStored == expect["pending"].as<bool>(), "pending record");
    }
    if (expect.containsKey("reason"))
    {
        const char *name = board.reasonStored ? nivaloReasonName(board.reason) : NULL;
        V11_CHECK(expect["reason"].isNull() ? name == NULL : name != NULL && std::strcmp(name, str(expect["reason"])) == 0,
                  "written reason " << (name == NULL ? "none" : name));
    }
    if (!expect["poll"].isNull())
    {
        V11_CHECK(model.poll == expect["poll"].as<bool>(), "poll");
    }
}
} // namespace

int main()
{
    std::unique_ptr<DynamicJsonDocument> execution = loadFixture("fixtures/v1.1/vectors/command-execution.json");
    std::unique_ptr<DynamicJsonDocument> trial = loadFixture("fixtures/v1.2/vectors/trial.json");
    JsonObjectConst root = trial->as<JsonObjectConst>();
    int checked = 0;

    // The images: the scanner reads whether each handles the trial from its bytes.
    std::map<std::string, std::string> images;
    for (JsonObjectConst image : root["images"].as<JsonArrayConst>())
    {
        context() = std::string("image ") + str(image["id"]);
        const std::string bytes = hexBytes(str(image["hex"]));
        images[str(image["id"])] = bytes;
        NivaloImageDescriptorScanner scanner;
        scanner.update(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
        V11_CHECK(scanner.handlesTrial() == image["handlesTrial"].as<bool>(), "handlesTrial");
        // Byte by byte, as a download arrives in pieces.
        NivaloImageDescriptorScanner pieces;
        for (char byte : bytes)
        {
            pieces.update(reinterpret_cast<const uint8_t *>(&byte), 1U);
        }
        V11_CHECK(pieces.handlesTrial() == image["handlesTrial"].as<bool>(), "handlesTrial byte by byte");
        checked++;
    }

    V11_CHECK(root["operation"]["commandSeq"].as<uint32_t>() == 43U && root["operation"]["floor"].as<uint32_t>() == 6U &&
                  root["operation"]["securityVersion"].as<uint32_t>() == 7U,
              "the vectors' operation is the signed job's");
    for (JsonObjectConst testCase : root["device"].as<JsonArrayConst>())
    {
        Model model(execution->as<JsonObjectConst>(), testCase["check"].as<bool>());
        size_t index = 0;
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            context() = std::string("device ") + str(testCase["id"]) + " step " + std::to_string(index++) + " " +
                        str(step["action"]);
            model.step(step, images);
            checkExpect(model, step["expect"].as<JsonObjectConst>());
        }
        checked++;
    }
    return finish("updates on trial", checked);
}
