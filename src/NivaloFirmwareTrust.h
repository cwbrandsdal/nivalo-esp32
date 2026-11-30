#ifndef NIVALO_FIRMWARE_TRUST_H
#define NIVALO_FIRMWARE_TRUST_H

// Firmware signing trust anchors of the Nivalo environments (specs/cloud-mqtt-v1.1.md section 11.2):
// per environment the current release key and, during a rotation, the previous one. A build trusts
// the keys of its own environment only (NivaloBuildConfig.h; the Esp32Only example selects them in
// its include/nivalo_firmware_trust.h).
//
// Public keys only, as ECDSA P-256 SubjectPublicKeyInfo PEM: the matching private keys stay in the
// platform's signing service (Nivalo.<IoT|Staging>.Firmware.ArtifactSigning.CurrentPrivateKeyPkcs8Base64
// in SecretStore) and never appear in firmware, this repository or a device. Release key IDs never
// start with test-. NivaloBuildConfig.h refuses a key without its PEM, a duplicate key ID and a
// test- key ID.
//
// Rotation (README, "Firmware updates"): in one environment's block, add the new key as CURRENT and
// move the old one to PREVIOUS. Release firmware with that SDK, signed with the still-trusted old
// key, and switch the platform's signer to the new key once that firmware is on the fleet. Drop
// PREVIOUS in a later release. Updating the SDK alone changes no flashed board.
//
// The table is the SDK's alone: a project header or build flag that defines any of these names
// fails the build, so no build can add a key to an environment's trust.
#if defined(NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID) || defined(NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM) || \
    defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID) || defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM) || \
    defined(NIVALO_TRUST_STAGING_CURRENT_KEY_ID) || defined(NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM) ||       \
    defined(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID) || defined(NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM)
#error "Firmware trust anchors are the SDK's (NivaloFirmwareTrust.h): remove the NIVALO_TRUST_* definitions from the project and its build flags"
#endif

// --- Production (https://iot-api.nivalo.io) ----------------------------------------------------
#define NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID "nivalo-prod-2026-11"
#define NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM \
    "-----BEGIN PUBLIC KEY-----\n" \
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEJa8w85D4JY5/RpfpCnQ1b4iycuCX\n" \
    "2QsO1dc/6fFkqjRoBWu2Ov0Pz8y7PFASmj/RXMJ2UoSSHqy2pw0eOEryfQ==\n" \
    "-----END PUBLIC KEY-----\n"
// During a rotation only:
// #define NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID "..."
// #define NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM "..."

// --- Staging (https://iot-api-staging.nivalo.io) -----------------------------------------------
#define NIVALO_TRUST_STAGING_CURRENT_KEY_ID "staging-d364850176bd64cd"
#define NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM \
    "-----BEGIN PUBLIC KEY-----\n" \
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEKoEORGU4tW+CdPe+1kD7IPKXhP7w\n" \
    "1jZHWx0FmmZJHyaOdYPksWxu26oMhDLCcAPchy7sSrkDQ14vluz1b4FcTQ==\n" \
    "-----END PUBLIC KEY-----\n"
// During a rotation only:
// #define NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID "..."
// #define NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM "..."

#endif
