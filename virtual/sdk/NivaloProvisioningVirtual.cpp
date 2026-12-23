// NivaloProvisioning on the virtual board (README, "Virtual board"): the same class the starter API's service
// uses, with the board's setup access point, claim and USB setup replaced by one identity file the run
// supervisor writes (NIVALO_VIRTUAL_IDENTITY; on Nivalo Build /in/identity.json). It is ready at once, never
// opens an access point, a CLI or USB, and its identity never changes while the program runs.
//
// The identity file is one JSON object:
//   deviceId      the virtual device's ID (canonical UUID)
//   mqttHost      the environment's broker host, mqttPort its port (8883 production, 8884 staging)
//   mqttClientId  the issued client ID, mqttUsername the username: both device-<the ID's 32 hex digits>, the
//                 form the platform issues for a device it supplies credentials to
//   mqttPassword  optional; Nivalo Build never sends one (its relay replaces the CONNECT's credentials), and
//                 a placeholder takes its place. A local run against a local relay that doesn't rewrite the
//                 CONNECT may pass the real one, which must meet the claim's credential rules.
//   seed          optional; the attempt's floors (NivaloVirtualSeed.h), which a fresh store starts from
// The build's environment holds the broker endpoint to the platform's, exactly as on a board
// (NivaloSessionEnvironment.h): a staging program refuses production's broker even if the file names it.
// The SDK's headers are written for the board's build, where the empty log macros (CORE_DEBUG_LEVEL 0) leave some
// parameters unused; this file is held to -Werror, the SDK's own files aren't.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "NivaloProvisioning.h"
#pragma GCC diagnostic pop

#include <ArduinoJson.h>
#include <NivaloVirtualBoard.h>

#include "../check/CheckMode.h"
#include "../check/CheckNivalo.h"

#include "NivaloCliProvisioningPolicy.h"
#include "NivaloCredentials.h"
#include "NivaloDeviceStore.h"
#include "NivaloJsonStrict.h"
#include "NivaloSessionEnvironment.h"
#include "NivaloVirtualSeed.h"
#include "NivaloWire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mutex>

namespace
{
// What a board's claim stores but a virtual device has no use for: the Wi-Fi network (the virtual station is
// always connected) and, on Nivalo Build, the password (the relay supplies the real one). Public values that
// pass the credential checks (NivaloRuntimeCredentials::valid()).
const char VirtualWifiSsid[] = "Nivalo virtual network";
const char VirtualWifiPassword[] = "nivalo-virtual-network";
const char PlaceholderPassword[] = "relay-supplies-the-real-password";

void say(const char *line)
{
    nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
}

bool readFile(const char *path, String &out)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    char chunk[512];
    size_t n;
    size_t total = 0;
    while ((n = fread(chunk, 1, sizeof(chunk), file)) > 0U)
    {
        total += n;
        // The supervisor writes at most 4 KiB; anything larger isn't its file.
        if (total > 4096U)
        {
            fclose(file);
            return false;
        }
        out.concat(chunk, (unsigned int)n);
    }
    fclose(file);
    return true;
}

bool copyText(JsonVariantConst value, String &out, size_t maximum)
{
    const char *text = value.as<const char *>();
    if (text == NULL || text[0] == '\0' || strlen(text) > maximum) return false;
    out = text;
    return true;
}

// The client ID and username the platform issues for a device ID: device-<its 32 hex digits, no hyphens>.
bool issuedIdentity(const String &value, const String &deviceId)
{
    if (!NivaloCliProvisioningPolicy::isMqttIdentity(value.c_str(), value.length())) return false;
    String expected = "device-";
    for (size_t index = 0U; index < deviceId.length(); ++index)
    {
        if (deviceId[index] != '-') expected += deviceId[index];
    }
    return value == expected;
}
} // namespace

NivaloProvisioning::NivaloProvisioning() {}
NivaloProvisioning::~NivaloProvisioning() {}

namespace
{
// begin() runs one call at a time, from taking the chance to enrol to the store's admission, so a second caller
// never reaches the store between the first one's decision and its enrolment.
std::mutex admissionLock;
bool enrolmentUsed = false;
} // namespace

