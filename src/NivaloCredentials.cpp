#include "NivaloCredentials.h"

#include <ArduinoJson.h>
#include <ctype.h>
#include <string.h>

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
    String output; serializeJson(doc, output); return output;
}

bool parseCredentials(const String &json, NivaloRuntimeCredentials &c)
{
    DynamicJsonDocument doc(4096);
    if (deserializeJson(doc, json) != DeserializationError::Ok) return false;
    c.wifiSsid = doc["wifiSsid"] | ""; c.wifiPassword = doc["wifiPassword"] | "";
    c.deviceId = doc["deviceId"] | ""; c.mqttHost = doc["mqttHost"] | ""; c.mqttPort = doc["mqttPort"] | 0;
    c.mqttClientId = doc["mqttClientId"] | ""; c.mqttUsername = doc["mqttUsername"] | "";
    c.mqttPassword = doc["mqttPassword"] | ""; c.mqttCaCertificate = doc["mqttCaCertificate"] | "";
    c.devicePrivateKeyPem = doc["devicePrivateKeyPem"] | "";
    c.claimCodeSha256 = doc["claimCodeSha256"] | "";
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

bool parsePending(const String &json, NivaloPendingClaimAttempt &a)
{
    DynamicJsonDocument d(4096); if(deserializeJson(d,json)!=DeserializationError::Ok)return false;
    a.wifiSsid=d["wifiSsid"]|""; a.wifiPassword=d["wifiPassword"]|""; a.claimCode=d["claimCode"]|"";
    a.attemptId=d["attemptId"]|""; a.nonce=d["nonce"]|""; a.publicKeyPem=d["publicKeyPem"]|""; a.privateKeyPem=d["privateKeyPem"]|"";
    a.mqttCredential=d["mqttCredential"]|""; a.credentialSha256=d["credentialSha256"]|""; a.signatureBase64=d["signatureBase64"]|"";
    a.claimOrigin=d["claimOrigin"]|""; return a.valid();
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

bool sameDeviceIdentity(const NivaloRuntimeCredentials &a, const NivaloRuntimeCredentials &b)
{
    return a.deviceId == b.deviceId && a.mqttHost == b.mqttHost && a.mqttPort == b.mqttPort &&
           a.mqttClientId == b.mqttClientId && a.mqttUsername == b.mqttUsername &&
           a.mqttPassword == b.mqttPassword && a.mqttCaCertificate == b.mqttCaCertificate;
}

bool copyDeviceIdentity(const NivaloRuntimeCredentials &from, NivaloRuntimeCredentials &to)
{
    to = NivaloRuntimeCredentials();
    to.deviceId = from.deviceId;
    to.mqttHost = from.mqttHost;
    to.mqttPort = from.mqttPort;
    to.mqttClientId = from.mqttClientId;
    to.mqttUsername = from.mqttUsername;
    to.mqttPassword = from.mqttPassword;
    to.mqttCaCertificate = from.mqttCaCertificate;
    // A String whose copy could not be allocated is left empty.
    return sameDeviceIdentity(from, to);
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
