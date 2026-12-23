#ifndef NIVALO_OTA_POLICY_H
#define NIVALO_OTA_POLICY_H

// OTA decisions of specs/cloud-mqtt-v1.1.md section 11: manifest format 2 signature, device
// prechecks, image identity and boot reconciliation. Arduino-free; uses the core's Mbed TLS 4.1.1
// (TF-PSA-Crypto 1.1.1) on the device and the same release on the host.

#include <stddef.h>
#include <stdint.h>

#include "NivaloDownlink.h"

// NivaloFirmwareSigningKey, and the SDK's own keys.
#include "NivaloFirmwareTrust.h"

// The device side of the precheck (section 11.3).
struct NivaloOtaDevice
{
    const NivaloFirmwareSigningKey *keys = NULL;
    size_t keyCount = 0U;
    // The product ID compiled into the running image; empty disables OTA.
    const char *productId = "";
    uint32_t runningSecurityVersion = 0U;
    uint32_t committedFloor = 0U;
    // false: a committed floor record exists but could not be read. No security version can then be
    // shown to exceed the floor, so every OTA job is rejected; the record is left for recovery.
    bool floorReadable = true;
    // Size of the inactive application slot.
    uint32_t maxImageBytes = 0U;
    // https://host[:port]; OTA downloads must come from this origin.
    const char *apiOrigin = NULL;
    // A staging or production build's own API origin (nivaloBuildApiOrigin()), NULL in a developer
    // build. The download URL is not covered by the manifest signature, so a release image takes a
    // download only from its environment (the same host and port; job URLs are lowercase already,
    // the receiver refuses any other).
    const char *environmentOrigin = NULL;
};

enum NivaloOtaPrecheck
{
    NIVALO_OTA_PRECHECK_OK = 0,
    NIVALO_OTA_PRECHECK_KEY,
    NIVALO_OTA_PRECHECK_SIGNATURE,
    NIVALO_OTA_PRECHECK_PRODUCT,
    NIVALO_OTA_PRECHECK_SECURITY_VERSION,
    NIVALO_OTA_PRECHECK_SIZE,
    NIVALO_OTA_PRECHECK_ORIGIN,
    // The download is not on the build environment's origin (NivaloOtaDevice::environmentOrigin).
    NIVALO_OTA_PRECHECK_ENVIRONMENT,
    // Not the job's: the board's boot record doesn't name the running slot, so a failed update couldn't go back
    // (NivaloExecutorPlatform::bootRecordNamesRunning()). The executor checks it after the others.
    NIVALO_OTA_PRECHECK_BOOT_RECORD
};

// Prechecks in the spec's order, then the build environment's origin, before any download.
NivaloOtaPrecheck nivaloOtaPrecheck(const NivaloOtaDevice &device, const NivaloOperation &operation);

// The slot an update can be written to (NivaloOtaDevice::maxImageBytes): the next update partition's
// size, or 0 when there is none or it is the partition the image runs from (a layout with one app
// slot), which esp_ota_begin() refuses (ESP_ERR_OTA_PARTITION_CONFLICT). With 0 the precheck refuses
// every image and the birth reports no slot (#90).
uint32_t nivaloWritableOtaSlot(bool hasNextPartition, bool nextIsRunning, uint32_t nextPartitionBytes);

// NIVALO-FIRMWARE-SIGNATURE-V2\n{target}\n{productId}\n{securityVersion}\n{sizeBytes}\n{sha256}\n
// Returns the length written, or 0 if the manifest is not canonical or the buffer is too small.
size_t nivaloCanonicalManifest(const NivaloOtaManifest &manifest, char *output, size_t capacity);

// ECDSA P-256/SHA-256 over exactly length bytes with a PEM public key; signature is Base64 DER.
bool nivaloVerifySignature(const char *publicKeyPem, const uint8_t *message, size_t length,
                           const char *signatureBase64);

// Canonical standard padded Base64. Returns false for any non-canonical input.
bool nivaloBase64Decode(const char *text, uint8_t *output, size_t capacity, size_t *length);

// signature-encoding rule (section 4.3): canonical Base64 of strict DER SEQUENCE { r, s } with
// minimal positive INTEGERs and 1 <= r, s < n (P-256 order).
bool nivaloStrictDerSignature(const char *base64);

struct NivaloOrigin
{
    char host[254] = {0};
    uint16_t port = 443U;
};

// Origin of an absolute HTTPS URL (lowercase host, optional port 1-65535). requirePath demands
// the "/path" part of a download URL; a configured origin may omit it.
bool nivaloParseHttpsOrigin(const char *url, bool requirePath, NivaloOrigin *origin);

// --- Image identity ----------------------------------------------------------------------------

