#include "NivaloClaimKey.h"

#include <mbedtls/base64.h>
#include <stdint.h>

#include "NivaloSha256.h"

NivaloClaimKey::NivaloClaimKey() : _ready(false) { mbedtls_pk_init(&_pk); }

NivaloClaimKey::~NivaloClaimKey() { mbedtls_pk_free(&_pk); }

bool NivaloClaimKey::generate()
{
    if (_ready) return false;
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attributes, 256U);
    // Exported once, into the PK context that writes the PEM text and signs.
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    // The PK context gets a copy of its own; the PSA key is destroyed right after, whatever happened.
    mbedtls_svc_key_id_t id = MBEDTLS_SVC_KEY_ID_INIT;
    const bool made = psa_crypto_init() == PSA_SUCCESS && psa_generate_key(&attributes, &id) == PSA_SUCCESS;
    _ready = made && mbedtls_pk_copy_from_psa(id, &_pk) == 0;
    if (made) (void)psa_destroy_key(id);
    psa_reset_key_attributes(&attributes);
    if (!_ready)
    {
        mbedtls_pk_free(&_pk);
        mbedtls_pk_init(&_pk);
    }
    return _ready;
}

bool NivaloClaimKey::publicPem(unsigned char *out, size_t size)
{
    return _ready && out != NULL && mbedtls_pk_write_pubkey_pem(&_pk, out, size) == 0;
}

bool NivaloClaimKey::privatePem(unsigned char *out, size_t size)
{
    return _ready && out != NULL && mbedtls_pk_write_key_pem(&_pk, out, size) == 0;
}

bool NivaloClaimKey::signBase64(const void *message, size_t length, unsigned char *out, size_t size)
{
    uint8_t hash[32];
    unsigned char der[80];
    size_t derLength = 0U, written = 0U;
    const bool signedIt = _ready && out != NULL && nivaloSha256(message, length, hash) &&
                          mbedtls_pk_sign(&_pk, MBEDTLS_MD_SHA256, hash, sizeof(hash), der, sizeof(der), &derLength) == 0 &&
                          mbedtls_base64_encode(out, size, &written, der, derLength) == 0 && written < size;
    if (signedIt) out[written] = '\0';
    return signedIt;
}
