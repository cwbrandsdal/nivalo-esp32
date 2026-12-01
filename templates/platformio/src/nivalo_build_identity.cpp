// This build's identity (README, "Build identity"): the product it updates and its security version,
// both or neither (an image that installs over USB only), and its version label (0.0.0-dev without
// one). Rendering the project writes this file; everything else builds the same for every release.
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 1
#include <NivaloBuildIdentity.h>
