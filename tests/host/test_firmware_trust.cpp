// Every firmware trust anchor the SDK ships (src/NivaloFirmwareTrust.cpp), current and previous,
// in every environment, is an ECDSA P-256 SubjectPublicKeyInfo the device's mbedtls accepts. A key
// it cannot parse would make a released image refuse every OTA update signed with it, so a
// malformed rotation key fails here instead of on the fleet.

#include "NivaloFirmwareTrust.h"

#include <mbedtls/pk.h>
#include <psa/crypto.h>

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
    // Parsing checks the point is on the curve; the key's PSA type and size say it is P-256.
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    const bool ok = mbedtls_pk_parse_public_key(&key, reinterpret_cast<const unsigned char *>(pem), std::strlen(pem) + 1U) == 0 &&
                    mbedtls_pk_get_psa_attributes(&key, PSA_KEY_USAGE_VERIFY_HASH, &attributes) == 0 &&
                    psa_get_key_type(&attributes) == PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1) &&
                    psa_get_key_bits(&attributes) == 256U;
    psa_reset_key_attributes(&attributes);
    mbedtls_pk_free(&key);
    return ok;
}
} // namespace

int main()
{
    if (psa_crypto_init() != PSA_SUCCESS)
    {
        std::printf("FAIL PSA Crypto did not start\n");
        return 1;
    }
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
