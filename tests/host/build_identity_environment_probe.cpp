// The SDK's side of the identity's link-time environment binding (NivaloBuildConfig.h,
// NIVALO_BUILD_IDENTITY_FUNCTION): compiled with its own environment flag, it reads the version label
// as NivaloBuildProfile.cpp does, or (NIVALO_PROBE_CLAIM_ONLY) only checks a claim URL, or
// (NIVALO_PROBE_PROVISIONING) binds the claim path and checks a claim URL as NivaloProvisioning does, or
// (NIVALO_PROBE_EMPTY) is a sketch that never reaches the SDK. link_must_fail.cmake links it with an
// identity of another environment, with none and with two, and with one of its own.
#include "NivaloBuildConfig.h"

int main()
{
#if defined(NIVALO_PROBE_EMPTY)
    return 0;
#elif defined(NIVALO_PROBE_PROVISIONING)
    // NivaloProvisioning::begin().
    (void)NIVALO_BUILD_IDENTITY_FUNCTION();
    return NivaloBuild::claimUrlAllowed(NIVALO_BUILD_CLAIM_URL) ? 0 : 1;
#elif defined(NIVALO_PROBE_CLAIM_ONLY)
    return NivaloBuild::claimUrlAllowed(NIVALO_BUILD_CLAIM_URL) ? 0 : 1;
#else
    return NIVALO_BUILD_FIRMWARE_VERSION[0] != '\0' ? 0 : 1;
#endif
}
