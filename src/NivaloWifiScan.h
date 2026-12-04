#ifndef NIVALO_WIFI_SCAN_H
#define NIVALO_WIFI_SCAN_H

// The networks nivalo.cli.wifi-scan.v1 reports (#115), without Arduino so the host tests run it: what
// a scan found, kept as a short list a person can choose from.
//
// - Only networks a claim can join: a visible SSID of 1 to 32 bytes that is printable UTF-8 (no
//   control characters, no malformed sequences, so the reply is plain JSON a client shows as it is),
//   open, or protected by a passphrase the stock core can join with: WPA2 or WPA3 personal (its
//   minimum security for a password is WPA2-PSK). WEP, WPA-only, enterprise and the other modes are
//   left out: choosing one of them could never work.
// - One entry per SSID, with its strongest signal; secure when any of its access points asks for a
//   password.
// - Strongest first, at most Capacity entries.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

class NivaloWifiScan
{
public:
    static const size_t Capacity = 16U;
    static const size_t MaxSsidBytes = 32U;

    // How an access point is protected, as a claim could join it: open, a WPA2/WPA3 passphrase, or not
    // at all (NivaloProvisioning maps the scan's authentication mode).
    enum Security
    {
        OPEN,
        PASSPHRASE,
        UNSUPPORTED
    };

    struct Network
    {
        char ssid[MaxSsidBytes + 1U];
        int rssi;
        bool secure;
    };

    void clear() { _count = 0U; }
    size_t count() const { return _count; }
    const Network *at(size_t index) const { return index < _count ? &_networks[index] : NULL; }

    // One access point the scan found: its SSID (length bytes, not NUL-terminated), signal and
    // security. Kept when a claim could join it, merged with its SSID's entry, or dropped when the
    // list is full of stronger ones.
    void add(const char *ssid, size_t length, int rssi, Security security)
    {
        if (ssid == NULL || length == 0U || length > MaxSsidBytes || security == UNSUPPORTED ||
            !printableUtf8(ssid, length))
            return;
        const bool secure = security != OPEN;
        for (size_t index = 0U; index < _count; ++index)
        {
            Network &known = _networks[index];
            if (strlen(known.ssid) != length || memcmp(known.ssid, ssid, length) != 0) continue;
            known.secure = known.secure || secure;
            if (rssi > known.rssi)
            {
                known.rssi = rssi;
                sortUp(index);
            }
            return;
        }
        size_t at = _count;
        if (_count == Capacity)
        {
            // Full: the new one replaces the weakest when it is stronger.
            if (rssi <= _networks[Capacity - 1U].rssi) return;
            at = Capacity - 1U;
        }
        else
        {
            ++_count;
        }
        Network &added = _networks[at];
        memcpy(added.ssid, ssid, length);
        added.ssid[length] = '\0';
        added.rssi = rssi;
        added.secure = secure;
        sortUp(at);
    }

    // Printable UTF-8: well-formed sequences of at most 4 bytes, no C0 or C1 control characters and no
    // DEL. Surrogates and overlong forms are malformed.
    static bool printableUtf8(const char *text, size_t length)
    {
        const uint8_t *bytes = reinterpret_cast<const uint8_t *>(text);
        for (size_t index = 0U; index < length;)
        {
            const uint8_t lead = bytes[index];
            if (lead < 0x80U)
            {
                if (lead < 0x20U || lead == 0x7fU) return false;
                ++index;
                continue;
            }
            size_t extra;
            uint32_t point;
            if (lead >= 0xc2U && lead <= 0xdfU)
            {
                extra = 1U;
                point = lead & 0x1fU;
            }
            else if (lead >= 0xe0U && lead <= 0xefU)
            {
                extra = 2U;
                point = lead & 0x0fU;
            }
            else if (lead >= 0xf0U && lead <= 0xf4U)
            {
                extra = 3U;
                point = lead & 0x07U;
            }
            else
            {
                return false;
            }
            if (length - index <= extra) return false;
            for (size_t next = 1U; next <= extra; ++next)
            {
                const uint8_t follow = bytes[index + next];
                if ((follow & 0xc0U) != 0x80U) return false;
                point = (point << 6) | (follow & 0x3fU);
            }
            const uint32_t smallest = extra == 1U ? 0x80U : extra == 2U ? 0x800U : 0x10000U;
            if (point < smallest || point > 0x10ffffU || (point >= 0xd800U && point <= 0xdfffU) ||
                (point >= 0x80U && point <= 0x9fU))
                return false;
            index += extra + 1U;
        }
        return true;
    }

private:
    // Moves the entry at index up past every weaker one before it.
    void sortUp(size_t index)
    {
        while (index > 0U && _networks[index].rssi > _networks[index - 1U].rssi)
        {
            const Network moved = _networks[index];
            _networks[index] = _networks[index - 1U];
            _networks[index - 1U] = moved;
            --index;
        }
    }

    Network _networks[Capacity] = {};
    size_t _count = 0U;
};

#endif
