#include "NivaloDevice.h"
#include "NivaloChip.h"
#include "NivaloSessionEnvironment.h"

#include <esp_ota_ops.h>
#include <esp_task_wdt.h>
#include <stdlib.h>

#include "NivaloWatchdog.h"

namespace
{
static constexpr size_t MqttPacketBufferSize = 4096U;
}

static bool copied(String &target, const char *source)
{
    target = source;
    return source != NULL && target.length() == strlen(source);
}

static bool isProductionMqttHost(const char *host)
{
    if (host == NULL)
    {
        return false;
    }
    String normalized(host);
    normalized.toLowerCase();
    while (normalized.endsWith("."))
    {
        normalized.remove(normalized.length() - 1U);
    }
    return normalized == "mqtt.nivalo.io" || normalized.endsWith(".mqtt.nivalo.io");
}

static bool parseIpv4Address(const char *host, uint8_t octets[4])
{
    if (host == NULL || octets == NULL)
    {
        return false;
    }

    size_t octetIndex = 0U;
    unsigned int value = 0U;
    size_t digitCount = 0U;
    for (const char *cursor = host;; cursor++)
    {
        char current = *cursor;
        if (current >= '0' && current <= '9')
        {
            value = value * 10U + (unsigned int)(current - '0');
            digitCount++;
            if (value > 255U || digitCount > 3U)
            {
                return false;
            }
            continue;
        }

        if ((current == '.' || current == '\0') && digitCount > 0U && octetIndex < 4U)
        {
            octets[octetIndex++] = (uint8_t)value;
            value = 0U;
            digitCount = 0U;
            if (current == '\0')
            {
                return octetIndex == 4U;
            }
            continue;
        }

        return false;
    }
}


