#include "NivaloDevice.h"

#include <ArduinoJson.h>

namespace
{
// Retry interval for a capability refresh that did not complete.
static constexpr int64_t CatalogRetryUs = 30LL * 1000000LL;
// Retry interval for a boot reconciliation whose pending record or floor could not be read.
static constexpr int64_t ReconcileRetryUs = 10LL * 1000000LL;

// Guards the asynchronous completion mailbox: completeFunction() may run on any task.
portMUX_TYPE completionLock = portMUX_INITIALIZER_UNLOCKED;

// Hands each capability packet to a publish function of the device and counts the packets.
class DefinitionsPublisher : public NivaloCatalogSink
{
public:
    typedef bool (*Publish)(void *context, const char *payload, size_t length);
    DefinitionsPublisher(Publish publish, void *context) : _publish(publish), _context(context) {}
    bool emitPacket(const char *payload, size_t length) override
    {
        const bool published = _publish(_context, payload, length);
        if (published)
        {
            _published++;
        }
        return published;
    }
    unsigned published() const { return _published; }

private:
    Publish _publish;
    void *_context;
    unsigned _published = 0U;
};
} // namespace

bool NivaloDevice::function(const char *name, NivaloFunctionHandler handler)
{
    return _sdkRegistry.addFunction(name, handler, NivaloFunctionMetadata());
}

bool NivaloDevice::function(const char *name, NivaloFunctionHandler handler, const NivaloFunctionMetadata &metadata)
{
    return _sdkRegistry.addFunction(name, handler, metadata);
}

bool NivaloDevice::function(const char *name, NivaloSketchAdapter adapter, NivaloSketchHandler handler,
                            const NivaloFunctionMetadata &metadata)
{
    return _sdkRegistry.addSketchFunction(name, adapter, handler, metadata);
}

void NivaloDevice::handOffInvocations(NivaloHandoff &handoff)
{
    _handsOff = true;
    handoff.attach(_executor);
}

#define NIVALO_VARIABLE_OVERLOAD(cppType, registryType)                                 \
    bool NivaloDevice::variable(const char *name, cppType *reference, const char *unit)  \
    {                                                                                    \
        return _sdkRegistry.addVariable(name, reference, registryType, unit);            \
    }

NIVALO_VARIABLE_OVERLOAD(int, NIVALO_VARIABLE_INT)
NIVALO_VARIABLE_OVERLOAD(unsigned int, NIVALO_VARIABLE_UINT)
NIVALO_VARIABLE_OVERLOAD(long, NIVALO_VARIABLE_LONG)
NIVALO_VARIABLE_OVERLOAD(unsigned long, NIVALO_VARIABLE_ULONG)
NIVALO_VARIABLE_OVERLOAD(float, NIVALO_VARIABLE_FLOAT)
NIVALO_VARIABLE_OVERLOAD(double, NIVALO_VARIABLE_DOUBLE)
NIVALO_VARIABLE_OVERLOAD(bool, NIVALO_VARIABLE_BOOL)
NIVALO_VARIABLE_OVERLOAD(String, NIVALO_VARIABLE_STRING)

#undef NIVALO_VARIABLE_OVERLOAD

// --- Asynchronous completion ---------------------------------------------------------------------

uint32_t NivaloDevice::functionToken() const
{
    portENTER_CRITICAL(&completionLock);
    const uint32_t token = _completionToken;
    portEXIT_CRITICAL(&completionLock);
    return token;
}

bool NivaloDevice::completeFunction(uint32_t token, NivaloFunctionOutcome outcome)
{
    // Only queued here, whatever task calls it; the journal write happens on the executor.
    if (token == 0U || outcome == NIVALO_FUNCTION_PENDING)
    {
        return false;
    }
    bool queued = false;
    portENTER_CRITICAL(&completionLock);
    if (token == _completionToken && !_completionQueued)
    {
        _completionOutcome = outcome;
        _completionQueued = true;
        queued = true;
    }
    portEXIT_CRITICAL(&completionLock);
    return queued;
}

