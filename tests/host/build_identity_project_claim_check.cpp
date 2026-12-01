// A project file that defines the SDK's claim check itself (link_must_fail.cmake, PROJECT_CLAIM_CHECK), compiled
// as a sketch file with the identity's flags. With NIVALO_IDENTITY_SOURCE=1 it can't unbind the claim path:
// NivaloProvisioning binds it to the identity's environment itself.
#include "NivaloBuildConfig.h"

bool NivaloBuild::claimUrlAllowed(const char *claimUrl)
{
    return claimUrl != NULL;
}
