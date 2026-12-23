#ifndef NIVALO_SHA256_H
#define NIVALO_SHA256_H

#include <psa/crypto.h>
#include <stddef.h>
#include <stdint.h>

// SHA-256 through PSA Crypto: Mbed TLS 4 keeps its own SHA-256 functions private.
inline bool nivaloSha256(const void *data, size_t length, uint8_t digest[32])
{
    size_t written = 0U;
    return psa_crypto_init() == PSA_SUCCESS &&
           psa_hash_compute(PSA_ALG_SHA_256, static_cast<const uint8_t *>(data), length, digest, 32U, &written) ==
               PSA_SUCCESS &&
           written == 32U;
}

// A running SHA-256: update() for each part, then finish(). After a failed step every later one fails.
class NivaloSha256
{
public:
    NivaloSha256() : _operation(psa_hash_operation_init()), _ok(false)
    {
        _ok = psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&_operation, PSA_ALG_SHA_256) == PSA_SUCCESS;
    }
    ~NivaloSha256() { (void)psa_hash_abort(&_operation); }

    bool update(const void *data, size_t length)
    {
        _ok = _ok && psa_hash_update(&_operation, static_cast<const uint8_t *>(data), length) == PSA_SUCCESS;
        return _ok;
    }

    bool finish(uint8_t digest[32])
    {
        size_t written = 0U;
        _ok = _ok && psa_hash_finish(&_operation, digest, 32U, &written) == PSA_SUCCESS && written == 32U;
        return _ok;
    }

private:
    NivaloSha256(const NivaloSha256 &);
    NivaloSha256 &operator=(const NivaloSha256 &);

    psa_hash_operation_t _operation;
    bool _ok;
};

#endif
