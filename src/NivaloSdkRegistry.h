#ifndef NIVALO_SDK_REGISTRY_H
#define NIVALO_SDK_REGISTRY_H

#include <Arduino.h>
#include <ArduinoJson.h>

#include "NivaloCatalog.h"
#include "NivaloExecutor.h"

static constexpr size_t NIVALO_MAX_REGISTERED_FUNCTIONS = 8U;
static constexpr size_t NIVALO_MAX_REGISTERED_VARIABLES = 12U;

// A function handler receives the command's arguments object (never containing null) and
// reports what happened:
//   NIVALO_FUNCTION_SUCCEEDED  the effect completed
//   NIVALO_FUNCTION_FAILED     the effect certainly did not happen
//   NIVALO_FUNCTION_UNKNOWN    the effect may have happened (for example a timeout after an
//                              output changed); reported as indeterminate, never retried
//   NIVALO_FUNCTION_PENDING    still running; call NivaloDevice::completeFunction() later
typedef NivaloFunctionOutcome (*NivaloFunctionHandler)(JsonObjectConst arguments);
// Checks the arguments before the operation is claimed. Return false to reject the command as
// invalid_command without calling the handler.
typedef bool (*NivaloArgumentValidator)(JsonObjectConst arguments);

// A starter-API handler (Nivalo.h's NivaloHandler), kept opaque here, and the adapter that calls it
// with the prepared arguments. The adapter returns the handler's outcome and writes its reply
// message into message (NivaloV11::MaxAckMessageBytes + 1 bytes): 1-95 bytes of text, or empty.
typedef void (*NivaloSketchHandler)();
typedef NivaloFunctionOutcome (*NivaloSketchAdapter)(NivaloSketchHandler handler, JsonObjectConst arguments,
                                                     char *message);

struct NivaloFunctionMetadata
{
    const char *displayName = NULL;  // text, at most 128 bytes
    const char *description = NULL;  // text, at most 256 bytes
    // Example arguments as a JSON object text, at most 256 bytes. Display only.
    const char *argumentExample = NULL;
    // integer, number, string, boolean, object or void; NULL omits it.
    const char *returnType = NULL;
    uint16_t timeoutSeconds = 30U; // 1-600
    // safe, operational, disruptive or dangerous: what calling it can do. NULL states no level and
    // leaves it out of the report, which the cloud never reads as safe (nivalo-protocol#6). A
    // function that switches an output should state one.
    const char *dangerLevel = NULL;
    int sortOrder = -1;               // 0-32767; -1 uses the registration order
    // NULL accepts any arguments object.
    NivaloArgumentValidator validateArguments = NULL;
    // v1.2 (section 12.6): the variable whose newest reading the console shows as the control's position. A name;
    // NULL names none. It authorizes nothing.
    const char *reports = NULL;
};

enum NivaloVariableType
{
    NIVALO_VARIABLE_INT,
    NIVALO_VARIABLE_UINT,
    NIVALO_VARIABLE_LONG,
    NIVALO_VARIABLE_ULONG,
    NIVALO_VARIABLE_FLOAT,
    NIVALO_VARIABLE_DOUBLE,
    NIVALO_VARIABLE_BOOL,
    NIVALO_VARIABLE_STRING
};

struct NivaloRegisteredFunction
{
    String name;
    String displayName;
    String description;
    String argumentExample;
    String returnType;
    String dangerLevel; // empty: no level stated
    uint16_t timeoutSeconds = 30U;
    int sortOrder = 0;
    NivaloFunctionHandler handler = NULL;
    NivaloArgumentValidator validateArguments = NULL;
    // A starter-API handler: adapter calls sketchHandler (handler is NULL then).
    NivaloSketchAdapter adapter = NULL;
    NivaloSketchHandler sketchHandler = NULL;
};

struct NivaloRegisteredVariable
{
    String name;
    String unit;
    void *reference = NULL;
    NivaloVariableType type = NIVALO_VARIABLE_INT;
};

