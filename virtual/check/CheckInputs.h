// What the virtual board takes from outside (NivaloVirtualBoard.h, "Inputs" and "Wiring"; README, "Inputs"): the
// chip's own refusals of a checks file, a device run's wiring, the inputs that come over the board channel while it
// runs, and what keeps them across a restart. The sensor models are check mode's (CheckWire.cpp, CheckChips.cpp,
// CheckPins.cpp), in a device run on the board's clock.
#ifndef NIVALO_CHECK_INPUTS_H
#define NIVALO_CHECK_INPUTS_H

#include <stddef.h>
#include <stdint.h>

#include <string>

namespace nivalo_check
{
struct File;
}

// Held across every entry into the sensor models in a device run, whose tasks are threads and whose inputs are
// applied on the board channel's thread: a bus transaction, a 1-Wire reset or slot, a read or a change of a sensor's
// pin, a sensor placed and a field's new value. It re-enters. Check mode runs every task on one thread, where it isn't
// taken: a check stays as it was.
class NivaloSensorsGuard
{
public:
    NivaloSensorsGuard();
    ~NivaloSensorsGuard();
    NivaloSensorsGuard(const NivaloSensorsGuard &) = delete;
    NivaloSensorsGuard &operator=(const NivaloSensorsGuard &) = delete;

private:
    bool _held;
};

// The chip the board is, in the words the console uses ("ESP32-C3").
const char *nivaloCheckChipName();
// What only the chip can tell of a file's sensor, start, set, release and pin lines: its pins, which of them can be
// outputs, which have an ADC. False, with the line and the words, for the first line it refuses.
bool nivaloCheckChipAllows(const nivalo_check::File &file, int *line, std::string *why);

// A device run before setup(): the wiring's sensors placed (NIVALO_VIRTUAL_WIRING), and its start values applied, or,
// after a restart, the inputs' last values the run's memory kept. Once per start, whichever comes first: main(), or an
// input that comes sooner.
void nivaloInputsStart();
// An 'I' record's payload: the 'O' payload that answers it, or "" when it gets no answer. The board channel's thread
// calls it.
std::string nivaloInputsReceive(const uint8_t *payload, size_t length);

#endif