// Every image embeds one descriptor with its product ID and security version. The downloaded
// image is scanned for it; the running image's own copy is nivaloRunningImageIdentity().
static const size_t NivaloImageDescriptorBytes = 64U;

struct NivaloImageIdentity
{
    char productId[37] = {0};
    uint32_t securityVersion = 0U;
};

// Identity of the running image (NIVALO_PRODUCT_ID and NIVALO_SECURITY_VERSION at build time).
const NivaloImageIdentity &nivaloRunningImageIdentity();
// The raw descriptor of the running image, for tests.
const uint8_t *nivaloRunningImageDescriptorBytes();

// Streaming search for valid descriptors in image bytes.
// Extension 1 after an image's descriptor (src/NivaloBuildIdentity.h), as an update is judged.
enum NivaloDescriptorExtension
{
    // The bytes after the descriptor aren't the extension's magic, or there are none: an image of an
    // SDK before it.
    NIVALO_EXTENSION_ABSENT,
    // A valid extension 1: every field one v1 defines, and a board profile field that is none, a chip
    // target or a kit this SDK knows; that field is read.
    NIVALO_EXTENSION_VALID,
    // Its magic (or the start of it), but a wrong check, another version, a field value v1 doesn't
    // define, a board profile this SDK doesn't know, or cut off by the end of the image; also no single
    // valid descriptor. Such an image is refused, never taken for an older one.
    NIVALO_EXTENSION_INVALID
};

class NivaloImageDescriptorScanner
{
public:
    NivaloImageDescriptorScanner();
    void reset();
    void update(const uint8_t *data, size_t length);
    // Exactly one valid descriptor was found and the magic occurs exactly once, at any byte
    // offset (overlapping occurrences included).
    bool identity(NivaloImageIdentity *identity) const;
    // The one descriptor's extension 1, once the whole image was scanned; profile is its board profile
    // field when it is valid (a board profile, a chip-target recipe's chip target, or empty), else
    // empty. An image that ends less than 48 bytes after its descriptor is judged on the bytes it has.
    NivaloDescriptorExtension extension(char (&profile)[33]) const;
    // extension() is NIVALO_EXTENSION_VALID; profile is its board profile field.
    bool boardProfile(char (&profile)[33]) const;
    // v1.2 (section 11.4): a valid extension 1 is followed by the trailer, whose features say the image
    // handles updates on trial. Fewer than 16 bytes after the extension, another magic, version or check:
    // it has no such feature (never a reason to refuse the image by itself).
    bool handlesTrial() const;
    unsigned count() const { return _count; }
    unsigned magicCount() const { return _magicCount; }

private:
    void candidate();
    // The extension after the valid descriptor in _buffer, from the bytes of it collected (up to 48).
    NivaloDescriptorExtension judgeExtension(size_t collected, char (&profile)[33]) const;
    // The trailer after the extension, from the bytes of it collected (up to 16).
    bool judgeTrailer(size_t collected) const;
    uint8_t _magic[16];
    // The descriptor, the 48 bytes of its extension 1 and the 16 of the trailer after it.
    uint8_t _buffer[NivaloImageDescriptorBytes + 48U + 16U];
    // Bytes of the candidate being collected (0: none), and of the magic matched at the current
    // position, which runs independently so a magic inside a candidate is still counted.
    size_t _collected = 0U;
    size_t _matched = 0U;
    unsigned _magicCount = 0U;
    unsigned _count = 0U;
    bool _conflict = false;
    NivaloImageIdentity _identity;
    // The last valid descriptor's extension: judged once 48 bytes followed it, else when asked.
    bool _awaitingExtension = false;
    NivaloDescriptorExtension _extension = NIVALO_EXTENSION_INVALID;
    char _boardProfile[33] = {0};
    bool _awaitingTrailer = false;
    bool _trial = false;
};

// --- Persistent records ------------------------------------------------------------------------

// Pending OTA record (section 11.4 step 2), written from the signed manifest.
struct NivaloPendingRecord
{
    uint32_t commandSeq = 0U;
    char productId[37] = {0};
    uint32_t securityVersion = 0U;
    uint32_t sizeBytes = 0U;
    char sha256[65] = {0};
};

// Boot reconciliation (section 11.4 step 4): the running image equals the pending record when
// its embedded identity matches and the SHA-256 of the first sizeBytes bytes of its slot equals
// the signed digest. slotSha256Hex is that digest, or NULL when the slot is shorter.
bool nivaloImageMatchesPending(const NivaloImageIdentity &running, const char *slotSha256Hex,
                               const NivaloPendingRecord &pending);

void nivaloHexEncode(const uint8_t *bytes, size_t length, char *output);

#endif
