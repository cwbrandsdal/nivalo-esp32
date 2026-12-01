// The build profile's out-of-line definitions (NivaloBuildConfig.h). With NIVALO_IDENTITY_SOURCE=1
// NivaloBuild::claimUrlAllowed() is defined here and nowhere else, with the SDK's own flags, and binds every
// claim path to the identity's environment. A build from flags has the header's inline definition, as
// before, and nothing here.
#include "NivaloBuildConfig.h"

#if defined(NIVALO_IDENTITY_SOURCE)
// The header's rule for a build from flags, and the binding to the identity (NIVALO_BUILD_IDENTITY_FUNCTION).
bool NivaloBuild::claimUrlAllowed(const char *claimUrl)
{
    (void)NIVALO_BUILD_IDENTITY_FUNCTION();
    char origin[NivaloUrlOriginCapacity];
    char expected[NivaloUrlOriginCapacity];
    if (!nivaloUrlOrigin(claimUrl, origin, sizeof(origin))) return false;
#if NIVALO_BUILD_RELEASE_PROFILE
    return nivaloUrlOrigin(NIVALO_BUILD_API_ORIGIN, expected, sizeof(expected)) && strcmp(origin, expected) == 0;
#else
    (void)expected;
    return true;
#endif
}
#endif