bool NivaloDevice::setFunctionMessage(const char *message)
{
    // Once a completion is queued the result is final, and so is its message (setFunctionMessage()
    // runs on the loop task; completeFunction() may run on any).
    const uint32_t token = _executor.activeToken();
    portENTER_CRITICAL(&completionLock);
    const bool queued = _completionQueued && _completionToken == token;
    portEXIT_CRITICAL(&completionLock);
    return !queued && _invocation.setMessage(token, message);
}

void NivaloDevice::serviceCompletion()
{
    uint32_t token = 0U;
    NivaloFunctionOutcome outcome = NIVALO_FUNCTION_UNKNOWN;
    portENTER_CRITICAL(&completionLock);
    if (_completionQueued)
    {
        token = _completionToken;
        outcome = _completionOutcome;
        _completionQueued = false;
    }
    portEXIT_CRITICAL(&completionLock);
    if (token == 0U)
    {
        return;
    }
    // The executor matches the token and ends busy only once the result is durable. A failed
    // write blocks the executor; either way this invocation takes no further completion. The
    // handler's message is fixed with this result first.
    _invocation.complete(token, outcome);
    (void)_executor.completeFunction(token, outcome);
    portENTER_CRITICAL(&completionLock);
    if (_completionToken == token)
    {
        _completionToken = 0U;
    }
    portEXIT_CRITICAL(&completionLock);
    drainAcks();
}

// --- Boot reconciliation -------------------------------------------------------------------------

void NivaloDevice::serviceReconciliation()
{
    if (!_executor.reconciling() || monotonicUs() < _reconcileRetryAtUs)
    {
        return;
    }
    _reconcileRetryAtUs = monotonicUs() + ReconcileRetryUs;
    _executor.retryReconciliation();
    if (!_executor.reconciling())
    {
        if (_executor.blocked())
            _log.line(NIVALO_LOG_ERROR, "OTA: the interrupted update could not be recorded; commands are refused until "
                                        "the device is claimed again");
        else
            reportOtaOutcome();
        // The terminal result goes out now rather than with the next heartbeat.
        _executor.republishResult();
        drainAcks();
    }
}

// --- Capability catalog --------------------------------------------------------------------------

bool NivaloDevice::sealCatalog()
{
    if (_sdkRegistry.sealed())
    {
        return _catalogReady;
    }
    if (_catalogRead != NIVALO_STORE_OK && _catalogRead != NIVALO_STORE_MISSING)
    {
        // Damaged or unreadable is not a first enrollment: read again, never write over it.
        NivaloCatalogState stored;
        _catalogRead = _store.loadCatalog(&stored);
        if (_catalogRead == NIVALO_STORE_OK)
        {
            _catalog = stored;
        }
        else if (_catalogRead != NIVALO_STORE_MISSING)
        {
            _log.line(NIVALO_LOG_WARNING, "device: stored capability catalog unreadable; refresh deferred");
            return false;
        }
    }
    NivaloCatalogState next;
    const NivaloCatalogDecision decision =
        nivaloPlanCatalog(_sdkRegistry, _catalogRead == NIVALO_STORE_OK ? &_catalog : NULL, &next);
    if (decision == NIVALO_CATALOG_INVALID)
    {
        _log.line(NIVALO_LOG_ERROR, "device: capability catalog cannot be reported (revision exhausted or too many entries)");
        _catalogUnreportable = true;
        return false;
    }
    if (decision == NIVALO_CATALOG_REFUSED)
    {
        _log.line(NIVALO_LOG_ERROR, "device: capability catalog change refused: more than 16 retired names, or a name with two "
                       "retired case twins; the reported catalog stays as it is");
        _catalogUnreportable = true;
        return false;
    }
    // A new revision is durable before any packet carries it.
    if (decision == NIVALO_CATALOG_CHANGED && !_store.writeCatalog(next))
    {
        _log.line(NIVALO_LOG_WARNING, "device: capability catalog revision could not be stored; retrying");
        return false;
    }
    _catalog = next;
    _catalogRead = NIVALO_STORE_OK;
    _catalogReady = true;
    _sdkRegistry.seal();
    return true;
}

