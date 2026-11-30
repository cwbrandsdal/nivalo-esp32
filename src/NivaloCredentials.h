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
    // The claim service the attempt was made for, as claimOrigin() gives it. Empty in a record
    // written by older firmware, which belongs to no claim service (pendingMadeFor()).
    String claimOrigin;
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
// The origin of an HTTPS claim URL as "https://<lowercase host>:<port>" (nivaloUrlOrigin(): scheme
// and host in any letter case, the path not part of it); false for anything else.
bool claimOrigin(const char *claimUrl, String &origin);
// The attempt was made for the claim service at claimUrl. Its claim code and proposed credential
// may go to that service only: never to another environment's after a USB reflash.
bool pendingMadeFor(const NivaloPendingClaimAttempt &attempt, const char *claimUrl);
// normalized = claimUrl with its scheme and host lower-cased and the rest (port, path, query)
// exactly as given; unchanged when it is not an HTTPS URL nivaloUrlOrigin() accepts; "" for NULL.
// NivaloProvisioning uses it for its claim URL, so admission, attempts and the claim exchange all
// see the same URL. False, with normalized "", when the copy cannot be allocated.
bool normalizeClaimUrl(const char *claimUrl, String &normalized);
// The MQTT identity a device runs with: device ID, broker, client ID, username, password and CA.
// A Wi-Fi change keeps it; a new claim or USB provisioning replaces it.
bool sameDeviceIdentity(const NivaloRuntimeCredentials &a, const NivaloRuntimeCredentials &b);
// to = from's MQTT identity and nothing else (no Wi-Fi, proof key or claim receipt). False when a
// copy could not be allocated.
bool copyDeviceIdentity(const NivaloRuntimeCredentials &from, NivaloRuntimeCredentials &to);
} // namespace NivaloCredentialRecords

#endif
