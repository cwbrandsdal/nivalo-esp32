#ifndef NIVALO_STATION_H
#define NIVALO_STATION_H

#include <stdint.h>

// Whether the station can reach the network: joined to its access point and holding an address that isn't 0.0.0.0.
// The core's own flag for the address (WiFi.isConnected()) stays set up to two minutes after a lease ends, while the
// address itself is 0.0.0.0 at once, so both are asked. Nothing that needs the network (a name lookup, a connection)
// starts without it.
inline bool nivaloStationReachable(bool joined, uint32_t address)
{
    return joined && address != 0U;
}

// The same, of this board's station (NivaloStation.cpp).
bool nivaloStationUp();

#endif
