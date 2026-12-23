// The claim's key (src/NivaloClaimKey.cpp), for verify_claim_key.py: two keys, each with its public and private PEM
// text and its signature of a fixed text, printed for an independent implementation to check. Also here: a key that
// was never made, a second generate() and a buffer too small write nothing usable.

#include "NivaloClaimKey.h"

#include <cstdio>
#include <cstring>

namespace
{
const char Text[] = "NIVALO-DEVICE-CLAIM-V1\nattempt\ncode\nhardware\nnonce\ncredential\n";
}

int main()
{
    for (int index = 0; index < 2; ++index)
    {
        NivaloClaimKey key;
        unsigned char publicPem[512], privatePem[512], signature[128];
        if (!key.generate() || !key.publicPem(publicPem, sizeof(publicPem)) ||
            !key.privatePem(privatePem, sizeof(privatePem)) || !key.signBase64(Text, sizeof(Text) - 1U, signature, sizeof(signature)))
        {
            std::printf("FAILED: key %d\n", index);
            return 1;
        }
        if (key.generate())
        {
            std::printf("FAILED: a second key in the same object\n");
            return 1;
        }
        unsigned char tooSmall[8];
        if (key.signBase64(Text, sizeof(Text) - 1U, tooSmall, sizeof(tooSmall)) || key.publicPem(tooSmall, sizeof(tooSmall)))
        {
            std::printf("FAILED: a signature or key in 8 bytes\n");
            return 1;
        }
        std::printf("key %d\n%s%ssignature %s\n", index, reinterpret_cast<const char *>(publicPem),
                    reinterpret_cast<const char *>(privatePem), reinterpret_cast<const char *>(signature));
    }
    NivaloClaimKey none;
    unsigned char out[512];
    if (none.publicPem(out, sizeof(out)) || none.privatePem(out, sizeof(out)) || none.signBase64(Text, 1U, out, sizeof(out)))
    {
        std::printf("FAILED: a key that was never made\n");
        return 1;
    }
    std::printf("text %s", Text);
    return 0;
}
