#ifndef NIVALO_MANUAL_PROVISION_H
#define NIVALO_MANUAL_PROVISION_H

// The credentials of a USB manual provision (nivalo.cli.provision.v1), read from its parsed request
// (NivaloCredentials.cpp). Apart from NivaloCredentials.h, as it needs ArduinoJson.

#include <ArduinoJson.h>

#include "NivaloCredentials.h"

namespace NivaloCredentialRecords
{
// root: schema, requestId, wifi {ssid, password} and mqtt {deviceId, host, port, useTls, clientId,
// username, password}, into replacement. Each text field is validated at its decoded length, so one
// with an escaped NUL is refused, then copied and the copy checked by length and content (Arduino
// leaves a String it could not allocate empty). False: refused; replacement may hold part of it, so
// the caller wipes it either way.
bool parseManualProvision(JsonObjectConst root, NivaloRuntimeCredentials &replacement);
} // namespace NivaloCredentialRecords

#endif