static bool isHexDigit(char value)
{
    return (value >= '0' && value <= '9') ||
           (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

static bool isLocalIpv6Address(const char *host)
{
    if (host == NULL)
    {
        return false;
    }
    if (strcmp(host, "::1") == 0)
    {
        return true;
    }

    const char *separator = strchr(host, ':');
    if (separator == NULL || separator == host || (size_t)(separator - host) > 4U)
    {
        return false;
    }
    for (const char *cursor = host; *cursor != '\0'; cursor++)
    {
        if (!isHexDigit(*cursor) && *cursor != ':' && *cursor != '.')
        {
            return false;
        }
    }

    char firstHextetText[5] = {0};
    memcpy(firstHextetText, host, (size_t)(separator - host));
    unsigned long firstHextet = strtoul(firstHextetText, NULL, 16);
    return (firstHextet & 0xFE00UL) == 0xFC00UL ||
           (firstHextet & 0xFFC0UL) == 0xFE80UL;
}

static bool isLocalBrokerHost(const char *host)
{
    if (host == NULL || strlen(host) == 0U)
    {
        return false;
    }

    String normalized(host);
    normalized.toLowerCase();
    while (normalized.endsWith("."))
    {
        normalized.remove(normalized.length() - 1U);
    }

    if (normalized == "localhost" ||
        normalized.endsWith(".local") || normalized.endsWith(".lan") ||
        normalized.endsWith(".home.arpa") || isLocalIpv6Address(normalized.c_str()))
    {
        return true;
    }

    uint8_t octets[4];
    if (parseIpv4Address(normalized.c_str(), octets))
    {
        return octets[0] == 10U || octets[0] == 127U ||
               (octets[0] == 172U && octets[1] >= 16U && octets[1] <= 31U) ||
               (octets[0] == 192U && octets[1] == 168U) ||
               (octets[0] == 169U && octets[1] == 254U);
    }

    if (normalized.indexOf('.') < 0)
    {
        return true;
    }

    return false;
}

NivaloDevice::NivaloDevice() : _platform(*this), _executor(_platform)
{
    _hardSerial = NULL;
    _baud = 0;
    _mqttPort = 8883;
    _mqttTransport = NIVALO_MQTT_TRANSPORT_TLS;
}

NivaloDevice::~NivaloDevice()
{
    // Before any member goes: no SNTP sample reaches a freed executor.
    nivaloForgetClockSampleObserver(this);
}

boolean NivaloDevice::begin(HardwareSerial &hardSerial, unsigned long baud)
{
    _hardSerial = &hardSerial;
    boolean ok = begin(baud);
    _hardSerial = &hardSerial;
    (void)init(baud);
    return ok;
}

boolean NivaloDevice::begin(unsigned long baud)
{
    _statusPixel.begin();
    _otaPins.configure(_pins.ota);
    _otaPins.releasePins();
    _baud = baud;

#if NIVALO_HAS_SECONDARY_MCU
    return _link.begin(_pins.link);
#else
    return true;
#endif
}

boolean NivaloDevice::startFailed(NivaloStartResult result, const char *format, ...)
{
    // A device that did not start (again) is not observed: a caller may destroy it.
    nivaloForgetClockSampleObserver(this);
    _startResult = result;
    const NivaloLogLevel level = result == NIVALO_START_PERMANENT ? NIVALO_LOG_ERROR : NIVALO_LOG_WARNING;
    if (_log.enabled(level))
    {
        char reason[NivaloConsole::LineCapacity];
        va_list arguments;
        va_start(arguments, format);
        vsnprintf(reason, sizeof(reason), format, arguments);
        va_end(arguments);
        _log.line(level, "%s (%s)", reason,
                  result == NIVALO_START_PERMANENT ? "permanent: starting again will fail the same way"
                                                   : "temporary: a later start may succeed");
    }
    return false;
}

boolean NivaloDevice::begin(const NivaloDeviceConfig &config)
{
    _startResult = NIVALO_START_OK;
    _log.configure(config.log);
    // Printed here only when no NivaloProvisioning printed it first.
    NivaloBannerInfo banner;
    banner.firmwareVersion = config.mqtt.firmwareVersion;
    banner.hardware = config.mqtt.hardwareName;
    banner.apiUrl = config.mqtt.apiOrigin;
    _log.banner(banner);
    if (config.watchdogEnabled && config.watchdogTimeoutSeconds < NIVALO_MIN_WATCHDOG_SECONDS)
    {
        return startFailed(NIVALO_START_PERMANENT,
                           "device: watchdogTimeoutSeconds must be at least 50 (one connect can block about 35 s besides its TLS handshake)");
    }
    _pins = config.pins;
    _hardSerial = config.secondarySerial;
    _statusPixel.setEnabled(config.statusPixel);
    _watchdogEnabled = config.watchdogEnabled;
    _tlsHandshakeTimeoutS = nivaloTlsHandshakeTimeoutS(config.watchdogEnabled ? config.watchdogTimeoutSeconds : 0U);
    if (_watchdogEnabled)
    {
        nivaloConfigureTaskWatchdog(config.watchdogTimeoutSeconds);
        // The starter API's service task is watched already (Nivalo.cpp); ESP-IDF logs a second subscription as an error.
        if (esp_task_wdt_status(NULL) != ESP_OK) esp_task_wdt_add(NULL);
    }
    bool deviceReady = config.secondarySerial != NULL
                           ? begin(*config.secondarySerial, config.secondaryBaud)
                           : begin(config.secondaryBaud);
    if (!deviceReady)
    {
        startFailed(NIVALO_START_RETRY, "device: the secondary MCU link could not start");
    }
    else if (beginMqtt(config.mqtt))
    {
        return true;
    }
    // A device that did not start is not looped: unsubscribe the task so a caller that waits and
    // retries is not reset by the watchdog.
    if (_watchdogEnabled)
    {
        esp_task_wdt_delete(NULL);
        _watchdogEnabled = false;
    }
    return false;
}

boolean NivaloDevice::beginMqtt(const NivaloMqttConfig &config)
{
    _startResult = NIVALO_START_OK;
    if (config.deviceId == NULL || !nivaloIsUuid(config.deviceId) ||
        config.clientId == NULL || strlen(config.clientId) == 0U ||
        config.username == NULL || strlen(config.username) == 0U ||
        config.password == NULL || strlen(config.password) == 0U ||
        config.host == NULL || strlen(config.host) == 0U || config.port == 0U)
    {
        return startFailed(NIVALO_START_PERMANENT,
                           "device: MQTT configuration rejected: required value missing or device ID not canonical");
    }
    // A host is a name or an address. A URL (scheme, user information, path, query) is refused
    // here, so nothing that could carry a credential is ever used as the host or printed with it.
    if (!nivaloIsPlainHost(config.host))
    {
        return startFailed(NIVALO_START_PERMANENT,
                           "device: MQTT configuration rejected: the host must be a host name or address, not a URL");
    }
    // A staging or production build connects, and reconnects, only to its own environment's broker
    // endpoint (NivaloSessionEnvironment.h); a developer build to any.
    if (!NivaloSessionEnvironment::brokerAllowed(NivaloSessionEnvironment::buildEnvironment(), config.host, config.port))
    {
        return startFailed(NIVALO_START_PERMANENT,
                           "device: MQTT configuration rejected: the broker is not this staging or production build's");
    }
    NivaloFirmwareInfo firmware;
    firmware.version = config.firmwareVersion;
    firmware.hardware = config.hardwareName;
    if (!nivaloValidFirmwareInfo(firmware))
    {
        return startFailed(NIVALO_START_PERMANENT,
                           "device: MQTT configuration rejected: firmware version and hardware must be 1-64 bytes of text");
    }
    NivaloOrigin origin;
    if (config.apiOrigin != NULL && !nivaloParseHttpsOrigin(config.apiOrigin, false, &origin))
    {
        return startFailed(NIVALO_START_PERMANENT,
                           "device: MQTT configuration rejected: apiOrigin must be https://host[:port]");
    }

    if (config.transport == NIVALO_MQTT_TRANSPORT_PLAINTEXT_LOCAL)
    {
        if (isProductionMqttHost(config.host) || !isLocalBrokerHost(config.host))
        {
            return startFailed(NIVALO_START_PERMANENT,
                               "device: MQTT configuration rejected: plaintext is restricted to local brokers");
        }
        _connection.usePlaintext();
    }
    else if (config.transport == NIVALO_MQTT_TRANSPORT_TLS)
    {
        if (config.caCertificate != NULL && strlen(config.caCertificate) == 0U)
        {
            return startFailed(NIVALO_START_PERMANENT, "device: MQTT configuration rejected: CA certificate is empty");
        }
        _connection.useTls(config.caCertificate != NULL ? config.caCertificate : NivaloConnection::defaultCaCertificate(),
                           _tlsHandshakeTimeoutS);
    }
    else
    {
        return startFailed(NIVALO_START_PERMANENT, "device: MQTT configuration rejected: unsupported transport");
    }

    for (size_t i = 0; i < config.firmwareSigningKeyCount; i++)
    {
        if (config.firmwareSigningKeys == NULL ||
            config.firmwareSigningKeys[i].keyId == NULL ||
            config.firmwareSigningKeys[i].keyId[0] == '\0' ||
            config.firmwareSigningKeys[i].publicKeyPem == NULL ||
            config.firmwareSigningKeys[i].publicKeyPem[0] == '\0')
        {
            return startFailed(NIVALO_START_PERMANENT,
                               "device: MQTT configuration rejected: invalid firmware signing key entry");
        }
        for (size_t prior = 0; prior < i; prior++)
        {
            if (strcmp(config.firmwareSigningKeys[prior].keyId, config.firmwareSigningKeys[i].keyId) == 0)
            {
                return startFailed(NIVALO_START_PERMANENT,
                                   "device: MQTT configuration rejected: duplicate firmware signing keyId");
            }
        }
        // A staging or production build trusts its environment's release keys and no others, and
        // keeps the SDK's own entries for them, never the caller's array.
        if (nivaloBuildIsReleaseProfile())
        {
            const NivaloFirmwareSigningKey *anchor = nivaloBuildFirmwareAnchor(
                config.firmwareSigningKeys[i].keyId, config.firmwareSigningKeys[i].publicKeyPem);
            if (anchor == NULL || i >= NivaloFirmwareTrustMaxKeys)
            {
                return startFailed(NIVALO_START_PERMANENT,
                                   "device: MQTT configuration rejected: a staging or production build trusts only "
                                   "its environment's firmware keys (NivaloFirmwareTrust.cpp)");
            }
            _releaseKeys[i] = *anchor;
        }
    }

    // Every allocation that can fail comes before the boot counter advances, so a failed start
    // changes no durable state and can simply be retried.
    _sessionReady = false;
    if (!_connection.reserve(MqttPacketBufferSize))
    {
        return startFailed(NIVALO_START_RETRY, "device: MQTT packet buffer could not be allocated (out of memory)");
    }
    if (!copied(_deviceId, config.deviceId) || !copied(_clientId, config.clientId) ||
        !copied(_username, config.username) || !copied(_password, config.password) ||
        !copied(_mqttHost, config.host) || !copied(_firmwareVersion, config.firmwareVersion) ||
        !copied(_hardwareName, config.hardwareName) ||
        !copied(_apiOrigin, config.apiOrigin == NULL ? "" : config.apiOrigin) || !_topics.configure(_deviceId.c_str()))
    {
        return startFailed(NIVALO_START_RETRY, "device: MQTT settings could not be copied (out of memory)");
    }

    _statusPixel.set(255, 0, 0);

    _mqttPort = config.port;
    _mqttTransport = config.transport;
    _firmware.version = _firmwareVersion.c_str();
    _firmware.hardware = _hardwareName.c_str();
    _apiCaCertificate = config.apiCaCertificate;
    _telemetryBufferCapacity = min((uint8_t)8U, config.telemetryBufferCapacity);

    // The SNTP callback is installed before setup(); samples made during provisioning have been
    // judged already.
    if (config.configureClock)
    {
        configTime(0, 0, config.primaryNtpServer == NULL ? "pool.ntp.org" : config.primaryNtpServer,
                   config.secondaryNtpServer == NULL ? "time.cloudflare.com" : config.secondaryNtpServer);
    }

    if (!_connection.configure(_mqttHost.c_str(), _mqttPort, _clientId.c_str(), _username.c_str(), _password.c_str(),
                               _topics.commandsFilter(), _topics.otaFilter(), _topics.availability(),
                               &NivaloDevice::buildWill, this))
    {
        if (_connection.endpointRefused())
            return startFailed(NIVALO_START_PERMANENT,
                               "device: MQTT configuration rejected: the broker is not this staging or production build's");
        return startFailed(NIVALO_START_RETRY, "device: MQTT settings could not be copied (out of memory)");
    }

    // Persistent protocol state. The boot counter is advanced once per boot, before any MQTT
    // connection, and the epoch it starts never repeats for this device ID (section 8.1).
    if (!_store.begin())
    {
        return startFailed(NIVALO_START_RETRY, "device: device state storage could not be opened");
    }
    uint32_t boot = 0U;
    const NivaloStoreRead bootRead = _store.loadBoot(&boot);
    if (bootRead != NIVALO_STORE_OK || boot >= 0xFFFFFFFEUL)
    {
        // A read that failed may succeed later; a missing, damaged or exhausted counter does not.
        if (bootRead == NIVALO_STORE_UNREADABLE)
        {
            return startFailed(NIVALO_START_RETRY, "device: the boot counter could not be read");
        }
        return startFailed(NIVALO_START_PERMANENT, "device: the boot counter is %s; the device must be claimed again",
                           bootRead == NIVALO_STORE_MISSING   ? "missing"
                           : bootRead == NIVALO_STORE_CORRUPT ? "damaged"
                                                              : "exhausted");
    }
    if (!_store.writeBoot(boot + 1U))
    {
        return startFailed(NIVALO_START_RETRY, "device: the boot counter could not be written");
    }
    _epoch.boot = boot + 1U;
    _epoch.connection = 0U;

    // OTA: the running image's own identity, the committed floor of its product, the slot size.
    const NivaloImageIdentity &running = nivaloRunningImageIdentity();
    const esp_partition_t *inactive = esp_ota_get_next_update_partition(NULL);
    _ota.keys = nivaloBuildIsReleaseProfile() ? _releaseKeys : config.firmwareSigningKeys;
    _ota.keyCount = config.firmwareSigningKeyCount;
    _ota.productId = running.productId;
    _ota.runningSecurityVersion = running.securityVersion;
    // The slot an update can be written to: none when the next update partition is the running one
    // (a layout with one app slot), which esp_ota_begin() would refuse (#90).
    const esp_partition_t *runningPartition = esp_ota_get_running_partition();
    _ota.maxImageBytes = nivaloWritableOtaSlot(
        inactive != NULL, inactive != NULL && runningPartition != NULL && inactive->address == runningPartition->address,
        inactive == NULL ? 0U : inactive->size);
    // The birth reports the same slot (firmware.otaSlotBytes), so the platform offers only images that
    // fit it; left out when there is none (as above) or it isn't within the protocol's bounds.
    _firmware.otaSlotBytes = nivaloReportableOtaSlot(_ota.maxImageBytes);
    // What it runs on and what it runs (nivalo-protocol#14): the chip target, checked against the chip;
    // the layout measured from the installed table, which an update must stay within; and the image's
    // own product and security version. Each is left out when it isn't known.
    _firmware.chipTarget = nivaloRunningChipTarget();
    _layout = nivaloRunningLayout();
    _firmware.layoutId = _firmware.chipTarget != NULL && _layout != NULL ? _layout->id : NULL;
    _firmware.firmwareProductId = running.productId[0] != '\0' ? running.productId : NULL;
    _firmware.securityVersion = _firmware.firmwareProductId != NULL ? running.securityVersion : 0U;
    // nivalo-protocol#7: this SDK takes the envelope's session on its downlinks, so the platform stamps them
    // (NivaloFunctionContext, nivaloPublishedForSession()).
    _firmware.acceptsSessionStamp = true;
    _ota.apiOrigin = config.apiOrigin == NULL ? NULL : _apiOrigin.c_str();
    // A staging or production build downloads updates only from its own environment's API.
    _ota.environmentOrigin = nivaloBuildIsReleaseProfile() ? nivaloBuildApiOrigin() : NULL;

    // Reconcile a claimed operation before connecting (section 11.4 step 4). The executor reads
    // the committed floor and the pending record itself; a pending record is cleared only once no
    // claim depends on it.
    NivaloJournal journal;
    const NivaloStoreRead journalRead = _store.loadJournal(&journal);
    // An OTA that restarted the board is decided by the reconciliation below (reported only).
    const bool otaInterrupted = journalRead == NIVALO_STORE_OK && journal.hasLast &&
                                journal.phase == NIVALO_PHASE_CLAIMED && journal.operationClass == NIVALO_OPERATION_OTA;
    _executor.begin(_deviceId.c_str(), journalRead == NIVALO_STORE_OK ? &journal : NULL, &_ota, running);
    _reconcileRetryAtUs = monotonicUs();
    if (!_ota.floorReadable)
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: committed OTA floor unreadable; OTA is disabled and the record is kept");
    }
    if (_executor.blocked())
    {
        _log.line(NIVALO_LOG_ERROR,
                  "device: command journal missing or unusable; commands are refused until the device is claimed again");
    }
    else if (_executor.reconciling())
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: interrupted update cannot be reconciled yet (record unreadable); retrying");
    }
    else if (otaInterrupted)
    {
        reportOtaOutcome();
    }
    // Results journaled before now (republished after every birth) were reported already.
    _otaReportedSeq = _executor.journal().hasLast ? _executor.journal().seq : 0U;
    _otaAcceptedSeq = _otaReportedSeq;
    NivaloCatalogState catalog;
    _catalogReady = false;
    _catalogRead = _store.loadCatalog(&catalog);
    if (_catalogRead == NIVALO_STORE_OK)
    {
        _catalog = catalog;
    }

    _connection.client().setCallback([this](char *topic, byte *payload, unsigned int length)
                                     { this->mqttCallback(topic, payload, length); });
    _sessionReady = true;
    _shutDown = false;
    _mqttOnline = false;
    _mqttFailuresSeen = _connection.failures();
    _powerFailuresSeen = _connection.failures();
    _mqttReportedFailure = 0;
    _mqttReportedAtMaximum = false;
    // Fully started: SNTP samples from now on also tighten the active operation's deadline as they
    // arrive. (No operation is claimed before this: commands arrive only once MQTT connects.)
    nivaloSetClockSampleObserver(&NivaloDevice::onClockSample, this);
    _log.state(NIVALO_LOG_INFO, "MQTT: connecting to %s:%u as device %s", _mqttHost.c_str(), (unsigned)_mqttPort,
               _deviceId.c_str());
    return true;
}