NivaloRefreshOutcome NivaloDevice::publishCatalog()
{
    _catalogRefreshPending = true;
    _catalogRetryAtUs = monotonicUs() + CatalogRetryUs;
    if (!sealCatalog())
    {
        // A refused or invalid catalog stays so until the firmware changes: no retries.
        _catalogRefreshPending = !_catalogUnreportable;
        return NIVALO_REFRESH_NOT_STARTED;
    }
    DefinitionsPublisher publisher(
        [](void *context, const char *payload, size_t length) -> bool {
            NivaloDevice &device = *static_cast<NivaloDevice *>(context);
            return device.publishEnvelope(device._topics.definitions(), payload, length, NULL, NULL, false);
        },
        this);
    if (nivaloRefreshCatalog(_sdkRegistry, _catalog, NivaloTelemetryBatch::PayloadCapacity, publisher))
    {
        _catalogRefreshPending = false;
        return NIVALO_REFRESH_COMPLETE;
    }
    _log.line(NIVALO_LOG_WARNING, "device: capability refresh incomplete; retrying");
    return publisher.published() == 0U ? NIVALO_REFRESH_NOT_STARTED : NIVALO_REFRESH_PARTIAL;
}

void NivaloDevice::serviceCatalogRetry()
{
    if (_catalogRefreshPending && _connection.connected() && clockValid() && monotonicUs() >= _catalogRetryAtUs)
    {
        (void)publishCatalog();
    }
}

// --- Generic commands ----------------------------------------------------------------------------

bool NivaloDevice::Platform::hasFunction(const char *name)
{
    return _device._sdkRegistry.findFunction(name) != NULL;
}

bool NivaloDevice::Platform::prepareFunction(const NivaloOperation &operation)
{
    // What the handler may read about this command (functionContext()); usable once armed.
    _device._invocation.prepare(operation.id, operation.seq, operation.issuedAtMs, operation.expiresAtMs,
                                operation.sentAtMs, _device._workingEpoch.boot, _device._workingEpoch.connection,
                                _device._workingReceivedMs);
    // Parsed once from the bytes received; the validator and later the handler see this object.
    _device._preparedFunction = _device._sdkRegistry.findFunction(operation.command);
    if (_device._preparedFunction == NULL || !_device._prepared.prepare(operation.arguments, operation.argumentsLength))
    {
        releasePrepared();
        return false;
    }
    const NivaloArgumentValidator validator = _device._preparedFunction->validateArguments;
    if (validator != NULL && !validator(_device._prepared.object()))
    {
        releasePrepared();
        return false;
    }
    return true;
}

bool NivaloDevice::Platform::armPrepared(uint32_t token)
{
    const NivaloRegisteredFunction *function = _device._preparedFunction;
    if (function == NULL || (function->handler == NULL && function->adapter == NULL) || !_device._prepared.ready())
    {
        return false;
    }
    _device._armedHandler = function->handler;
    _device._armedAdapter = function->adapter;
    _device._armedSketchHandler = function->sketchHandler;
    _device._armedArguments = _device._prepared.object();
    // Completions for this invocation are accepted from now on, also from a task the handler
    // starts before it returns. The lock is taken here, before the executor's final clock
    // reading, never between that reading and the handler call.
    portENTER_CRITICAL(&completionLock);
    _device._completionToken = token;
    _device._completionQueued = false;
    portEXIT_CRITICAL(&completionLock);
    _device._invocation.arm(token);
    return true;
}

