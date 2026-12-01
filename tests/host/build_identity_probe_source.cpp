// The link probes' identity file (link_must_fail.cmake): rendered for whatever environment its own flags
// name, as a correctly rendered file in a project with that environment flag is (#95). The probes
// then give the SDK's side another environment, or none, or a second identity.
#if defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION 1
#elif defined(NIVALO_ENVIRONMENT_STAGING)
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 1
#endif
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 2147483647
#define NIVALO_IOT_FIRMWARE_VERSION "1.2.0"
#include <NivaloBuildIdentity.h>