bool NivaloProvisioning::begin(const NivaloProvisioningConfig &)
{
    std::lock_guard<std::mutex> admissionGuard(admissionLock);
    // The program's first begin() takes its one chance to enrol, whatever happens to that call (an unreadable
    // identity included): every later begin() must find this device's history.
    const bool mayEnrol = !enrolmentUsed;
    enrolmentUsed = true;
    const char *path = getenv("NIVALO_VIRTUAL_IDENTITY");
    if (path == NULL || path[0] == '\0') path = "/in/identity.json";
    String text;
    StaticJsonDocument<2048> document;
    // Strict first (NivaloJsonStrict.h): ArduinoJson would take a duplicate member or a NUL inside a string, and a
    // C-string comparison after it would read "command\u0000x" as "command".
    // In check mode the device is the program's own (CheckNivalo.h), the same every run.
    const bool identityRead = nivaloCheckMode() ? (text = NivaloCheckIdentity, true) : readFile(path, text);
    if (!identityRead || nivaloScanJson(text.c_str(), text.length(), 4U, 48U, NULL) != NIVALO_JSON_OK ||
        deserializeJson(document, text) != DeserializationError::Ok || !document.is<JsonObject>())
    {
        _lastError = "the virtual device's identity file is missing or unreadable";
        _state = NIVALO_PROVISIONING_ERROR;
        say("[virtual device] no identity: the device can't connect to Nivalo (NIVALO_VIRTUAL_IDENTITY)\r\n");
        return false;
    }
    NivaloRuntimeCredentials credentials;
    const JsonObjectConst identity = document.as<JsonObjectConst>();
    const long port = identity["mqttPort"] | 0L;
    const bool passwordGiven = identity.containsKey("mqttPassword");
    NivaloVirtualSeed seed;
    const bool seedValid = nivaloVirtualParseSeed(identity["seed"], &seed);
    if (!seedValid || !copyText(identity["deviceId"], credentials.deviceId, 36U) ||
        !nivaloIsUuid(credentials.deviceId.c_str()) ||
        !copyText(identity["mqttHost"], credentials.mqttHost, 253U) ||
        !NivaloCliProvisioningPolicy::isMqttHost(credentials.mqttHost.c_str(), credentials.mqttHost.length()) ||
        port < 1 || port > 65535 || !NivaloCliProvisioningPolicy::isTlsPort((uint16_t)port) ||
        !copyText(identity["mqttClientId"], credentials.mqttClientId, 128U) ||
        !issuedIdentity(credentials.mqttClientId, credentials.deviceId) ||
        !copyText(identity["mqttUsername"], credentials.mqttUsername, 128U) ||
        !issuedIdentity(credentials.mqttUsername, credentials.deviceId) ||
        (passwordGiven && (!copyText(identity["mqttPassword"], credentials.mqttPassword, 512U) ||
                           !NivaloCliProvisioningPolicy::isMqttPassword(credentials.mqttPassword.c_str(),
                                                                         credentials.mqttPassword.length()))))
    {
        _lastError = "the virtual device's identity file is incomplete";
        _state = NIVALO_PROVISIONING_ERROR;
        say("[virtual device] the identity file is incomplete: the device can't connect to Nivalo\r\n");
        return false;
    }
    credentials.mqttPort = (uint16_t)port;
    if (!NivaloSessionEnvironment::brokerAllowed(NivaloSessionEnvironment::buildEnvironment(),
                                                 credentials.mqttHost.c_str(), credentials.mqttPort))
    {
        _lastError = "the identity names another environment's broker";
        _state = NIVALO_PROVISIONING_ERROR;
        say("[virtual device] the identity names another environment's broker: refused\r\n");
        return false;
    }
    if (!passwordGiven) credentials.mqttPassword = PlaceholderPassword;
    credentials.wifiSsid = VirtualWifiSsid;
    credentials.wifiPassword = VirtualWifiPassword;
    if (NivaloSessionEnvironment::buildEnvironment() != NULL) credentials.environment = NivaloSessionEnvironment::buildEnvironment();

    // The device's protocol state (boot counter, journal, catalog), decided by the store's own admission:
    // - this device's complete history (its journal and a readable boot counter) is kept as it is;
    // - the program's first begin(), on the sandbox's first start and a store that held nothing when the program
    //   started (the sketch may have saved its own settings since), may enrol the device, and only while both the
    //   journal and the boot counter are missing (first enrolment), starting from the identity's seed. That chance
    //   is used up by the first begin(), whatever it decides, so a later begin() (another object, after an erase,
    //   after records were lost) must find this device's history and never re-seeds it;
    // - anything else, a partial store or another device's, ends the run as state lost: going on could repeat an
    //   epoch or mix two devices' records.
    NivaloDeviceStore store;
    const char *id = credentials.deviceId.c_str();
    const bool fresh = mayEnrol && nivaloVirtualFirstStart() && nivaloVirtualStoreEmptyAtStart();
    const NivaloIdentityAdmission admission = fresh ? store.admitDeveloperFixture(id) : store.admitManualCredentials(id);
    // A kept store must still carry the attempt's floors (nivaloVirtualSeedHolds), or it would publish outside them.
    const bool admitted =
        (admission == NIVALO_IDENTITY_KEEP && nivaloVirtualSeedHolds(store, seed)) ||
        (admission == NIVALO_IDENTITY_FIRST_ENROLLMENT && nivaloVirtualSeedStore(store, id, seed));
    store.end();
    if (!admitted) nivaloVirtualExit(NIVALO_VIRTUAL_EXIT_STATE_LOST, "the virtual device's stored state is gone");

    nivaloVirtualAllowBroker(credentials.mqttHost.c_str(), credentials.mqttPort);
    _credentials = credentials;
    _state = NIVALO_PROVISIONING_READY;
    char line[160];
    snprintf(line, sizeof(line), "[virtual device] %s, broker %s:%u\r\n", credentials.deviceId.c_str(),
             credentials.mqttHost.c_str(), (unsigned)credentials.mqttPort);
    say(line);
    return true;
}

void NivaloProvisioning::loop() {}
// The virtual board doesn't sleep: no setup and no outage access point hold it.
bool NivaloProvisioning::personSetupOpen() const { return false; }
bool NivaloProvisioning::outageAccessPointJoined() const { return false; }
void NivaloProvisioning::enterSetupMode() {}
bool NivaloProvisioning::factoryReset() { return false; }
void NivaloProvisioning::settleCliStreams() {}
