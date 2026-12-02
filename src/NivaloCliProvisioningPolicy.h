#ifndef NIVALO_CLI_PROVISIONING_POLICY_H
#define NIVALO_CLI_PROVISIONING_POLICY_H

#include <stddef.h>
#include <stdint.h>

namespace NivaloCliProvisioningPolicy
{
// The longest request line. It holds every request built from backend-issued credentials (plain
// ASCII identifiers and password), whatever the user's Wi-Fi name and password: a provision with
// every field at its limit and the Wi-Fi fields escaped as the platform CLI escapes them (six bytes
// per character) is 1,844 bytes. A request escaped further, up to 5,684 bytes with every field
// escaped, is refused {"ok":false} with nothing changed (test_cli_session.cpp builds both).
static const size_t MaximumLineLength = 4096U;
// What the SDK has each of its serial streams buffer before the service reads it: a whole request
// line, sent in one burst, and its line end. USB Serial/JTAG (HWCDC) drops what doesn't fit its
// receive queue, 256 bytes by default; TinyUSB CDC the rest of a USB packet after ten ticks without
// room.
static const size_t ReceiveBufferBytes = MaximumLineLength + 1U;
static const uint32_t FrameTimeoutMs = UINT32_C(5000);

bool isRequestId(const char *value, size_t length);
bool isCanonicalUuid(const char *value, size_t length);
bool isWifiSsid(const char *value, size_t length);
bool isWifiPassword(const char *value, size_t length);
bool isHardwareId(const char *value, size_t length);
bool isClaimCode(const char *value, size_t length);
// Per-unit setup code: 16 uppercase Crockford Base32 characters (80 bits), the WPA2 passphrase
// of the setup access point.
bool isSetupCode(const char *value, size_t length);
bool isMqttHost(const char *value, size_t length);
bool isMqttIdentity(const char *value, size_t length);
bool isMqttPassword(const char *value, size_t length);
bool isTlsPort(uint16_t port);
} // namespace NivaloCliProvisioningPolicy

#endif
