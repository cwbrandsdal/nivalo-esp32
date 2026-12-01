// The running image's identity, read from its own image descriptor (specs/cloud-mqtt-v1.1.md sections
// 11.2-11.4). NivaloBuildIdentity.h defines the descriptor and its layout:
//
//   - here, from the project-wide build flags, both or neither (NivaloBuildConfig.h checks them):
//       -DNIVALO_PRODUCT_ID=\"<product UUID>\"   staging and production use different product IDs
//       -DNIVALO_SECURITY_VERSION=<1..2147483647> raise it with every release
//   - or, with NIVALO_IDENTITY_SOURCE=1 (the starter template), in the project's generated
//     src/nivalo_build_identity.cpp, so this file compiles the same for every build.
// Without a product ID every OTA job is rejected.

#include "NivaloOtaPolicy.h"

#if !defined(NIVALO_IDENTITY_SOURCE)
#define NIVALO_IDENTITY_FROM_BUILD_FLAGS 1
#include "NivaloBuildIdentity.h"
#endif

const NivaloImageIdentity &nivaloRunningImageIdentity()
{
    static NivaloImageIdentity identity;
    static bool loaded = false;
    if (!loaded)
    {
        // Read through the scanner so the running identity and a downloaded image's identity
        // are decoded by the same code.
        NivaloImageDescriptorScanner scanner;
        scanner.update(nivaloRunningImageDescriptorBytes(), NivaloImageDescriptorBytes);
        if (!scanner.identity(&identity))
        {
            identity = NivaloImageIdentity();
        }
        loaded = true;
    }
    return identity;
}
