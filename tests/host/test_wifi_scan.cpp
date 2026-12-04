// The networks a Wi-Fi scan lists (NivaloWifiScan.h, #115): only networks a claim can join, one entry
// per SSID at its strongest, strongest first, at most Capacity. An SSID that isn't printable UTF-8 never
// reaches the reply, whose JSON a client shows as it is.

#include "NivaloWifiScan.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void add(NivaloWifiScan &scan, const std::string &ssid, int rssi, NivaloWifiScan::Security security)
{
    scan.add(ssid.data(), ssid.size(), rssi, security);
}

void keepsJoinableNetworks()
{
    NivaloWifiScan scan;
    add(scan, "", -40, NivaloWifiScan::PASSPHRASE);
    add(scan, std::string(33U, 'x'), -40, NivaloWifiScan::PASSPHRASE);
    add(scan, "Office", -40, NivaloWifiScan::UNSUPPORTED);
    add(scan, std::string("tab\tname"), -40, NivaloWifiScan::OPEN);
    add(scan, std::string("del\x7f"), -40, NivaloWifiScan::OPEN);
    add(scan, std::string("bad\xc3"), -40, NivaloWifiScan::OPEN);
    add(scan, std::string("overlong\xc0\xaf"), -40, NivaloWifiScan::OPEN);
    add(scan, std::string("surrogate\xed\xa0\x80"), -40, NivaloWifiScan::OPEN);
    add(scan, std::string("c1\xc2\x85"), -40, NivaloWifiScan::OPEN);
    require(scan.count() == 0U, "a network a claim can't join, or a name that isn't printable UTF-8, was listed");
    add(scan, std::string(32U, 'x'), -40, NivaloWifiScan::PASSPHRASE);
    add(scan, "Kaffe \xe2\x98\x95 2G", -50, NivaloWifiScan::OPEN);
    add(scan, "quote\"back\\slash", -60, NivaloWifiScan::PASSPHRASE);
    require(scan.count() == 3U, "a joinable network was left out");
    require(strcmp(scan.at(1U)->ssid, "Kaffe \xe2\x98\x95 2G") == 0 && !scan.at(1U)->secure, "an open UTF-8 network wasn't kept as it is");
}

void mergesBySsid()
{
    NivaloWifiScan scan;
    add(scan, "Home", -80, NivaloWifiScan::OPEN);
    add(scan, "Lab", -60, NivaloWifiScan::PASSPHRASE);
    add(scan, "Home", -40, NivaloWifiScan::PASSPHRASE);
    add(scan, "Lab", -90, NivaloWifiScan::PASSPHRASE);
    require(scan.count() == 2U, "one SSID listed twice");
    require(strcmp(scan.at(0U)->ssid, "Home") == 0 && scan.at(0U)->rssi == -40 && scan.at(0U)->secure,
            "an SSID didn't keep its strongest signal, or lost that one of its access points asks for a password");
    require(strcmp(scan.at(1U)->ssid, "Lab") == 0 && scan.at(1U)->rssi == -60, "a weaker access point replaced a stronger one");
    require(scan.at(2U) == NULL, "an index past the list answered");
}

void keepsTheStrongest()
{
    NivaloWifiScan scan;
    for (int index = 0; index < 40; ++index)
        add(scan, "net" + std::to_string(index), -100 + (index * 37) % 60, NivaloWifiScan::PASSPHRASE);
    require(scan.count() == NivaloWifiScan::Capacity, "the list isn't full");
    for (size_t index = 1U; index < scan.count(); ++index)
        require(scan.at(index - 1U)->rssi >= scan.at(index)->rssi, "the list isn't strongest first");
    // Every network left out is weaker than every one listed.
    int weakestListed = scan.at(scan.count() - 1U)->rssi;
    for (int index = 0; index < 40; ++index)
    {
        const int rssi = -100 + (index * 37) % 60;
        bool listed = false;
        const std::string name = "net" + std::to_string(index);
        for (size_t at = 0U; at < scan.count(); ++at) listed = listed || name == scan.at(at)->ssid;
        require(listed || rssi <= weakestListed, "a stronger network was left out: " + name);
    }
    scan.clear();
    require(scan.count() == 0U && scan.at(0U) == NULL, "clear() kept networks");
}
} // namespace

int main()
{
    keepsJoinableNetworks();
    mergesBySsid();
    keepsTheStrongest();
    std::cout << "Wi-Fi scan: joinable networks only, one per SSID at its strongest, strongest first\n";
    return 0;
}
