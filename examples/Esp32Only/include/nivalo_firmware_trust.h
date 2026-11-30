#pragma once

// Firmware signing trust anchors of this example: the SDK's release public keys
// (src/NivaloFirmwareTrust.h) of the environment platformio.ini selects (NIVALO_ENVIRONMENT_STAGING
// or NIVALO_ENVIRONMENT_PRODUCTION), as NIVALO_FIRMWARE_CURRENT_* and, during a rotation,
// NIVALO_FIRMWARE_PREVIOUS_*. main.cpp refuses to build a staging or production image without its
// anchor or with a reserved test- key ID. Keys are rotated in the SDK (README, "Firmware updates").

#include <NivaloFirmwareTrust.h>

#if defined(NIVALO_ENVIRONMENT_PRODUCTION) && defined(NIVALO_ENVIRONMENT_STAGING)
#error "Select one environment: NIVALO_ENVIRONMENT_PRODUCTION or NIVALO_ENVIRONMENT_STAGING"
#endif

// Both slots, current and previous, come from the SDK in a staging or production build: a key slot
// defined anywhere else (nivalo_config.h, a build flag) fails the build.
#if (defined(NIVALO_ENVIRONMENT_PRODUCTION) || defined(NIVALO_ENVIRONMENT_STAGING)) &&             \
    (defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) || defined(NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM) || \
     defined(NIVALO_FIRMWARE_PREVIOUS_KEY_ID) || defined(NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM))
#error "Staging and production trust anchors (current and previous) come from the SDK's NivaloFirmwareTrust.h only; remove the local key definitions"
#endif

#if defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_FIRMWARE_CURRENT_KEY_ID NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID
#define NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM
#if defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID)
#define NIVALO_FIRMWARE_PREVIOUS_KEY_ID NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID
#define NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM
#endif
#elif defined(NIVALO_ENVIRONMENT_STAGING)
#define NIVALO_FIRMWARE_CURRENT_KEY_ID NIVALO_TRUST_STAGING_CURRENT_KEY_ID
#define NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM
#if defined(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID)
#define NIVALO_FIRMWARE_PREVIOUS_KEY_ID NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID
#define NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM
#endif
#endif
