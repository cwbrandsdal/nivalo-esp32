#include "NivaloStation.h"

#include <WiFi.h>

bool nivaloStationUp()
{
    // The address as the station holds it now, not the core's flag for it.
    return nivaloStationReachable(WiFi.isConnected(), (uint32_t)WiFi.localIP());
}