// Registered functions and variables. As a catalog source, variables come first, then functions,
// each in registration order, then the settings attached to it.
class NivaloSdkRegistry : public NivaloCatalogSource
{
public:
    NivaloSdkRegistry() {}
    ~NivaloSdkRegistry() override { delete[] _reports; }
    NivaloSdkRegistry(const NivaloSdkRegistry &) = delete;
    NivaloSdkRegistry &operator=(const NivaloSdkRegistry &) = delete;

    // v1.2: the sketch's settings (NivaloSettings.h) as the catalog's setting entries. NULL: none.
    void attachSettings(const NivaloCatalogSource *settings) { _settings = settings; }
    // v1.2: the variable the function at index reports (NivaloFunctionMetadata::reports); "" for none.
    const char *functionReports(size_t index) const
    {
        return _reports != NULL && index < _functionCount ? _reports[index].c_str() : "";
    }
    bool addFunction(const char *name, NivaloFunctionHandler handler, const NivaloFunctionMetadata &metadata);
    // The same rules, for a starter-API handler and its adapter.
    bool addSketchFunction(const char *name, NivaloSketchAdapter adapter, NivaloSketchHandler handler,
                           const NivaloFunctionMetadata &metadata);
    bool addVariable(const char *name, void *reference, NivaloVariableType type, const char *unit);
    // The same rules, for the catalog only (the starter API's: only the sketch's task reads the
    // sketch's variables, NivaloReporter.h). It has no value here: readVariable() is false for it.
    bool addVariableDefinition(const char *name, NivaloVariableType type, const char *unit);
    // After the catalog is published, registrations are refused so the reported catalog and its
    // revision stay consistent for the whole run.
    void seal() { _sealed = true; }
    bool sealed() const { return _sealed; }

    const NivaloRegisteredFunction *findFunction(const char *name) const;
    size_t functionCount() const { return _functionCount; }
    size_t variableCount() const { return _variableCount; }
    const NivaloRegisteredFunction &functionAt(size_t index) const { return _functions[index]; }
    const NivaloRegisteredVariable &variableAt(size_t index) const { return _variables[index]; }
    // The variable's current value: a number (formatted as an exact decimal), a boolean as raw
    // "true"/"false", or a string as raw text.
    bool readVariable(size_t index, double *number, String *raw) const;
    // The same value read in place, copying nothing (only on the task that owns the variables): a
    // number in *number, or text in *text and *length ("true"/"false" for a bool, a String's own
    // bytes, valid until the variable changes). False when there is none now: a definition without
    // a reference, or a String without a buffer (moved from, or an allocation that failed).
    bool viewVariable(size_t index, double *number, const char **text, size_t *length) const;
    const char *variableDataType(size_t index) const;

    size_t capabilityCount() const override
    {
        return _variableCount + _functionCount + (_settings != NULL ? _settings->capabilityCount() : 0U);
    }
    NivaloCapabilityKind capabilityKind(size_t index) const override;
    const char *capabilityName(size_t index) const override;
    void writeDefinition(size_t index, NivaloJsonWriter &writer) const override;

private:
    bool nameTaken(NivaloCapabilityKind kind, const char *name) const;
    bool addVariableEntry(const char *name, void *reference, NivaloVariableType type, const char *unit);
    bool add(const char *name, NivaloFunctionHandler handler, NivaloSketchAdapter adapter, NivaloSketchHandler sketchHandler,
             const NivaloFunctionMetadata &metadata);
    NivaloRegisteredFunction _functions[NIVALO_MAX_REGISTERED_FUNCTIONS];
    NivaloRegisteredVariable _variables[NIVALO_MAX_REGISTERED_VARIABLES];
    size_t _functionCount = 0U;
    size_t _variableCount = 0U;
    bool _sealed = false;
    const NivaloCatalogSource *_settings = NULL;
    // What each function reports, made by the first function that reports one: a registry without any costs a
    // pointer, as the static empty one of the starter API does.
    String *_reports = NULL;
};

#endif
