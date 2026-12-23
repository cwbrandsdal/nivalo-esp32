// The virtual board's serial ports, ESP object, IP addresses and the stand-ins the SDK declares but a virtual
// device never uses (web server, DNS server, SPI).
#include <Arduino.h>
#include <NivaloVirtualBoard.h>

#include <atomic>

#include "../../check/CheckMode.h"

#define NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS 1
#include <DNSServer.h>
#include <WebServer.h>
#undef NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS

#define NIVALO_VIRTUAL_SDK_INTERNAL_SPI 1
#include <SPI.h>
#undef NIVALO_VIRTUAL_SDK_INTERNAL_SPI

#include <stdio.h>
#include <string.h>

HardwareSerial Serial(0);
HardwareSerial Serial0(0);
HardwareSerial Serial1(1);
EspClass ESP;
SPIClass SPI;

void nivaloVirtualSpiUsed()
{
    if (nivaloCheckMode()) nivaloCheckCannot("the sketch uses SPI, which checks don't simulate");
    // Outside check mode the person reads it once on the serial view: nothing is on the bus, every byte reads 0.
    static std::atomic<bool> told{false};
    if (told.exchange(true)) return;
    static const char line[] = "[virtual board] SPI: nothing is connected, every read gives 0\r\n";
    nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), sizeof(line) - 1U);
}
const IPAddress INADDR_NONE(0, 0, 0, 0);

void HardwareSerial::begin(unsigned long baud, uint32_t, int8_t, int8_t, bool, unsigned long, uint8_t) { _baud = baud; }
void HardwareSerial::end(bool) {}

size_t HardwareSerial::write(const uint8_t *buffer, size_t size)
{
    nivaloVirtualSerialWrite(buffer, size);
    return size;
}

// --- ESP -----------------------------------------------------------------------------------------------------

namespace
{
// The process's heap is the host's, and nothing about it says anything about a board. These figures are a
// fixed, plausible board of the chip target, labelled synthetic by a virtual device's vitals.
const uint32_t VirtualHeapBytes = 320U * 1024U;
uint32_t heapInUse() { return 96U * 1024U; }
} // namespace

void EspClass::restart() { nivaloVirtualRestart("ESP.restart()"); }
uint32_t EspClass::getHeapSize() { return VirtualHeapBytes; }
uint32_t EspClass::getFreeHeap() { return VirtualHeapBytes - heapInUse(); }
uint32_t EspClass::getMinFreeHeap() { return getFreeHeap(); }
uint32_t EspClass::getMaxAllocHeap() { return getFreeHeap() / 2U; }
uint32_t EspClass::getPsramSize() { return psramFound() ? 2U * 1024U * 1024U : 0U; }
uint32_t EspClass::getFreePsram() { return getPsramSize(); }
uint32_t EspClass::getMinFreePsram() { return getPsramSize(); }
uint32_t EspClass::getMaxAllocPsram() { return getPsramSize(); }
uint16_t EspClass::getChipRevision() { return 0U; }
uint8_t EspClass::getChipCores() { return SOC_CPU_CORES_NUM; }
uint32_t EspClass::getCycleCount() { return (uint32_t)(nivaloVirtualMicros() * 240ULL); }
uint32_t EspClass::getSketchSize() { return 1024U * 1024U; }

const char *EspClass::getChipModel()
{
#if defined(CONFIG_IDF_TARGET_ESP32)
    return "Nivalo virtual ESP32";
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
    return "Nivalo virtual ESP32-S2";
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
    return "Nivalo virtual ESP32-S3";
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
    return "Nivalo virtual ESP32-C6";
#else
    return "Nivalo virtual ESP32-C3";
#endif
}

// As Arduino's: esp_efuse_mac_get_default() into a zeroed 64-bit word, little endian (eight bytes on the C6).
uint64_t EspClass::getEfuseMac()
{
    uint8_t mac[8] = {0};
    (void)esp_efuse_mac_get_default(mac);
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | mac[i];
    return value;
}

// --- IPAddress -----------------------------------------------------------------------------------------------

bool IPAddress::fromString(const char *address)
{
    unsigned parts[4];
    char tail;
    if (address == NULL || sscanf(address, "%u.%u.%u.%u%c", &parts[0], &parts[1], &parts[2], &parts[3], &tail) != 4)
    {
        return false;
    }
    for (int i = 0; i < 4; ++i)
    {
        if (parts[i] > 255U) return false;
        _address[i] = (uint8_t)parts[i];
    }
    return true;
}

size_t IPAddress::printTo(Print &p) const { return p.print(toString()); }

String IPAddress::toString() const
{
    char text[16];
    snprintf(text, sizeof(text), "%u.%u.%u.%u", _address[0], _address[1], _address[2], _address[3]);
    return String(text);
}

// --- What a virtual device never serves ----------------------------------------------------------------------

namespace
{
void refuseOnce(bool &said, const char *line)
{
    if (said) return;
    said = true;
    nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
}
bool webServerSaid = false;
bool dnsServerSaid = false;
} // namespace

void WebServer::begin()
{
    refuseOnce(webServerSaid, "[virtual device] WebServer isn't available on the virtual device; it serves nothing\r\n");
}

bool DNSServer::start(const uint16_t &, const String &, const IPAddress &)
{
    refuseOnce(dnsServerSaid, "[virtual device] DNSServer isn't available on the virtual device\r\n");
    return false;
}
