// The build profile's out-of-line definitions (NivaloBuildConfig.h). With NIVALO_IDENTITY_SOURCE=1
// NivaloBuild::claimUrlAllowed() is defined here once, with the SDK's own flags, and binds every claim
// path to the identity's environment; a build from flags defines it inline instead, as before.
#define NIVALO_CLAIM_CHECK_DEFINITION 1
#include "NivaloBuildConfig.h"
