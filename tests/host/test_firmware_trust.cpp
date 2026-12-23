// Every firmware trust anchor the SDK ships (src/NivaloFirmwareTrust.cpp), current and previous,
// in every environment, is an ECDSA P-256 SubjectPublicKeyInfo the device's mbedtls accepts. A key
// it cannot parse would make a released image refuse every OTA update signed with it, so a
// malformed rotation key fails here instead of on the fleet.

#include "NivaloFirmwareTrust.h"

#include <mbedtls/ecp.h>
#include <mbedtls/pk.h>

#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace
{
struct Anchor
{
    std::string name;
    const char *keyId;
    const char *pem;
};

std::vector<Anchor> anchors()
{
    std::vector<Anchor> all;
    for (int production = 0; production < 2; ++production)
    {
        size_t count = 0U;
        const NivaloFirmwareSigningKey *keys = nivaloFirmwareTrust(production != 0, &count);
        for (size_t index = 0U; index < count; ++index)
        {
            all.push_back(Anchor{std::string(production ? "production " : "staging ") + (index == 0U ? "current" : "previous"),
                                 keys[index].keyId, keys[index].publicKeyPem});
        }
    }
    return all;
}

bool p256PublicKey(const char *pem)
{
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    // The length includes the terminator, as mbedtls requires for PEM.
    bool ok = mbedtls_pk_parse_public_key(&key, reinterpret_cast<const unsigned char *>(pem), std::strlen(pem) + 1U) == 0 &&
              mbedtls_pk_get_type(&key) == MBEDTLS_PK_ECKEY;
    if (ok)
    {
        const mbedtls_ecp_keypair *ec = mbedtls_pk_ec(key);
        ok = mbedtls_ecp_keypair_get_group_id(ec) == MBEDTLS_ECP_DP_SECP256R1 &&
             mbedtls_ecp_check_pubkey(&ec->MBEDTLS_PRIVATE(grp), &ec->MBEDTLS_PRIVATE(Q)) == 0;
    }
    mbedtls_pk_free(&key);
    return ok;
}
} // namespace

int main()
{
    int failures = 0;
    std::set<std::string> keyIds;
    const std::vector<Anchor> all = anchors();
    for (const Anchor &anchor : all)
    {
        if (!p256PublicKey(anchor.pem))
        {
            std::printf("FAIL %s key %s is not an ECDSA P-256 public key the device can parse\n", anchor.name.c_str(), anchor.keyId);
            failures++;
        }
        if (!keyIds.insert(anchor.keyId).second)
        {
            std::printf("FAIL key ID %s appears twice\n", anchor.keyId);
            failures++;
        }
    }
    // The check itself: a damaged key is refused.
    std::string damaged = all.front().pem;
    damaged[60] = damaged[60] == 'A' ? 'B' : 'A';
    if (p256PublicKey(damaged.c_str()) || p256PublicKey("-----BEGIN PUBLIC KEY-----\nAA==\n-----END PUBLIC KEY-----\n"))
    {
        std::printf("FAIL a damaged key parses\n");
        failures++;
    }
    if (failures != 0) return 1;
    if (all.size() < 2U) return 1;
    std::printf("%u firmware trust anchors are P-256 public keys\n", static_cast<unsigned>(all.size()));
    return 0;
}
