#ifndef NIVALO_WIPE_H
#define NIVALO_WIPE_H

// Overwrites secret bytes (credentials, a claim response, a setup code) before they are let go, in a
// way the compiler can't drop as a dead store: a plain memset() right before delete[] or the end of
// a buffer's life may be removed. The device uses mbedtls_platform_zeroize(); the host tests a
// volatile loop.

#include <stddef.h>

#if defined(ARDUINO)
#include <mbedtls/platform_util.h>
inline void nivaloWipe(void *bytes, size_t length) { mbedtls_platform_zeroize(bytes, length); }
#else
inline void nivaloWipe(void *bytes, size_t length)
{
    volatile unsigned char *wipe = static_cast<volatile unsigned char *>(bytes);
    for (size_t index = 0U; index < length; ++index) wipe[index] = 0U;
}
#endif

#endif
