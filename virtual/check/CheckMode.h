// The virtual board's check mode (README, "Checks"): chosen when the program starts, by NIVALO_VIRTUAL_CHECKS naming
// a checks file (Nivalo Build: /in/checks.txt, beside the identity). The board's stand-ins ask nivaloCheckMode() and
// then, instead of the host's threads and clock:
// - Time is the sketch's own: it starts at 0 and moves only when every task waits (a delay, the end of a round of
//   loop(), the service's idle wait), to the next moment anything is due. millis(), micros(), delay(),
//   esp_timer_get_time() and the time of day follow it.
// - Tasks run one at a time on one thread, in turn: Arduino's loop task, the SDK's service task and esp_timer's task,
//   as coroutines. esp_timer's task runs every timer's callback at its time, the sketch's own timers' too: the clock
//   never moves past a timer that is due, unless a callback before it is still waiting. A task of the sketch's own or
//   an interrupt ends the check.
// - The connection to Nivalo is a stand-in inside the program (CheckNivalo.cpp); no socket can be opened.
// - The checker (CheckRun.h) gets every pin change, sensor read, report and call answer, and its results leave on
//   the board channel ('C' records, NivaloVirtualBoard.h).
// Nothing here is in a board's image: the virtual board is Linux code.
#ifndef NIVALO_CHECK_MODE_H
#define NIVALO_CHECK_MODE_H

#include <stddef.h>
#include <stdint.h>

#include <string>

struct NivaloVirtualTask;

namespace nivalo_check
{
struct Reported;
}

bool nivaloCheckMode();
// The sketch's time, in microseconds.
uint64_t nivaloCheckNow();
// The same for a model that reads it on the sketch's behalf (a pin's level): a read that is never a wait, which
// nivaloCheckNow()'s reads become after a thousand while the clock stands still.
uint64_t nivaloCheckTime();
// The time of day of the sketch's time 0, Unix microseconds (2026-01-01T00:00:00Z): the same in every run.
static const int64_t NivaloCheckEpochUs = 1767225600LL * 1000000LL;

// The calling task waits that long (0: lets the others have their turn at this moment first).
void nivaloCheckSleep(uint64_t us);
// The service's idle wait: until nivaloCheckWake() or maxUs pass.
void nivaloCheckIdle(uint64_t maxUs);
void nivaloCheckWake();
// A FreeRTOS task: false when it isn't one check mode runs (the run then ends, saying why).
bool nivaloCheckSpawn(NivaloVirtualTask *task, void (*code)(void *), void *parameters);
// The calling task ends (vTaskDelete of itself).
[[noreturn]] void nivaloCheckEndTask();
// Something check mode can't follow: every line not decided is notChecked, with these words, and the program ends.
// Before the check begins (a global object's constructor) it returns: the check then ends as it begins, with the
// first such words.
void nivaloCheckCannot(const std::string &seen);
// The board restarts (ESP.restart(), the watchdog): the check ends there.
[[noreturn]] void nivaloCheckRestart(const char *reason);
// main() in check mode: reads the file, runs setup() and loop() and the SDK until every line is decided.
[[noreturn]] void nivaloCheckMain();

// What the board saw, for the checker.
void nivaloCheckPinShown(int pin, uint8_t mode, uint32_t value);
void nivaloCheckSensorRead(const char *sensor);
void nivaloCheckReport(const std::string &name, const nivalo_check::Reported &value, int64_t utcUs);
void nivaloCheckCallAnswered(int callLine, bool succeeded, const std::string &why);

// The inputs the file gives the board.
bool nivaloCheckDriven(int pin, bool *high);
bool nivaloCheckMillivolts(int pin, uint16_t *millivolts);
#endif
