// The device's uplink builders (specs/cloud-mqtt-v1.1.md sections 3-8, 10.5, 12). Inputs the
// gateway would reject must be refused here; every accepted message is written to
// NIVALO_UPLINK_SAMPLES, which tests/validate_v11_uplinks.py replays through the protocol's
// reference model (tests/protocol_v1_1.py validate_message).

#include "NivaloCatalog.h"
#include "NivaloJournal.h"
#include "NivaloOtaPolicy.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"
#include "v11_test_support.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
const int64_t SentAtMs = 1795521605000LL; // 2026-11-24T12:00:05.000Z
const char ReceivedAt[] = "2026-11-24T12:00:06Z";

struct Sample
{
    std::string topic;
    std::string payload;
};

std::vector<Sample> samples;
NivaloTopics topics;
uint32_t messageCounter = 0;

std::string nextMessageId()
{
    uint8_t random[16] = {0};
    const uint32_t counter = ++messageCounter;
    random[0] = 0x33;
    random[12] = (uint8_t)(counter >> 24);
    random[13] = (uint8_t)(counter >> 16);
    random[14] = (uint8_t)(counter >> 8);
    random[15] = (uint8_t)counter;
    char id[37];
    nivaloFormatUuidV4(random, id);
    return id;
}

bool emit(const char *topic, const char *payload, size_t length, const char *correlationId = NULL,
          const NivaloFirmwareInfo *firmware = NULL)
{
    char envelope[NivaloV11::MaxUplinkBytes + 64];
    const std::string messageId = nextMessageId();
    const size_t size = nivaloBuildEnvelope(DeviceId, messageId.c_str(), SentAtMs, correlationId, firmware, payload,
                                            length, envelope, sizeof(envelope));
    if (size == 0U)
    {
        return false;
    }
    V11_CHECK(size <= NivaloV11::MaxUplinkBytes, "envelope size " << size);
    samples.push_back(Sample{topic, std::string(envelope, size)});
    return true;
}

bool emitExtras(const char *topic, const char *payload, size_t length, const NivaloFirmwareInfo *firmware,
                const NivaloEnvelopeExtras &extras, size_t maxBytes, size_t *size = NULL)
{
    char envelope[NivaloV11::MaxUplinkBytes + 64];
    const std::string messageId = nextMessageId();
    const size_t built = nivaloBuildEnvelope(DeviceId, messageId.c_str(), SentAtMs, NULL, firmware, payload, length,
                                             envelope, sizeof(envelope), &extras, maxBytes);
    if (size != NULL) *size = built;
    if (built == 0U)
    {
        return false;
    }
    samples.push_back(Sample{topic, std::string(envelope, built)});
    return true;
}

