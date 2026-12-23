#pragma once

// The service task's wake-up on the virtual board (README, "Virtual board"): there the service waits for work
// instead of ticking at 1 kHz, which would cost a host system call each time under gVisor, so whatever gives it
// work (an outbox record, a handler's result, a log line) wakes it. On a board it is nothing.
// NIVALO_VIRTUAL_READING: a reading the reporter took, at its call, for the virtual board's checks (a reading
// leaves in a batch up to 5 s later). On a board it is nothing.
#if defined(NIVALO_VIRTUAL_BOARD)
#include <NivaloVirtualBoard.h>
#define NIVALO_SERVICE_WAKE() nivaloServiceWake()
#define NIVALO_VIRTUAL_READING(name, value, raw, utcMs) nivaloVirtualReading((name), (value), (raw), (utcMs))
#else
#define NIVALO_SERVICE_WAKE() ((void)0)
#define NIVALO_VIRTUAL_READING(name, value, raw, utcMs) ((void)0)
#endif
