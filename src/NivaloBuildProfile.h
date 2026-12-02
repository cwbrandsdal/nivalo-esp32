#ifndef NIVALO_BUILD_PROFILE_H
#define NIVALO_BUILD_PROFILE_H

#include "NivaloCredentials.h"
#include "NivaloDevice.h"
#include "NivaloProvisioning.h"

// SDK settings from this build's profile (NivaloBuildConfig.h, README "Build profile"): the
// environment, firmware trust and board come from the project-wide build flags, and the firmware
// identity from them or from the project's src/nivalo_build_identity.cpp (NivaloBuildIdentity.h),
// resolved inside the SDK, so nothing in the sketch can disagree with the image descriptor.
// Settings the profile does not cover keep their values.

// Claim URL of the environment, hardware name, firmware version and plain-NVS policy; no setup button
// (the sketch opts in) and no local developer fixture.
void nivaloApplyBuildProfile(NivaloProvisioningConfig &config);

// The claimed identity's MQTT session over TLS, with the environment's API origin and firmware
// signing keys, the firmware version and the hardware name; the SDK's status pixel stays off unless
// the build names it (NIVALO_BUILD_STATUS_PIXEL). The settings point into credentials, which must
// stay unchanged while the device runs.
void nivaloApplyBuildProfile(NivaloDeviceConfig &config, const NivaloRuntimeCredentials &credentials);

#endif
