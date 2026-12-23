// The stand-in for Nivalo in check mode (CheckMode.h): the broker connection the SDK opens through WiFiClientSecure is
// served inside the program. It speaks MQTT 3.1.1's server side to PubSubClient: the connection is accepted a second
// of the sketch's time after it was asked for, subscriptions are granted, every publication is answered as the broker
// would and read as Nivalo would (telemetry, state, events, the birth, command answers), and each value goes to the
// checker. A call from the file becomes a command on the device's own topic, as Nivalo sends it, so the SDK's
// dispatcher runs it with its ordinary checks. No socket is opened and nothing leaves the program.
#ifndef NIVALO_CHECK_NIVALO_H
#define NIVALO_CHECK_NIVALO_H

#include <stddef.h>
#include <stdint.h>

#include <string>

// The device this program is in check mode (an identity of its own, the same every run).
extern const char NivaloCheckDeviceId[];
extern const char NivaloCheckIdentity[];

// The transport, for WiFiClientSecure in check mode.
void nivaloCheckNivaloConnect();
void nivaloCheckNivaloClose();
bool nivaloCheckNivaloOpen();
void nivaloCheckNivaloFromDevice(const uint8_t *data, size_t length);
size_t nivaloCheckNivaloAvailable();
size_t nivaloCheckNivaloToDevice(uint8_t *data, size_t length);
int nivaloCheckNivaloPeek();

// A call of the file (its line, the function, its JSON arguments): sent once the session can take it.
void nivaloCheckNivaloCall(int line, const std::string &function, const std::string &arguments);

#endif