// v1.2: the birth's x and the poll on x/up, through the reference model like every other uplink.
int v12Cases()
{
    int checked = 0;
    char payload[256];
    NivaloEpoch epoch;
    epoch.boot = 4294967295UL;
    epoch.connection = 4294967295UL;
    NivaloFirmwareInfo firmware;
    firmware.version = "0.3.0";
    firmware.hardware = "esp32s3";
    firmware.otaSlotBytes = 1966080U;
    firmware.chipTarget = "esp32s3";
    firmware.layoutId = "min4m-v1";
    firmware.firmwareProductId = "11111111-1111-4111-8111-111111111111";
    firmware.securityVersion = 7U;
    firmware.acceptsSessionStamp = true;

    context() = "v1.2 birth with every member this SDK sends";
    NivaloCrashRecord crash;
    std::memcpy(crash.id, "88888888-8888-4888-8888-888888888888", 37U);
    crash.boot = 4294967295UL;
    crash.cause = NIVALO_CRASH_WATCHDOG;
    std::memcpy(crash.image, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", 65U);
    std::memcpy(crash.task, "abcdefghijklmnop", 17U);
    crash.pcCount = NivaloCrashMaxPc;
    for (size_t i = 0U; i < NivaloCrashMaxPc; i++) crash.pc[i] = 0x40080000U + (uint32_t)i;
    crash.missed = 4294967295UL;
    NivaloBirthExtension x;
    x.features = NIVALO_FEATURE_SETTINGS | NIVALO_FEATURE_SLEEP | NIVALO_FEATURE_STORE | NIVALO_FEATURE_TRIAL;
    x.hasCmd = true;
    x.cmd = 4294967295UL;
    x.reset = "deep-sleep";
    x.sdk = "123456789012345678901234";
    x.commit = "cccccccccccccccccccccccccccccccccccccccc";
    x.image = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    x.flash = "octal";
    x.trial = 4294967295UL;
    x.crash = &crash;
    NivaloEnvelopeExtras extras;
    extras.x = &x;
    size_t length = nivaloBirthPayload(epoch, payload, sizeof(payload));
    size_t size = 0U;
    V11_CHECK(length > 0 && emitExtras(topics.availability(), payload, length, &firmware, extras,
                                       NivaloV11::MaxUplinkBytes, &size),
              "largest birth");
    // Far below 3072: the birth always fits, also with the longest version and hardware texts.
    V11_CHECK(size < 1536U, "largest birth takes " << size);
    checked++;

    context() = "v1.2 birth: image is the app description's 32 bytes as hex, the SHA-256 of the program's ELF";
    {
        // A real build (Hello, ESP32-S3, Arduino-ESP32 4.0.0): the app description's app_elf_sha256, at offset 144
        // of the description at byte 32 of firmware.bin, and sha256sum of the same build's firmware.elf.
        static const uint8_t AppElfSha256[32] = {0x74, 0xca, 0x18, 0x13, 0x63, 0x66, 0xc9, 0x5e, 0x81, 0x3a, 0xcc,
                                                 0x03, 0xab, 0xca, 0xc1, 0xd4, 0xc2, 0xfb, 0xe5, 0x32, 0xa4, 0x1f,
                                                 0x68, 0x83, 0xd1, 0x0a, 0xa9, 0xeb, 0x7c, 0x9f, 0x08, 0x29};
        static const char ElfSha256[] = "74ca18136366c95e813acc03abcac1d4c2fbe532a41f6883d10aa9eb7c9f0829";
        char image[65];
        nivaloHexEncode(AppElfSha256, sizeof(AppElfSha256), image);
        V11_CHECK(std::string(image) == ElfSha256, image);
        NivaloBirthExtension real;
        real.image = image;
        NivaloEnvelopeExtras withImage;
        withImage.x = &real;
        length = nivaloBirthPayload(epoch, payload, sizeof(payload));
        V11_CHECK(length > 0 && emitExtras(topics.availability(), payload, length, &firmware, withImage,
                                           NivaloV11::MaxUplinkBytes),
                  "birth with the real image");
        checked++;
    }

    context() = "v1.2 birth with nothing known but its features";
    NivaloBirthExtension none;
    extras.x = &none;
    NivaloEpoch small;
    small.boot = 8U;
    small.connection = 1U;
    length = nivaloBirthPayload(small, payload, sizeof(payload));
    V11_CHECK(length > 0 && emitExtras(topics.availability(), payload, length, &firmware, extras, NivaloV11::MaxUplinkBytes),
              "birth with x {features:[]}");
    checked++;

    context() = "v1.2 poll on x/up with its session";
    NivaloPoll poll;
    poll.q = 4294967295UL;
    length = nivaloPollPayload(poll, payload, sizeof(payload));
    NivaloEnvelopeExtras conversation;
    conversation.session = &epoch;
    V11_CHECK(length > 0 && emitExtras(topics.xUp(), payload, length, NULL, conversation, NivaloV11::MaxXUpBytes), "poll");
    poll.q = 1U;
    length = nivaloPollPayload(poll, payload, sizeof(payload));
    conversation.session = &small;
    V11_CHECK(length > 0 && emitExtras(topics.xUp(), payload, length, NULL, conversation, NivaloV11::MaxXUpBytes), "poll 1");
    checked++;

    context() = "v1.2 placement: x only on a birth, a session never on one";
    char envelope[NivaloV11::MaxUplinkBytes + 64];
    extras.x = &x;
    extras.session = NULL;
    V11_CHECK(nivaloBuildEnvelope(DeviceId, "33333333-3333-4333-8333-333333333336", SentAtMs, NULL, NULL, payload, length,
                                  envelope, sizeof(envelope), &extras) == 0U,
              "x without the birth's firmware");
    extras.session = &small;
    V11_CHECK(nivaloBuildEnvelope(DeviceId, "33333333-3333-4333-8333-333333333336", SentAtMs, NULL, &firmware, payload,
                                  length, envelope, sizeof(envelope), &extras) == 0U,
              "a session on a birth");
    NivaloCrashRecord unnamed = crash;
    unnamed.id[0] = '\0';
    x.crash = &unnamed;
    extras.session = NULL;
    V11_CHECK(nivaloBuildEnvelope(DeviceId, "33333333-3333-4333-8333-333333333336", SentAtMs, NULL, &firmware, payload,
                                  length, envelope, sizeof(envelope), &extras) == 0U,
              "a crash without its id");
    checked++;
    return checked;
}

int availabilityCases()
{
    int checked = 0;
    char payload[512];
    NivaloEpoch epoch;
    epoch.boot = 41U;
    epoch.connection = 3U;
    NivaloFirmwareInfo firmware;
    firmware.version = "0.3.0";
    firmware.hardware = "esp32-standalone";

    context() = "birth";
    size_t length = nivaloBirthPayload(epoch, payload, sizeof(payload));
    V11_CHECK(length > 0 && emit(topics.availability(), payload, length, NULL, &firmware), "birth");
    checked++;

    context() = "heartbeat";
    NivaloHealth health;
    health.uptimeS = 610U;
    health.heapFreeB = 91040U;
    health.heapTotalB = 231424U;
    health.hasRssi = true;
    health.wifiRssiDbm = -67;
    length = nivaloHeartbeatPayload(epoch, 1U, health, payload, sizeof(payload));
    V11_CHECK(length > 0 && emit(topics.availability(), payload, length), "heartbeat");
    health.hasRssi = false;
    health.droppedBatches = 2U;
    length = nivaloHeartbeatPayload(epoch, 4294967294UL, health, payload, sizeof(payload));
    V11_CHECK(length > 0 && emit(topics.availability(), payload, length), "heartbeat without RSSI, last seq");
    checked += 2;

    context() = "heartbeat rejections";
    health.heapFreeB = health.heapTotalB + 1U;
    V11_CHECK(nivaloHeartbeatPayload(epoch, 2U, health, payload, sizeof(payload)) == 0U, "heap rule");
    health.heapFreeB = 1U;
    health.hasRssi = true;
    health.wifiRssiDbm = -128;
    V11_CHECK(nivaloHeartbeatPayload(epoch, 2U, health, payload, sizeof(payload)) == 0U, "rssi range");
    health.wifiRssiDbm = -1;
    V11_CHECK(nivaloHeartbeatPayload(epoch, 0U, health, payload, sizeof(payload)) == 0U, "seq 0 is the birth");
    NivaloEpoch none;
    V11_CHECK(nivaloBirthPayload(none, payload, sizeof(payload)) == 0U, "epoch zero");
    checked += 4;

    context() = "end";
    length = nivaloEndPayload(epoch, false, payload, sizeof(payload));
    V11_CHECK(length > 0 && emit(topics.availability(), payload, length), "will");
    length = nivaloEndPayload(epoch, true, payload, sizeof(payload));
    V11_CHECK(length > 0 && emit(topics.availability(), payload, length), "shutdown");
    checked += 2;

    // nivalo-protocol#12: the birth reports the inactive OTA slot, last in firmware; without one it
    // is byte for byte the birth from before the field.
    context() = "birth reporting its OTA slot";
    char without[NivaloV11::MaxUplinkBytes + 1U];
    char with[NivaloV11::MaxUplinkBytes + 1U];
    const char *const messageId = "33333333-3333-4333-8333-333333333335";
    length = nivaloBirthPayload(epoch, payload, sizeof(payload));
    const size_t plain = nivaloBuildEnvelope(DeviceId, messageId, SentAtMs, NULL, &firmware, payload, length, without, sizeof(without));
    NivaloFirmwareInfo slotted = firmware;
    slotted.otaSlotBytes = 1966080U;
    const size_t reported = nivaloBuildEnvelope(DeviceId, messageId, SentAtMs, NULL, &slotted, payload, length, with, sizeof(with));
    V11_CHECK(plain > 0U && reported > 0U, "births built");
    const std::string before(without, plain), after(with, reported);
    const std::string targets = "\"targets\":[\"esp32\"]}";
    // The bytes main (before nivalo-protocol#12) sends for this birth, fixed: without a slot, the
    // birth is unchanged.
    static const char PreChange[] =
        "{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-333333333335\","
        "\"deviceId\":\"22222222-2222-4222-8222-222222222222\",\"sentAt\":\"2026-11-24T12:00:05.000Z\","
        "\"firmware\":{\"version\":\"0.3.0\",\"hardware\":\"esp32-standalone\",\"targets\":[\"esp32\"]},"
        "\"payload\":{\"kind\":\"birth\",\"status\":\"online\",\"boot\":41,\"connection\":3,\"seq\":0}}";
    V11_CHECK(before == PreChange, "a birth without a slot isn't main's bytes: " << before);
    V11_CHECK(before.find("otaSlotBytes") == std::string::npos && before.find(targets) != std::string::npos,
              "a birth without a slot names none");
    V11_CHECK(after == std::string(before).replace(before.find(targets), targets.size(), "\"targets\":[\"esp32\"],\"otaSlotBytes\":1966080}"),
              "the slot is the only difference, last in firmware: " << after);
    V11_CHECK(emit(topics.availability(), payload, length, NULL, &slotted), "birth with the slot, for the reference model");
    checked += 4;

    // nivalo-protocol#14: the chip target, the measured layout, and the running image's product and
    // security version, after the slot and each only when known. The reference model replays the birth
    // against the protocol's schema: a birth the gateway refuses would keep the device offline.
    context() = "birth reporting chip, layout and image";
    NivaloFirmwareInfo described = slotted;
    described.chipTarget = "esp32s3";
    described.layoutId = "min4m-v1";
    described.firmwareProductId = "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c";
    described.securityVersion = 7U;
    char full[NivaloV11::MaxUplinkBytes + 1U];
    const size_t fullLength =
        nivaloBuildEnvelope(DeviceId, messageId, SentAtMs, NULL, &described, payload, length, full, sizeof(full));
    const std::string withChip(full, fullLength);
    V11_CHECK(fullLength > 0U &&
                  withChip == std::string(after).replace(after.find("\"otaSlotBytes\":1966080}"), 23U,
                                                         "\"otaSlotBytes\":1966080,\"chipTarget\":\"esp32s3\",\"layoutId\":"
                                                         "\"min4m-v1\",\"firmwareProductId\":\"0b6f3c1e-8f0a-4d2b-9c3e-"
                                                         "5a7d1f2e4b6c\",\"securityVersion\":7}"),
              "the four fields aren't the only difference, after the slot: " << withChip);
    V11_CHECK(emit(topics.availability(), payload, length, NULL, &described), "birth with chip, layout and image");
    NivaloFirmwareInfo chipOnly = firmware;
    chipOnly.chipTarget = "esp32";
    V11_CHECK(emit(topics.availability(), payload, length, NULL, &chipOnly), "birth with a chip and nothing else");
    checked += 3;

    context() = "birth asking for session stamps";
    // nivalo-protocol#7: one member, last, and only when set; the reference model checks the bytes.
    NivaloFirmwareInfo stamping = described;
    stamping.acceptsSessionStamp = true;
    const size_t stampingLength =
        nivaloBuildEnvelope(DeviceId, messageId, SentAtMs, NULL, &stamping, payload, length, full, sizeof(full));
    const std::string withStamps(full, stampingLength);
    V11_CHECK(stampingLength > 0U &&
                  withStamps == std::string(withChip).replace(withChip.find("\"securityVersion\":7}"), 20U,
                                                              "\"securityVersion\":7,\"acceptsSessionStamp\":true}"),
              "acceptsSessionStamp isn't the only difference: " << withStamps);
    V11_CHECK(emit(topics.availability(), payload, length, NULL, &stamping), "birth asking for session stamps");
    NivaloFirmwareInfo stampingOnly = firmware;
    stampingOnly.acceptsSessionStamp = true;
    V11_CHECK(emit(topics.availability(), payload, length, NULL, &stampingOnly), "birth asking for stamps and nothing else");
    checked += 3;

    context() = "chip, layout and image refused";
    const struct
    {
        const char *chip, *layout, *product;
        uint32_t version;
        const char *what;
    } refused[] = {
        {NULL, "min4m-v1", NULL, 0U, "a layout without a chip"},
        {"esp32c6", NULL, NULL, 0U, "a chip outside the four"},
        {"ESP32S3", NULL, NULL, 0U, "a chip in upper case"},
        {"esp32s3", "Min4m-v1", NULL, 0U, "a layout in upper case"},
        {"esp32s3", "min4m-", NULL, 0U, "a layout ending in a hyphen"},
        {"esp32s3", "", NULL, 0U, "an empty layout"},
        {"esp32s3", "a234567890123456789012345678901yz", NULL, 0U, "a 33-byte layout"},
        {NULL, NULL, "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c", 0U, "a product without a security version"},
        {NULL, NULL, NULL, 7U, "a security version without a product"},
        {NULL, NULL, "0B6F3C1E-8F0A-4D2B-9C3E-5A7D1F2E4B6C", 7U, "a product in upper case"},
        {NULL, NULL, "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c", 2147483648UL, "a security version above the range"},
    };
    for (const auto &item : refused)
    {
        NivaloFirmwareInfo bad = firmware;
        bad.chipTarget = item.chip;
        bad.layoutId = item.layout;
        bad.firmwareProductId = item.product;
        bad.securityVersion = item.version;
        V11_CHECK(!nivaloValidFirmwareInfo(bad) &&
                      nivaloBuildEnvelope(DeviceId, messageId, SentAtMs, NULL, &bad, payload, length, full, sizeof(full)) == 0U,
                  "built a birth with " << item.what);
        checked++;
    }

    context() = "reportable OTA slot";
    // The Feather's and C3's r1 and r2 app slots, the S3 kit's, and the bounds; an odd partition
    // table is left out rather than make the birth invalid.
    V11_CHECK(nivaloReportableOtaSlot(0x140000U) == 0x140000U, "r1 (1,280 KiB)");
    V11_CHECK(nivaloReportableOtaSlot(0x1E0000U) == 0x1E0000U, "r2 (1,920 KiB)");
    V11_CHECK(nivaloReportableOtaSlot(0x330000U) == 0x330000U, "S3 DevKitC (3,264 KiB)");
    V11_CHECK(nivaloReportableOtaSlot(65536U) == 65536U && nivaloReportableOtaSlot(16777216U) == 16777216U, "bounds");
    V11_CHECK(nivaloReportableOtaSlot(0U) == 0U, "no OTA partition");
    V11_CHECK(nivaloReportableOtaSlot(61440U) == 0U, "below 64 KiB");
    V11_CHECK(nivaloReportableOtaSlot(16781312U) == 0U, "above 16 MiB");
    V11_CHECK(nivaloReportableOtaSlot(0x140000U + 512U) == 0U, "not whole 4 KiB sectors");
    slotted.otaSlotBytes = 0x140000U + 512U;
    V11_CHECK(!nivaloValidFirmwareInfo(slotted), "a slot the protocol doesn't take makes the identity invalid");
    checked += 9;

    context() = "firmware identity";
    NivaloFirmwareInfo bad;
    bad.version = " 0.3.0";
    bad.hardware = "esp32";
    V11_CHECK(!nivaloValidFirmwareInfo(bad), "leading space");
    const std::string tooLong(65, 'v');
    bad.version = tooLong.c_str();
    V11_CHECK(!nivaloValidFirmwareInfo(bad), "65 bytes");
    checked += 2;
    return checked;
}

int ackCases()
{
    int checked = 0;
    struct Combination
    {
        NivaloAckStatus status;
        NivaloAckCode code;
        const char *message;
        int progress;
    };
    const Combination Valid[] = {
        {NIVALO_ACK_ACCEPTED, NIVALO_CODE_NONE, NULL, -1},
        {NIVALO_ACK_RUNNING, NIVALO_CODE_NONE, "Downloading firmware", 45},
        {NIVALO_ACK_RUNNING, NIVALO_CODE_NONE, NULL, -1},
        {NIVALO_ACK_SUCCEEDED, NIVALO_CODE_NONE, "done", -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_EXPIRED, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_CLOCK_UNSYNCED, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_INVALID_COMMAND, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_NOT_ALLOWED, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_ID_CONFLICT, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_STORAGE_ERROR, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_OTA_REJECTED, NULL, -1},
        {NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED, NULL, -1},
        {NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN, NULL, -1},
        {NIVALO_ACK_INDETERMINATE, NIVALO_CODE_REPLAY_SUPPRESSED, NULL, -1},
    };
    const char *ids[2] = {"44444444-4444-4444-8444-44440000002a", "55555555-5555-4555-8555-55550000002a"};
    for (int route = 0; route < 2; route++)
    {
        char topic[160];
        topics.ack(route == 0 ? NIVALO_OPERATION_COMMAND : NIVALO_OPERATION_OTA, ids[route], topic, sizeof(topic));
        for (const Combination &combination : Valid)
        {
            context() = std::string("ack ") + nivaloAckStatusName(combination.status) + " " +
                        (nivaloAckCodeName(combination.code) ? nivaloAckCodeName(combination.code) : "");
            char payload[256];
            const size_t length = nivaloAckPayload(42U, nivaloResult(combination.status, combination.code),
                                                   combination.message, combination.progress, payload, sizeof(payload));
            V11_CHECK(length > 0 && emit(topic, payload, length, ids[route]), "valid ACK");
            checked++;
        }
    }
    context() = "ack rejections";
    char payload[256];
    V11_CHECK(nivaloAckPayload(42U, nivaloResult(NIVALO_ACK_FAILED), NULL, -1, payload, sizeof(payload)) == 0U, "failed needs a code");
    V11_CHECK(nivaloAckPayload(42U, nivaloResult(NIVALO_ACK_SUCCEEDED, NIVALO_CODE_EXPIRED), NULL, -1, payload, sizeof(payload)) == 0U,
              "succeeded has no code");
    V11_CHECK(nivaloAckPayload(42U, nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_EXECUTION_UNKNOWN), NULL, -1, payload, sizeof(payload)) == 0U,
              "failed with an uncertainty code");
    V11_CHECK(nivaloAckPayload(42U, nivaloResult(NIVALO_ACK_SUCCEEDED), NULL, 10, payload, sizeof(payload)) == 0U,
              "progress only on running");
    V11_CHECK(nivaloAckPayload(42U, nivaloResult(NIVALO_ACK_SUCCEEDED), "done ", -1, payload, sizeof(payload)) == 0U,
              "message text rules");
    V11_CHECK(nivaloAckPayload(42U, nivaloResult(NIVALO_ACK_SUCCEEDED), std::string(96, 'm').c_str(), -1, payload, sizeof(payload)) == 0U,
              "message of 96 bytes");
    checked += 6;

    context() = "ack with the largest handler message, in the device's buffers";
    {
        // The largest sequence; the operation ID ends in it (section 10.1).
        const char *id = "44444444-4444-4444-8444-4444ffffffff";
        char topic[160];
        topics.ack(NIVALO_OPERATION_COMMAND, id, topic, sizeof(topic));
        // Every byte escapes to two.
        const std::string message(NivaloV11::MaxAckMessageBytes, '"');
        char devicePayload[NivaloAckPayloadCapacity];
        const size_t length =
            nivaloAckPayload(4294967295U, nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN),
                             message.c_str(), -1, devicePayload, sizeof(devicePayload));
        V11_CHECK(length > 0U, "the largest message does not fit the device's payload buffer");
        char envelope[NivaloAckEnvelopeCapacity];
        V11_CHECK(nivaloBuildEnvelope(DeviceId, nextMessageId().c_str(), SentAtMs, id, NULL, devicePayload, length,
                                      envelope, sizeof(envelope)) > 0U,
                  "the largest message does not fit the device's envelope buffer");
        V11_CHECK(emit(topic, devicePayload, length, id), "valid ACK");
        checked++;
    }
    return checked;
}

