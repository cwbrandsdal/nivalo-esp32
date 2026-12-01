#include "NivaloCredentials.h"

#include <ArduinoJson.h>
#include <ctype.h>
#include <string.h>

#include "NivaloCliProvisioningPolicy.h"
#include "NivaloManualProvision.h"
#include "NivaloUrlHost.h"

// Moved unchanged from NivaloProvisioning.cpp (nivalo-esp32 main at 15a7fbd).
namespace NivaloCredentialRecords
{
bool isCanonicalUuid(const String &value)
{
    if (value.length() != 36U) return false;
    for (size_t i = 0; i < value.length(); i++)
    {
        if (i == 8U || i == 13U || i == 18U || i == 23U)
        {
            if (value[i] != '-') return false;
        }
        else if (!isxdigit((unsigned char)value[i])) return false;
    }
    return true;
}

bool isLowerHexSha256(const String &value)
{
    if (value.length() != 64U) return false;
    for (size_t index = 0U; index < value.length(); ++index)
        if (!((value[index] >= '0' && value[index] <= '9') ||
              (value[index] >= 'a' && value[index] <= 'f'))) return false;
    return true;
}

String serializeCredentials(const NivaloRuntimeCredentials &c)
{
    DynamicJsonDocument doc(4096);
    doc["wifiSsid"] = c.wifiSsid; doc["wifiPassword"] = c.wifiPassword;
    doc["deviceId"] = c.deviceId; doc["mqttHost"] = c.mqttHost; doc["mqttPort"] = c.mqttPort;
    doc["mqttClientId"] = c.mqttClientId; doc["mqttUsername"] = c.mqttUsername;
    doc["mqttPassword"] = c.mqttPassword; doc["mqttCaCertificate"] = c.mqttCaCertificate;
    doc["devicePrivateKeyPem"] = c.devicePrivateKeyPem;
    if (c.claimCodeSha256.length() > 0U) doc["claimCodeSha256"] = c.claimCodeSha256;
    if (c.environment.length() > 0U) doc["environment"] = c.environment;
    String output; serializeJson(doc, output); return output;
}

// The JSON document failed for want of memory: its 4 KiB pool couldn't be allocated (capacity 0),
// or the record doesn't fit it. Either way the record isn't shown to be anything but unread (#82).
static bool deserializedOutOfMemory(DynamicJsonDocument &doc, const String &json, bool &ok)
{
    const DeserializationError error = deserializeJson(doc, json);
    ok = error == DeserializationError::Ok;
    return error == DeserializationError::NoMemory || doc.capacity() == 0U;
}

// Copies value into field; false when the String couldn't allocate it (its length then differs).
static bool copyText(String &field, const char *value)
{
    field = value;
    return field.length() == strlen(value);
}

bool parseCredentials(const String &json, NivaloRuntimeCredentials &c, bool *outOfMemory)
{
    DynamicJsonDocument doc(4096);
    bool ok = false;
    if (deserializedOutOfMemory(doc, json, ok) && outOfMemory != NULL) *outOfMemory = true;
    if (!ok) return false;
    bool copied = copyText(c.wifiSsid, doc["wifiSsid"] | "");
    copied = copyText(c.wifiPassword, doc["wifiPassword"] | "") && copied;
    copied = copyText(c.deviceId, doc["deviceId"] | "") && copied;
    copied = copyText(c.mqttHost, doc["mqttHost"] | "") && copied;
    c.mqttPort = doc["mqttPort"] | 0;
    copied = copyText(c.mqttClientId, doc["mqttClientId"] | "") && copied;
    copied = copyText(c.mqttUsername, doc["mqttUsername"] | "") && copied;
    copied = copyText(c.mqttPassword, doc["mqttPassword"] | "") && copied;
    copied = copyText(c.mqttCaCertificate, doc["mqttCaCertificate"] | "") && copied;
    copied = copyText(c.devicePrivateKeyPem, doc["devicePrivateKeyPem"] | "") && copied;
    copied = copyText(c.claimCodeSha256, doc["claimCodeSha256"] | "") && copied;
    copied = copyText(c.environment, doc["environment"] | "") && copied;
    if (!copied)
    {
        if (outOfMemory != NULL) *outOfMemory = true;
        return false;
    }
    return c.valid();
}

String serializePending(const NivaloPendingClaimAttempt &a)
{
    DynamicJsonDocument d(4096); d["wifiSsid"]=a.wifiSsid; d["wifiPassword"]=a.wifiPassword; d["claimCode"]=a.claimCode;
    d["attemptId"]=a.attemptId; d["nonce"]=a.nonce; d["publicKeyPem"]=a.publicKeyPem; d["privateKeyPem"]=a.privateKeyPem;
    d["mqttCredential"]=a.mqttCredential; d["credentialSha256"]=a.credentialSha256; d["signatureBase64"]=a.signatureBase64;
    // Only when known, so an attempt without one keeps main's bytes.
    if (a.claimOrigin.length() > 0U) d["claimOrigin"] = a.claimOrigin;
    String out; serializeJson(d,out); return out;
}

bool parsePending(const String &json, NivaloPendingClaimAttempt &a, bool *outOfMemory)
{
    DynamicJsonDocument d(4096);
    bool ok = false;
    if (deserializedOutOfMemory(d, json, ok) && outOfMemory != NULL) *outOfMemory = true;
    if (!ok) return false;
    const char *const keys[] = {"wifiSsid", "wifiPassword", "claimCode", "attemptId", "nonce", "publicKeyPem",
                                "privateKeyPem", "mqttCredential", "credentialSha256", "signatureBase64", "claimOrigin"};
    String *const fields[] = {&a.wifiSsid, &a.wifiPassword, &a.claimCode, &a.attemptId, &a.nonce, &a.publicKeyPem,
                              &a.privateKeyPem, &a.mqttCredential, &a.credentialSha256, &a.signatureBase64, &a.claimOrigin};
    bool copied = true;
    for (size_t index = 0U; index < sizeof(keys) / sizeof(keys[0]); ++index)
        copied = copyText(*fields[index], d[keys[index]] | "") && copied;
    if (!copied)
    {
        if (outOfMemory != NULL) *outOfMemory = true;
        return false;
    }
    return a.valid();
}

bool claimOrigin(const char *claimUrl, String &origin)
{
    char text[NivaloUrlOriginCapacity];
    if (!nivaloUrlOrigin(claimUrl, text, sizeof(text))) return false;
    origin = text;
    return true;
}

bool normalizeClaimUrl(const char *claimUrl, String &normalized)
{
    normalized = String();
    if (claimUrl == NULL) return true;
    const size_t prefix = nivaloUrlOriginPrefixLength(claimUrl);
    char head[NivaloUrlOriginCapacity];
    for (size_t i = 0U; i < prefix; ++i) head[i] = (char)tolower((unsigned char)claimUrl[i]);
    head[prefix] = '\0';
    // A copy cut short (the origin alone would claim at "/") never stands in for the URL.
    if (!normalized.concat(head) || !normalized.concat(claimUrl + prefix) || normalized.length() != strlen(claimUrl))
    {
        normalized = String();
        return false;
    }
    return true;
}
bool pendingMadeFor(const NivaloPendingClaimAttempt &attempt, const char *claimUrl)
{
    String origin;
    return attempt.claimOrigin.length() > 0U && claimOrigin(claimUrl, origin) && attempt.claimOrigin == origin;
}

bool pendingIdentityWasCommitted(const NivaloRuntimeCredentials &credentials,
                                 const NivaloPendingClaimAttempt &attempt)
{
    return credentials.valid() && attempt.valid() &&
           credentials.mqttPassword == attempt.mqttCredential &&
           credentials.devicePrivateKeyPem == attempt.privateKeyPem;
}
} // namespace NivaloCredentialRecords

