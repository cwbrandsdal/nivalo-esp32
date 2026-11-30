#ifndef NIVALO_CREDENTIALS_H
#define NIVALO_CREDENTIALS_H

// The provisioning credential records and their JSON form, moved unchanged out of
// NivaloProvisioning (nivalo-esp32 main at 15a7fbd) so the host tests run the real parsing and
// validation. Needs only String and ArduinoJson.

#include <Arduino.h>

struct NivaloRuntimeCredentials
{
    String wifiSsid, wifiPassword;
    String deviceId, mqttHost, mqttClientId, mqttUsername, mqttPassword, mqttCaCertificate;
    uint16_t mqttPort = 8883;
    String devicePrivateKeyPem, claimCodeSha256;
    bool valid() const;
};

struct NivaloPendingClaimAttempt
{
    String wifiSsid, wifiPassword, claimCode, attemptId, nonce;
    String publicKeyPem, privateKeyPem, mqttCredential, credentialSha256, signatureBase64;
    bool valid() const;
};

namespace NivaloCredentialRecords
{
bool isCanonicalUuid(const String &value);
bool isLowerHexSha256(const String &value);
String serializeCredentials(const NivaloRuntimeCredentials &c);
bool parseCredentials(const String &json, NivaloRuntimeCredentials &c);
String serializePending(const NivaloPendingClaimAttempt &a);
bool parsePending(const String &json, NivaloPendingClaimAttempt &a);
bool pendingIdentityWasCommitted(const NivaloRuntimeCredentials &credentials,
                                 const NivaloPendingClaimAttempt &attempt);
} // namespace NivaloCredentialRecords

#endif