bool publishBatch(NivaloTelemetryBatch &batch)
{
    size_t length = 0;
    const char *payload = batch.payload(&length);
    const bool published = payload != NULL && emit(topics.telemetry(), payload, length);
    batch.reset();
    return published;
}

int telemetryCases()
{
    int checked = 0;
    NivaloTelemetryBatch batch;
    const int64_t base = SentAtMs - 60000;

    context() = "single reading";
    V11_CHECK(batch.beginSample(base) && batch.addValue("temp", 21.125, "C") && publishBatch(batch), "single");
    checked++;

    context() = "raw values are preserved";
    V11_CHECK(batch.beginSample(base) && batch.addRaw("door", " open ", NULL) && batch.addRaw("note", "", NULL) &&
                  batch.addRaw("label", "line\nbreak \"quoted\"", "text") && publishBatch(batch),
              "raw");
    checked++;

    context() = "24 readings in 8 samples";
    bool ok = true;
    for (int sample = 0; sample < 8; sample++)
    {
        ok = ok && batch.beginSample(base + sample * 1000);
        for (int metric = 0; metric < 3; metric++)
        {
            ok = ok && batch.addValue(("m" + std::to_string(metric)).c_str(), sample * 10 + metric, "u");
        }
    }
    V11_CHECK(ok && batch.readings() == 24U, "full batch");
    V11_CHECK(!batch.addValue("extra", 1, NULL), "25th reading");
    V11_CHECK(!batch.beginSample(base + 9000), "9th sample");
    V11_CHECK(publishBatch(batch), "publish full batch");
    checked += 4;

    context() = "sample rules";
    V11_CHECK(batch.beginSample(base) && batch.addValue("temp", 1, "C"), "first");
    V11_CHECK(!batch.addValue("temp", 2, "C"), "duplicate name in a sample");
    V11_CHECK(!batch.addValue("TEMP", 2, "C"), "case twin in a sample");
    V11_CHECK(!batch.beginSample(base), "sample times strictly increase");
    V11_CHECK(batch.beginSample(base + 1) && batch.addValue("temp", 2, "C"), "a name may repeat in a later sample");
    V11_CHECK(batch.beginSample(base + 2) && batch.beginSample(base + 3) && batch.addValue("temp", 3, "C"),
              "an empty sample moves to the next time");
    V11_CHECK(batch.beginSample(base + 4) && publishBatch(batch), "a trailing empty sample is dropped");
    V11_CHECK(!batch.addValue("temp", 1, "C"), "a metric needs an open sample");
    checked += 8;

    context() = "exact decimals";
    const double values[] = {-0.000001, 4294967295.999999, -4294967295.999999, 0.1f, 1e-7, -0.0, 123456.5};
    V11_CHECK(batch.beginSample(base), "sample");
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++)
    {
        V11_CHECK(batch.addValue(("v" + std::to_string(i)).c_str(), values[i], NULL), "value " << values[i]);
    }
    V11_CHECK(publishBatch(batch), "publish decimals");
    char text[32];
    V11_CHECK(nivaloFormatDecimal(0.1f, text, sizeof(text)) && std::string(text) == "0.1", text);
    V11_CHECK(nivaloFormatDecimal(-0.0, text, sizeof(text)) && std::string(text) == "0", text);
    V11_CHECK(nivaloFormatDecimal(21.125, text, sizeof(text)) && std::string(text) == "21.125", text);
    V11_CHECK(batch.beginSample(base), "sample");
    V11_CHECK(!batch.addValue("big", 4294967296.0, NULL), "out of range");
    V11_CHECK(!batch.addValue("nan", std::numeric_limits<double>::quiet_NaN(), NULL), "NaN");
    V11_CHECK(!batch.addValue("inf", std::numeric_limits<double>::infinity(), NULL), "infinity");
    V11_CHECK(!batch.addValue("9name", 1, NULL), "name pattern");
    V11_CHECK(!batch.addValue("ok", 1, " C"), "unit text rules");
    V11_CHECK(!batch.addRaw("raw", std::string(513, 'r').c_str(), NULL), "raw longer than 512 bytes");
    V11_CHECK(!batch.addRaw("raw", "\xC3\x28", NULL), "raw must be UTF-8");
    batch.reset();
    checked += 15;

    context() = "size limit";
    const std::string unit(32, 'u');
    const std::string raw(512, 'r');
    unsigned accepted = 0;
    V11_CHECK(batch.beginSample(base), "sample");
    for (int i = 0; i < 24; i++)
    {
        std::string name = std::string(60, 'n') + std::to_string(1000 + i);
        if (batch.addRaw(name.c_str(), raw.c_str(), unit.c_str()))
        {
            accepted++;
        }
    }
    V11_CHECK(accepted >= 3U && accepted < 24U, "accepted " << accepted);
    V11_CHECK(publishBatch(batch), "the largest batch still fits its envelope");
    checked += 3;
    return checked;
}