void NivaloDevice::Platform::disarmPrepared()
{
    // The final reading rejected the operation: no completion for its token is accepted.
    portENTER_CRITICAL(&completionLock);
    _device._completionToken = 0U;
    _device._completionQueued = false;
    portEXIT_CRITICAL(&completionLock);
    _device._armedHandler = NULL;
    _device._armedAdapter = NULL;
    _device._invocation.disarm();
}

NivaloFunctionOutcome NivaloDevice::Platform::invokePrepared()
{
    // The handler call is the first thing here: it directly follows the final clock reading.
    char message[NivaloV11::MaxAckMessageBytes + 1U] = {0};
    const NivaloFunctionOutcome outcome =
        _device._armedAdapter != NULL
            ? _device._armedAdapter(_device._armedSketchHandler, _device._armedArguments, message)
            : _device._armedHandler(_device._armedArguments);
    _device._armedHandler = NULL;
    _device._armedAdapter = NULL;
    if (_device._handsOff)
    {
        // On the handoff's task: the invocation and the completion mailbox stay the executor's task's
        // (recordInvocation()).
        memcpy(_device._handedOffMessage, message, sizeof(message));
        return outcome;
    }
    // A starter-API reply's message belongs to this result (a PENDING reply has none).
    if (message[0] != '\0')
    {
        (void)_device._invocation.setMessage(_device._executor.activeToken(), message);
    }
    if (outcome != NIVALO_FUNCTION_PENDING)
    {
        // Final: the handler's message is fixed with this result.
        _device._invocation.complete(_device._executor.activeToken(), outcome);
        // A synchronous result is final; anything queued for this token is dropped.
        portENTER_CRITICAL(&completionLock);
        _device._completionToken = 0U;
        _device._completionQueued = false;
        portEXIT_CRITICAL(&completionLock);
    }
    return outcome;
}

void NivaloDevice::Platform::recordInvocation(NivaloFunctionOutcome outcome)
{
    // What invokePrepared() does after the handler call on the inline path.
    const uint32_t token = _device._executor.activeToken();
    if (_device._handedOffMessage[0] != '\0')
    {
        (void)_device._invocation.setMessage(token, _device._handedOffMessage);
        _device._handedOffMessage[0] = '\0';
    }
    if (outcome != NIVALO_FUNCTION_PENDING)
    {
        _device._invocation.complete(token, outcome);
        portENTER_CRITICAL(&completionLock);
        _device._completionToken = 0U;
        _device._completionQueued = false;
        portEXIT_CRITICAL(&completionLock);
    }
}

void NivaloDevice::Platform::snapshotClock(bool on)
{
    if (on)
        nivaloBeginClockSnapshot();
    else
        nivaloEndClockSnapshot();
}

NivaloClockReading NivaloDevice::Platform::peekClock(NivaloDeadline *deadline)
{
    // The snapshot and every synchronisation since, folded into copies only.
    NivaloClock clock;
    int64_t utcMs[NivaloClockSnapshotSyncs];
    int64_t monotonicUs[NivaloClockSnapshotSyncs];
    size_t count = 0U;
    const bool complete = nivaloReadClockSnapshot(&clock, utcMs, monotonicUs, &count);
    for (size_t index = 0U; index < count; ++index)
    {
        if (clock.onSync(utcMs[index], monotonicUs[index]) && deadline != NULL)
        {
            deadline->observe(utcMs[index], monotonicUs[index]);
        }
    }
    NivaloClockReading reading = clock.read(_device.monotonicUs());
    // A synchronisation was lost: it may have shortened the deadline, so no effect is authorised.
    if (!complete) reading.valid = false;
    return reading;
}

void NivaloDevice::Platform::releasePrepared()
{
    _device._prepared.release();
    _device._preparedFunction = NULL;
    _device._armedHandler = NULL;
    _device._armedAdapter = NULL;
    _device._armedSketchHandler = NULL;
    _device._armedArguments = JsonObjectConst();
}

NivaloRefreshOutcome NivaloDevice::Platform::refreshCatalog()
{
    return _device.publishCatalog();
}
