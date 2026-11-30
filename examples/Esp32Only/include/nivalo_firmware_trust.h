#pragma once

// Firmware signing trust of this example. A staging or production build (NIVALO_ENVIRONMENT_STAGING
// or NIVALO_ENVIRONMENT_PRODUCTION in platformio.ini) trusts the SDK's release keys of that
// environment (nivaloBuildFirmwareTrust(), src/NivaloFirmwareTrust.cpp) and no key of its own. A
// developer build without an environment may define NIVALO_FIRMWARE_CURRENT_* and, during a
// rotation, NIVALO_FIRMWARE_PREVIOUS_* in nivalo_config.h; main.cpp refuses a reserved test- key ID.
// Keys are rotated in the SDK (README, "Firmware updates").

#include <NivaloFirmwareTrust.h>

#if defined(NIVALO_ENVIRONMENT_PRODUCTION) && defined(NIVALO_ENVIRONMENT_STAGING)
#error "Select one environment: NIVALO_ENVIRONMENT_PRODUCTION or NIVALO_ENVIRONMENT_STAGING"
#endif

// Both slots, current and previous, come from the SDK in a staging or production build: a key slot
// defined anywhere else (nivalo_config.h, a build flag) fails the build.
#if (defined(NIVALO_ENVIRONMENT_PRODUCTION) || defined(NIVALO_ENVIRONMENT_STAGING)) &&             \
    (defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) || defined(NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM) || \
     defined(NIVALO_FIRMWARE_PREVIOUS_KEY_ID) || defined(NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM))
#error "Staging and production trust anchors (current and previous) come from the SDK (NivaloFirmwareTrust.cpp) only; remove the local key definitions"
#endif
