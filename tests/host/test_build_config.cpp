// The build profile accepts at compile time exactly the firmware text and product IDs the device
// accepts at runtime: a version label, hardware name or product ID that NivaloBuildConfig.h lets
// through must not make NivaloDevice::begin() refuse to start, nor the OTA path refuse the image.
// Compares NivaloBuild::isText and isUuid with nivaloIsText and nivaloIsUuid (NivaloWire), on every
// string of up to three bytes and on four-byte strings over the UTF-8 boundary bytes.

#include "NivaloBuildConfig.h"
#include "NivaloWire.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace
{
int failures = 0;

void check(const unsigned char *bytes, size_t length, size_t maxBytes)
{
    const char *text = reinterpret_cast<const char *>(bytes);
    // A compile-time literal keeps a NUL byte, which the device (strlen) would cut off: refused.
    const bool expected =
        std::memchr(bytes, 0, length) == NULL && nivaloIsText(std::string(text, length).c_str(), maxBytes);
    if (NivaloBuild::isText(text, length, maxBytes) != expected && failures++ < 20)
    {
        std::printf("FAIL text of %u bytes:", static_cast<unsigned>(length));
        for (size_t i = 0; i < length; i++)
        {
            std::printf(" %02x", bytes[i]);
        }
        std::printf(" (device %s it)\n", expected ? "accepts" : "refuses");
    }
}

void checkUuid(const std::string &value)
{
    if (NivaloBuild::isUuid(value.c_str(), value.size()) != nivaloIsUuid(value.c_str()) && failures++ < 20)
    {
        std::printf("FAIL UUID %s\n", value.c_str());
    }
}
} // namespace

int main()
{
    unsigned char bytes[4];
    for (unsigned a = 0; a < 256U; a++)
    {
        bytes[0] = static_cast<unsigned char>(a);
        check(bytes, 1U, 64U);
        for (unsigned b = 0; b < 256U; b++)
        {
            bytes[1] = static_cast<unsigned char>(b);
            check(bytes, 2U, 64U);
            for (unsigned c = 0; c < 256U; c++)
            {
                bytes[2] = static_cast<unsigned char>(c);
                check(bytes, 3U, 64U);
            }
        }
    }
    static const unsigned char Boundaries[] = {0x00, 0x1F, 0x20, 0x41, 0x7E, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0,
                                               0xBF, 0xC0, 0xC1, 0xC2, 0xDF, 0xE0, 0xED, 0xEF, 0xF0, 0xF4, 0xF5, 0xFF};
    for (unsigned a = 0; a < 256U; a++)
    {
        for (unsigned char b : Boundaries)
        {
            for (unsigned char c : Boundaries)
            {
                for (unsigned char d : Boundaries)
                {
                    const unsigned char sequence[4] = {static_cast<unsigned char>(a), b, c, d};
                    check(sequence, 4U, 64U);
                }
            }
        }
    }
    const std::string full(64U, 'v');
    check(reinterpret_cast<const unsigned char *>(full.c_str()), 64U, 64U);
    check(reinterpret_cast<const unsigned char *>((full + "v").c_str()), 65U, 64U);

    const std::string uuid = "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c";
    checkUuid(uuid);
    checkUuid("00000000-0000-0000-0000-000000000000");
    checkUuid("00000000-0000-0000-0000-000000000001");
    checkUuid(uuid.substr(1));
    checkUuid(uuid + "0");
    for (size_t position = 0; position < uuid.size(); position++)
    {
        for (unsigned value = 1; value < 256U; value++)
        {
            std::string mutated = uuid;
            mutated[position] = static_cast<char>(value);
            checkUuid(mutated);
        }
    }

    if (failures != 0)
    {
        std::printf("%d mismatches\n", failures);
        return 1;
    }
    std::printf("build profile text and UUID rules match the device's\n");
    return 0;
}
