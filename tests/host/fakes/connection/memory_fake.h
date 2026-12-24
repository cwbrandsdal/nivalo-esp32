// The host's numbers for NivaloMemory.h, as a test sets them (connection_fakes.cpp).
#ifndef NIVALO_HOST_FAKE_MEMORY_H
#define NIVALO_HOST_FAKE_MEMORY_H

#include "NivaloMemory.h"

namespace memoryfake
{
// What nivaloMemory() gives.
extern NivaloMemory memory;
// While set, each nivaloFailedAllocations() finds one more failure than the last: an allocation fails during a try.
extern bool failing;
} // namespace memoryfake

#endif