void NivaloDevice::reportOtaOutcome()
{
    const NivaloJournal &journal = _executor.journal();
    if (_executor.blocked() || _executor.reconciling() || !journal.hasLast ||
        journal.operationClass != NIVALO_OPERATION_OTA || journal.phase != NIVALO_PHASE_DONE)
    {
        return;
    }
    const unsigned long running = (unsigned long)nivaloRunningImageIdentity().securityVersion;
    if (journal.result.status == NIVALO_ACK_SUCCEEDED)
    {
        _log.line(NIVALO_LOG_INFO, "OTA: update installed and confirmed; now running security version %lu", running);
    }
    else
    {
        // The running image did not match the update, or its slot could not be read to check:
        // either way the install is not confirmed (the previous image may be running).
        _log.line(NIVALO_LOG_WARNING,
                  "OTA: the update is unconfirmed: this image could not be shown to be the new one (running "
                  "security version %lu)",
                  running);
    }
}

void NivaloDevice::setColor(NivaloStatusColor color)
{
    switch (color)
    {
    case NIVALO_STATUS_RED:
        _statusPixel.set(255, 0, 0);
        break;
    case NIVALO_STATUS_GREEN:
        _statusPixel.set(0, 255, 0);
        break;
    case NIVALO_STATUS_YELLOW:
        _statusPixel.set(255, 255, 0);
        break;
    case NIVALO_STATUS_PULSE_BLUE:
        _statusPixel.set(52, 204, 235);
        break;
    default:
        break;
    }
}
