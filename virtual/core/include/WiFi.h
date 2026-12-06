// Wi-Fi on the virtual board: a station that is connected from the start, with a synthetic signal. There is
// no radio, no access point, no scan and no events; begin() and the rest succeed without doing anything.
#ifndef WiFi_h
#define WiFi_h

#include <Arduino.h>
#include <esp_wifi.h>

#include "IPAddress.h"
#include "WiFiClient.h"
#include "WiFiClientSecure.h"

typedef enum
{
    WL_NO_SHIELD = 255,
    WL_IDLE_STATUS = 0,
    WL_NO_SSID_AVAIL = 1,
    WL_SCAN_COMPLETED = 2,
    WL_CONNECTED = 3,
    WL_CONNECT_FAILED = 4,
    WL_CONNECTION_LOST = 5,
    WL_DISCONNECTED = 6
} wl_status_t;

typedef enum
{
    WIFI_MODE_NULL = 0,
    WIFI_MODE_STA,
    WIFI_MODE_AP,
    WIFI_MODE_APSTA,
    WIFI_MODE_MAX
} wifi_mode_t;
#define WIFI_OFF WIFI_MODE_NULL
#define WIFI_STA WIFI_MODE_STA
#define WIFI_AP WIFI_MODE_AP
#define WIFI_AP_STA WIFI_MODE_APSTA

#define WIFI_SCAN_RUNNING (-1)
#define WIFI_SCAN_FAILED (-2)

typedef enum
{
    WIFI_POWER_19_5dBm = 78,
    WIFI_POWER_8_5dBm = 34,
    WIFI_POWER_MINUS_1dBm = -4
} wifi_power_t;

class WiFiClass
{
public:
    wl_status_t begin(const char *ssid = nullptr, const char *passphrase = nullptr, int32_t channel = 0,
                      const uint8_t *bssid = nullptr, bool connect = true);
    wl_status_t status();
    bool isConnected() { return status() == WL_CONNECTED; }
    bool disconnect(bool wifioff = false, bool eraseap = false);
    bool reconnect();
    bool mode(wifi_mode_t mode);
    wifi_mode_t getMode();
    bool setAutoReconnect(bool) { return true; }
    bool setSleep(bool) { return true; }
    bool persistent(bool) { return true; }
    bool setHostname(const char *) { return true; }
    bool setTxPower(wifi_power_t) { return true; }
    int32_t RSSI();
    int32_t channel() { return 6; }
    IPAddress localIP();
    IPAddress gatewayIP();
    IPAddress subnetMask();
    String macAddress();
    String SSID() { return String("Nivalo virtual network"); }
    int16_t scanNetworks(bool = false, bool = false) { return WIFI_SCAN_FAILED; }
    int16_t scanComplete() { return WIFI_SCAN_FAILED; }
    void scanDelete() {}
    bool softAP(const char *, const char * = nullptr, int = 1, int = 0, int = 4) { return false; }
    bool softAPdisconnect(bool = false) { return true; }
    IPAddress softAPIP() { return IPAddress(); }
    int hostByName(const char *host, IPAddress &result);
};

extern WiFiClass WiFi;

#endif
