#include "NivaloDevice.h"

// PubSubClient hands over its own buffer and reuses it as soon as the callback returns. The
// downlink is scanned, fingerprinted and copied here, inside the callback, and executed later
// from loop(): the executor never runs inside PubSubClient and the PUBACK goes out at once.
void NivaloDevice::mqttCallback(char *topic, byte *message, unsigned int length)
{
    // A message from the server (section 8.5): after wait the next sleep poll waits for 5 s without one, and every
    // wait for Nivalo counts from the last one.
    _sleep.downlink(monotonicUs() / 1000LL);
    // v1.2's x/down: a welcome is copied out the same way and handled by processWelcome(), a receipt for stored
    // readings by processSaved(); a set is checked here, while its names and texts are in the buffer
    // (receiveSettings()).
    if (topic != NULL && strcmp(topic, _topics.xDown()) == 0)
    {
        NivaloWelcome welcome;
        // A set is read into the settings' own buffer: without settings, none is taken.
        NivaloSettingsSet *set = _settings != NULL ? _settings->receiving() : NULL;
        const NivaloXDownOutcome outcome = nivaloParseXDown(_topics, topic, message, length, &welcome, set);
        if (outcome == NIVALO_XDOWN_WELCOME && !_welcomeInboxFull)
        {
            _welcomeInbox = welcome;
            _welcomeInboxFull = true;
        }
        else if (outcome == NIVALO_XDOWN_SETTINGS)
        {
            receiveSettings(*set);
        }
        else if (outcome == NIVALO_XDOWN_SAVED && !_savedInboxFull)
        {
            _savedInbox = welcome;
            _savedInboxFull = true;
        }
        return;
    }
    if (_inboxFull)
    {
        // Not consumed: the gateway republishes a live operation every 30 s.
        return;
    }
    if (nivaloParseDownlink(_topics, topic, message, length, &_inbox) == NIVALO_DOWNLINK_IDENTIFIED)
    {
        _inboxFull = true;
        _inboxEpoch = _epoch;
        _inboxReceivedMs = monotonicUs() / 1000LL;
    }
}

void NivaloDevice::processInbox()
{
    if (!_inboxFull)
    {
        return;
    }
    if (_executorBusyLoop)
    {
        // Called while an operation is running (OTA download): the executor only answers
        // duplicates from its journal or drops higher sequences; it starts nothing.
        _executor.deliver(_inbox);
        _inboxFull = false;
        drainAcks();
        return;
    }
    // The executing operation must outlive the inbox slot, which refills during a download.
    _working = _inbox;
    _workingEpoch = _inboxEpoch;
    _workingReceivedMs = _inboxReceivedMs;
    _inboxFull = false;
    _executorBusyLoop = true;
    _executor.deliver(_working);
    _executorBusyLoop = false;
    // What ran inside deliver() (a function, an update's claim), where the sleep isn't decided: a sleep's minute counts
    // from here. An update's download goes on in later passes and says its own (NivaloOtaDownload::Host::worked()).
    _sleep.workSeen(monotonicUs() / 1000LL);
    drainAcks();
}

void NivaloDevice::serviceWhileBusy()
{
    feedWatchdog();
    // Console lines go to Serial only as far as it takes them now; a sink waits for loop().
    _log.pump();
    serviceConnection();
    serviceSession();
    processWelcome();
    servicePoll();
    processInbox();
    drainAcks();
    serviceHeartbeat();
    // Readings the sketch takes meanwhile go to flash, as while offline.
    keepReadings(NULL);
}

bool NivaloDevice::Platform::writeJournal(const NivaloJournal &journal)
{
    return _device._store.writeJournal(journal);
}

bool NivaloDevice::Platform::writePending(const NivaloPendingRecord &pending)
{
    return _device._store.writePending(pending);
}

bool NivaloDevice::Platform::clearPending()
{
    return _device._store.clearPending();
}

bool NivaloDevice::Platform::writeFloor(uint32_t floor)
{
    return _device._store.writeFloor(_device._ota.productId, floor);
}

NivaloStoreRead NivaloDevice::Platform::readPending(NivaloPendingRecord *pending)
{
    return _device._store.loadPending(pending);
}

NivaloStoreRead NivaloDevice::Platform::readFloor(uint32_t *floor)
{
    return _device._store.loadFloor(_device._ota.productId, floor);
}

void NivaloDevice::Platform::lockClock()
{
    nivaloLockSystemClock();
}

void NivaloDevice::Platform::unlockClock()
{
    nivaloUnlockSystemClock();
}

NivaloClockReading NivaloDevice::Platform::readClock()
{
    // The executor holds the clock lock: every sample stamped before now has been handled. Not
    // valid unless this device holds the clock's observer (after shutdown(), until a full start).
    return nivaloReadSystemClockLocked(&_device);
}

void NivaloDevice::Platform::publishAck(const NivaloAck &ack)
{
    _device.reportOtaAck(ack);
    // The handler's message is decided now, with the result, and travels with a queued ACK.
    const char *message = _device.otaMessageFor(ack);
    if (message == NULL) message = _device._invocation.messageFor(ack);
    // One already queued (a result republished, as after every birth, before the drain sent it)
    // is sent once, by the drain: checked before the drain, which would empty the queue.
    if (_device._acks.holds(ack))
    {
        _device.drainAcks();
        return;
    }
    // Queued ones go first.
    _device.drainAcks();
    if (_device._acks.count() > 0U)
    {
        // Behind the ones that could not be sent: built when it is its turn.
        _device.queueAck(ack, message, NULL, 0U);
        return;
    }
    char bytes[AckEnvelopeCapacity];
    uint16_t length = 0U;
    if (!_device.publishAck(ack, message, bytes, sizeof(bytes), &length))
    {
        // Built but not sent: the retry sends the same bytes. Not built (no clock): built later.
        _device.queueAck(ack, message, bytes, length);
    }
}

bool NivaloDevice::Platform::roomForOtaPhases()
{
    // The starter API: an update's phases go to the sketch through the handoff's mailbox.
    return _device._handoff == NULL || _device._handoff->roomForOtaJob();
}

bool NivaloDevice::Platform::roomForResults()
{
    // An operation's accepted ACK and its result.
    return _device._acks.roomForOperation();
}
