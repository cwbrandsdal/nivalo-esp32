#ifndef NIVALO_FIRMWARE_TRUST_H
#define NIVALO_FIRMWARE_TRUST_H

// Firmware signing trust (specs/cloud-mqtt-v1.1.md section 11.2): the key type, and the release
// keys the SDK ships for the Nivalo environments. The keys themselves are private constants of
// NivaloFirmwareTrust.cpp, checked while the SDK builds; nothing outside that file can change
// them. Arduino-free: the host tests compile it.

#include <stddef.h>

struct NivaloFirmwareSigningKey
{
    const char *keyId;
    // PEM SubjectPublicKeyInfo of an ECDSA P-256 key. Public material only; the caller keeps
    // the storage valid for the device lifetime.
    const char *publicKeyPem;
};

// An environment trusts one key, or two during a rotation.
static const size_t NivaloFirmwareTrustMaxKeys = 2U;

// The release keys of production (true) or staging (false), current first: one, or two during a
// rotation. Static storage.
const NivaloFirmwareSigningKey *nivaloFirmwareTrust(bool production, size_t *count);

// This build's environment (NIVALO_ENVIRONMENT_STAGING or NIVALO_ENVIRONMENT_PRODUCTION; staging
// without either) and its release keys.
bool nivaloBuildIsProduction();
// The environment's API origin, https://iot-api.nivalo.io or https://iot-api-staging.nivalo.io.
const char *nivaloBuildApiOrigin();
const NivaloFirmwareSigningKey *nivaloBuildFirmwareTrust(size_t *count);

// A release profile names its environment with a build flag. Its NivaloDevice trusts only that
// environment's keys; a developer build without the flag may use keys of its own.
bool nivaloBuildIsReleaseProfile();

// The key of this build's environment with exactly this key ID and PEM, or NULL.
const NivaloFirmwareSigningKey *nivaloBuildFirmwareAnchor(const char *keyId, const char *publicKeyPem);

#endif