using NivaloCredentialRecords::isCanonicalUuid;
using NivaloCredentialRecords::isLowerHexSha256;

bool NivaloRuntimeCredentials::valid() const
{
    return wifiSsid.length() > 0U && deviceId.length() > 0U && mqttHost.length() > 0U &&
           (mqttPort == 8883U || mqttPort == 8884U) && mqttClientId.length() > 0U && mqttUsername.length() > 0U &&
           mqttPassword.length() >= 16U &&
           (claimCodeSha256.length() == 0U || isLowerHexSha256(claimCodeSha256));
}
bool NivaloPendingClaimAttempt::valid() const
{
    return wifiSsid.length()>0U && claimCode.length()==8U && isCanonicalUuid(attemptId) && nonce.length()==32U &&
           publicKeyPem.length()>100U && privateKeyPem.length()>100U && mqttCredential.length()>=43U &&
           credentialSha256.length()==64U && signatureBase64.length()>20U;
}

namespace
{
// A text field as decoded, its length included: valid() sees every byte, an escaped NUL too.
bool copyField(JsonVariantConst value, bool (*valid)(const char *, size_t), String &to)
{
    if (!value.is<const char *>())
    {
        return false;
    }
    const JsonString text = value.as<JsonString>();
    if (text.c_str() == NULL || !valid(text.c_str(), text.size()))
    {
        return false;
    }
    to = text.c_str();
    return to.length() == text.size() && memcmp(to.c_str(), text.c_str(), text.size()) == 0;
}
} // namespace

bool NivaloCredentialRecords::parseManualProvision(JsonObjectConst root, NivaloRuntimeCredentials &replacement)
{
    if (root.size() != 4U || !root["wifi"].is<JsonObjectConst>() || !root["mqtt"].is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst wifi = root["wifi"].as<JsonObjectConst>();
    JsonObjectConst mqtt = root["mqtt"].as<JsonObjectConst>();
    if (wifi.size() != 2U || mqtt.size() != 7U || !mqtt["port"].is<unsigned int>() || !mqtt["useTls"].is<bool>())
    {
        return false;
    }
    const unsigned int port = mqtt["port"].as<unsigned int>();
    if (port > 65535U || !NivaloCliProvisioningPolicy::isTlsPort(static_cast<uint16_t>(port)) ||
        mqtt["useTls"].as<bool>() != true)
    {
        return false;
    }
    if (!copyField(wifi["ssid"], NivaloCliProvisioningPolicy::isWifiSsid, replacement.wifiSsid) ||
        !copyField(wifi["password"], NivaloCliProvisioningPolicy::isWifiPassword, replacement.wifiPassword) ||
        !copyField(mqtt["deviceId"], NivaloCliProvisioningPolicy::isCanonicalUuid, replacement.deviceId) ||
        !copyField(mqtt["host"], NivaloCliProvisioningPolicy::isMqttHost, replacement.mqttHost) ||
        !copyField(mqtt["clientId"], NivaloCliProvisioningPolicy::isMqttIdentity, replacement.mqttClientId) ||
        !copyField(mqtt["username"], NivaloCliProvisioningPolicy::isMqttIdentity, replacement.mqttUsername) ||
        !copyField(mqtt["password"], NivaloCliProvisioningPolicy::isMqttPassword, replacement.mqttPassword))
    {
        return false;
    }
    replacement.mqttPort = static_cast<uint16_t>(port);
    return replacement.valid();
}