int eventCases()
{
    int checked = 0;
    char payload[NivaloV11::MaxUplinkBytes];
    struct Data
    {
        const char *json;
        bool valid;
    };
    const Data Cases[] = {
        {"{\"zone\":1,\"open\":true}", true},
        {"[1,2,{\"a\":null}]", true},
        {"\"text\"", true},
        {"null", true},
        {"-1.5e3", true},
        {"[[[[[[1]]]]]]", true},
        {"[[[[[[[1]]]]]]]", false},
        {"{\"a\":1,\"a\":2}", false},
        {"{a:1}", false},
        {"{\"a\":\"\\u0000\"}", false},
        {"NaN", false},
    };
    for (const Data &data : Cases)
    {
        context() = std::string("event data ") + data.json;
        const size_t length = nivaloEventPayload("door.opened", "info", data.json, NULL, payload, sizeof(payload));
        V11_CHECK((length > 0) == data.valid, "length " << length);
        if (length > 0)
        {
            V11_CHECK(emit(topics.events(), payload, length), "event envelope");
        }
        checked++;
    }
    context() = "event raw and severities";
    const char *severities[] = {"debug", "info", "warning", "error", "critical"};
    for (const char *severity : severities)
    {
        const size_t length = nivaloEventPayload("alarm", severity, NULL, "raw text", payload, sizeof(payload));
        V11_CHECK(length > 0 && emit(topics.events(), payload, length), severity);
        checked++;
    }
    size_t length = nivaloEventPayload("boot", "info", NULL, NULL, payload, sizeof(payload));
    V11_CHECK(length > 0 && emit(topics.events(), payload, length), "no data");
    V11_CHECK(nivaloEventPayload("state.door", "info", NULL, NULL, payload, sizeof(payload)) == 0U, "state. prefix");
    V11_CHECK(nivaloEventPayload("STATE.door", "info", NULL, NULL, payload, sizeof(payload)) == 0U, "STATE. prefix");
    V11_CHECK(nivaloEventPayload("door", "notice", NULL, NULL, payload, sizeof(payload)) == 0U, "severity");
    V11_CHECK(nivaloEventPayload("door", "info", "1", "raw", payload, sizeof(payload)) == 0U, "data and raw");
    V11_CHECK(nivaloEventPayload("door", "info", NULL, std::string(1025, 'r').c_str(), payload, sizeof(payload)) == 0U,
              "raw longer than 1024 bytes");
    checked += 6;

    context() = "state";
    const char *values[] = {"null", "{\"mode\":\"auto\"}", "21.5", "\"on\""};
    for (const char *value : values)
    {
        length = nivaloStatePayload("mode", value, payload, sizeof(payload));
        V11_CHECK(length > 0 && emit(topics.state(), payload, length), value);
        checked++;
    }
    V11_CHECK(nivaloStatePayload("mode", "{\"a\":1,\"a\":1}", payload, sizeof(payload)) == 0U, "duplicate member");
    checked++;
    return checked;
}

