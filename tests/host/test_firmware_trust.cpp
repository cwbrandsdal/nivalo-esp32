// Every firmware trust anchor the SDK ships (src/NivaloFirmwareTrust.h), current and previous, in
// every environment, is an ECDSA P-256 SubjectPublicKeyInfo the device's mbedtls accepts. A key it
// cannot parse would make a released image refuse every OTA update signed with it, so a malformed
// rotation key fails here instead of on the fleet.

#include "NivaloFirmwareTrust.h"

#include <mbedtls/ecp.h>
#include <mbedtls/pk.h>

#include <cstdio>
#include <cstring>
#include <set>
#include <string>

namespace
{
struct Anchor
{
    const char *name;
    const char *keyId;
    const char *pem;
};

const Anchor Anchors[] = {
    {"production current", NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID, NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM},
#if defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID)
    {"production previous", NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID, NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM},
#endif
    {"staging current", NIVALO_TRUST_STAGING_CURRENT_KEY_ID, NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM},
#if defined(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID)
    {"staging previous", NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID, NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM},
#endif
};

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
        ok = ec->grp.id == MBEDTLS_ECP_DP_SECP256R1 && mbedtls_ecp_check_pubkey(&ec->grp, &ec->Q) == 0;
    }
    mbedtls_pk_free(&key);
    return ok;
}
} // namespace

int main()
{
    int failures = 0;
    std::set<std::string> keyIds;
    for (const Anchor &anchor : Anchors)
    {
        if (!p256PublicKey(anchor.pem))
        {
            std::printf("FAIL %s key %s is not an ECDSA P-256 public key the device can parse\n", anchor.name, anchor.keyId);
            failures++;
        }
        if (!keyIds.insert(anchor.keyId).second)
        {
            std::printf("FAIL key ID %s appears twice\n", anchor.keyId);
            failures++;
        }
    }
    // The check itself: a damaged key is refused.
    std::string damaged = NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM;
    damaged[60] = damaged[60] == 'A' ? 'B' : 'A';
    if (p256PublicKey(damaged.c_str()) || p256PublicKey("-----BEGIN PUBLIC KEY-----\nAA==\n-----END PUBLIC KEY-----\n"))
    {
        std::printf("FAIL a damaged key parses\n");
        failures++;
    }
    if (failures != 0) return 1;
    std::printf("%u firmware trust anchors are P-256 public keys\n", static_cast<unsigned>(sizeof(Anchors) / sizeof(Anchors[0])));
    return 0;
}
