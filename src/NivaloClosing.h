#ifndef NIVALO_CLOSING_H
#define NIVALO_CLOSING_H

// Before a planned restart (after an update, or going back): what the sketch was told is kept stays kept (#172).
// After the sketch's own last word (the update's RESTARTING callback), its reports close (the starter API's closing
// flag: from here they return false), then what its outbox couldn't deliver and the readings queued for flash go to
// the store; a moment for a report that passed the check just before the close, and the same once more. Then the end
// (NivaloDevice::shutdown()) and the restart. Arduino-free: the device gives it its steps.

struct NivaloClosing
{
    // The starter API's service (NivaloDevice::closeBeforeRestart()): its reports close; what its outbox holds goes
    // to the store. NULL for the device used directly.
    void (*close)(void *context) = nullptr;
    void (*keep)(void *context) = nullptr;
    void *context = nullptr;
};

// settle: the readings queued for flash into the log (NivaloSpool::settle()); pause: the moment between the rounds.
template <typename Settle, typename Pause>
void nivaloCloseAndKeep(const NivaloClosing &closing, Settle settle, Pause pause)
{
    if (closing.close != nullptr) closing.close(closing.context);
    for (int round = 0; round < 2; ++round)
    {
        if (round == 1) pause();
        if (closing.keep != nullptr) closing.keep(closing.context);
        settle();
    }
}

#endif