class Registered : public NivaloCatalogSource
{
public:
    size_t capabilityCount() const override { return 3U; }
    NivaloCapabilityKind capabilityKind(size_t index) const override
    {
        return index == 2U ? NIVALO_KIND_FUNCTION : NIVALO_KIND_VARIABLE;
    }
    const char *capabilityName(size_t index) const override
    {
        static const char *const Names[] = {"ledState", "temp", "setLed"};
        return Names[index];
    }
    void writeDefinition(size_t index, NivaloJsonWriter &writer) const override
    {
        writer.beginObject();
        if (index < 2U)
        {
            writer.key("dataType");
            writer.string(index == 0U ? "boolean" : "number");
            if (index == 1U)
            {
                writer.key("unit");
                writer.string("C");
            }
            writer.key("historyEnabled");
            writer.boolean(true);
        }
        else
        {
            writer.key("displayName");
            writer.string("Set LED");
            writer.key("argumentExample");
            writer.string("{\"state\":true}");
            writer.key("returnType");
            writer.string("void");
            writer.key("timeoutSeconds");
            writer.uint(30U);
            writer.key("dangerLevel");
            writer.string("operational");
        }
        writer.key("sortOrder");
        writer.uint(index);
        writer.endObject();
    }
};

class Publisher : public NivaloCatalogSink
{
public:
    int packets = 0;
    bool emitPacket(const char *payload, size_t length) override
    {
        packets++;
        return emit(topics.definitions(), payload, length);
    }
};

