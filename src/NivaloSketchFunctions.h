#ifndef NIVALO_SKETCH_FUNCTIONS_H
#define NIVALO_SKETCH_FUNCTIONS_H

// The starter API's function handlers (Nivalo.h): the argument view, the reply, and the adapter
// the SDK registry calls a handler through (NivaloSdkRegistry::addSketchFunction()). Needs no
// Arduino beyond String, so the host tests run it.

#include <ArduinoJson.h>

#include "Nivalo.h"
#include "NivaloSdkRegistry.h"

// The SDK's access to the starter API's private parts.
struct NivaloSketchAccess
{
    static NivaloArgs arguments(const JsonObjectConst *object) { return NivaloArgs(object); }
    static NivaloFunctionOutcome outcome(const NivaloReply &reply) { return reply._outcome; }
    static const char *message(const NivaloReply &reply) { return reply._message; }
    static bool messageOmitted(const NivaloReply &reply) { return reply._messageOmitted; }
    static NivaloSketchHandler opaque(NivaloHandler handler) { return reinterpret_cast<NivaloSketchHandler>(handler); }
    static NivaloHandler handler(NivaloSketchHandler handler) { return reinterpret_cast<NivaloHandler>(handler); }
};

// The registry's adapter for every starter-API handler: calls it with a view of the prepared
// arguments, on the task that runs the handoff, and writes its reply's message into message
// (NivaloV11::MaxAckMessageBytes + 1 bytes).
NivaloFunctionOutcome nivaloCallSketchHandler(NivaloSketchHandler handler, JsonObjectConst arguments, char *message);

// A reply message was left out (not 1-95 bytes of text) since the last call: for the console,
// which only the service writes.
void nivaloNoteOmittedReplyMessage();
bool nivaloTakeOmittedReplyMessage();

// The catalog's danger level in *level ("safe", "operational", "disruptive", "dangerous", or NULL
// for NotStated, which leaves it out). False for a value that is none of NivaloDanger's.
bool nivaloDangerLevel(NivaloDanger danger, const char **level);

#endif
