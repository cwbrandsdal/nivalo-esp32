// Firmware signing trust anchors of the Nivalo environments: per environment the current release
// key and, during a rotation, the previous one. Public keys only, as ECDSA P-256
// SubjectPublicKeyInfo PEM: the matching private keys stay in the platform's signing service
// (Nivalo.<IoT|Staging>.Firmware.ArtifactSigning.CurrentPrivateKeyPkcs8Base64 in SecretStore) and
// never appear in firmware, this repository or a device.
//
// Rotation (README, "Firmware updates"): in one environment, move the current key to PREVIOUS and
// put the new key in CURRENT. Release firmware with that SDK, signed with the still-trusted old
// key, and switch the platform's signer to the new key once that firmware is on the fleet. Empty
// PREVIOUS in a later release. Updating the SDK alone changes no flashed board.
//
// These are private constants: no header, macro or build flag can add or replace a key. The
// checks below fail the build on a key without its PEM, a reused or test- key ID, or a value that
// is not one PEM PUBLIC KEY block; nivalo_firmware_trust_tests parses each key as P-256.

#include "NivaloFirmwareTrust.h"

#include <string.h>

#include "NivaloBuildConfig.h"

namespace
{
// --- Production (https://iot-api.nivalo.io) ----------------------------------------------------
constexpr char ProductionCurrentKeyId[] = "nivalo-prod-2026-11";
constexpr char ProductionCurrentPem[] = "-----BEGIN PUBLIC KEY-----\n"
                                        "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEJa8w85D4JY5/RpfpCnQ1b4iycuCX\n"
                                        "2QsO1dc/6fFkqjRoBWu2Ov0Pz8y7PFASmj/RXMJ2UoSSHqy2pw0eOEryfQ==\n"
                                        "-----END PUBLIC KEY-----\n";
// During a rotation only; empty otherwise.
constexpr char ProductionPreviousKeyId[] = "";
constexpr char ProductionPreviousPem[] = "";

// --- Staging (https://iot-api-staging.nivalo.io) -----------------------------------------------
constexpr char StagingCurrentKeyId[] = "staging-d364850176bd64cd";
constexpr char StagingCurrentPem[] = "-----BEGIN PUBLIC KEY-----\n"
                                     "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEKoEORGU4tW+CdPe+1kD7IPKXhP7w\n"
                                     "1jZHWx0FmmZJHyaOdYPksWxu26oMhDLCcAPchy7sSrkDQ14vluz1b4FcTQ==\n"
                                     "-----END PUBLIC KEY-----\n";
// During a rotation only; empty otherwise.
constexpr char StagingPreviousKeyId[] = "";
constexpr char StagingPreviousPem[] = "";

#define NIVALO_TRUST_LENGTH(array) (sizeof(array) - 1U)

constexpr bool currentKey(const char *keyId, size_t keyIdLength, const char *pem, size_t pemLength)
{
    return NivaloBuild::releaseKeyId(keyId, keyIdLength) && NivaloBuild::publicKeyPem(pem, pemLength);
}

// Absent (both empty) or a release key of its own.
constexpr bool previousKey(const char *keyId, size_t keyIdLength, const char *pem, size_t pemLength,
                           const char *currentKeyId)
{
    return (keyIdLength == 0U && pemLength == 0U) ||
           (currentKey(keyId, keyIdLength, pem, pemLength) && !NivaloBuild::sameText(keyId, currentKeyId));
}

static_assert(currentKey(ProductionCurrentKeyId, NIVALO_TRUST_LENGTH(ProductionCurrentKeyId), ProductionCurrentPem,
                         NIVALO_TRUST_LENGTH(ProductionCurrentPem)) &&
                  currentKey(StagingCurrentKeyId, NIVALO_TRUST_LENGTH(StagingCurrentKeyId), StagingCurrentPem,
                             NIVALO_TRUST_LENGTH(StagingCurrentPem)),
              "NivaloFirmwareTrust.cpp: a current key needs a release key ID (1-64 bytes, never test-) and one PEM "
              "PUBLIC KEY block ending in a newline");
static_assert(previousKey(ProductionPreviousKeyId, NIVALO_TRUST_LENGTH(ProductionPreviousKeyId), ProductionPreviousPem,
                          NIVALO_TRUST_LENGTH(ProductionPreviousPem), ProductionCurrentKeyId) &&
                  previousKey(StagingPreviousKeyId, NIVALO_TRUST_LENGTH(StagingPreviousKeyId), StagingPreviousPem,
                              NIVALO_TRUST_LENGTH(StagingPreviousPem), StagingCurrentKeyId),
              "NivaloFirmwareTrust.cpp: a previous key is empty, or a release key ID of its own with one PEM PUBLIC "
              "KEY block");

const NivaloFirmwareSigningKey ProductionKeys[] = {{ProductionCurrentKeyId, ProductionCurrentPem},
                                                   {ProductionPreviousKeyId, ProductionPreviousPem}};
const NivaloFirmwareSigningKey StagingKeys[] = {{StagingCurrentKeyId, StagingCurrentPem},
                                                {StagingPreviousKeyId, StagingPreviousPem}};
constexpr size_t ProductionKeyCount = NIVALO_TRUST_LENGTH(ProductionPreviousKeyId) == 0U ? 1U : 2U;
constexpr size_t StagingKeyCount = NIVALO_TRUST_LENGTH(StagingPreviousKeyId) == 0U ? 1U : 2U;
} // namespace

const NivaloFirmwareSigningKey *nivaloFirmwareTrust(bool production, size_t *count)
{
    if (count != NULL) *count = production ? ProductionKeyCount : StagingKeyCount;
    return production ? ProductionKeys : StagingKeys;
}

bool nivaloBuildIsProduction()
{
#if defined(NIVALO_ENVIRONMENT_PRODUCTION)
    return true;
#else
    return false;
#endif
}

const char *nivaloBuildApiOrigin()
{
    return NIVALO_BUILD_API_ORIGIN;
}

const NivaloFirmwareSigningKey *nivaloBuildFirmwareTrust(size_t *count)
{
    return nivaloFirmwareTrust(nivaloBuildIsProduction(), count);
}

bool nivaloBuildIsReleaseProfile()
{
    return NIVALO_BUILD_RELEASE_PROFILE != 0;
}

const NivaloFirmwareSigningKey *nivaloBuildFirmwareAnchor(const char *keyId, const char *publicKeyPem)
{
    if (keyId == NULL || publicKeyPem == NULL) return NULL;
    size_t count = 0U;
    const NivaloFirmwareSigningKey *keys = nivaloBuildFirmwareTrust(&count);
    for (size_t index = 0U; index < count; ++index)
    {
        if (strcmp(keys[index].keyId, keyId) == 0 && strcmp(keys[index].publicKeyPem, publicKeyPem) == 0)
            return &keys[index];
    }
    return NULL;
}