int definitionCases()
{
    context() = "definitions";
    Registered source;
    NivaloCatalogState state;
    V11_CHECK(nivaloPlanCatalog(source, NULL, &state) == NIVALO_CATALOG_CHANGED, "plan");
    Publisher publisher;
    V11_CHECK(nivaloRefreshCatalog(source, state, NivaloTelemetryBatch::PayloadCapacity, publisher) &&
                  publisher.packets == 1,
              "refresh");
    return 1;
}

void writeSamples()
{
    const char *path = std::getenv("NIVALO_UPLINK_SAMPLES");
    if (path == NULL)
    {
        return;
    }
    DynamicJsonDocument document(samples.size() * 4096U + 4096U);
    JsonArray array = document.to<JsonArray>();
    for (const Sample &sample : samples)
    {
        JsonObject entry = array.createNestedObject();
        entry["topic"] = sample.topic.c_str();
        entry["payload"] = sample.payload.c_str();
        entry["receivedAt"] = ReceivedAt;
    }
    std::FILE *file = std::fopen(path, "wb");
    if (file == NULL)
    {
        V11_CHECK(false, "cannot write " << path);
        return;
    }
    std::string text;
    serializeJson(document, text);
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
    std::printf("wrote %u uplink samples to %s\n", (unsigned)samples.size(), path);
}
} // namespace

int main()
{
    topics.configure(DeviceId);
    int checked = availabilityCases();
    checked += ackCases();
    checked += telemetryCases();
    checked += eventCases();
    checked += definitionCases();
    checked += v12Cases();
    writeSamples();
    return finish("uplink builders", checked);
}
