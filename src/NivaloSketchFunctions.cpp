#include "NivaloSketchFunctions.h"

#include <string.h>

#include <atomic>

#include "NivaloWire.h"

namespace
{
std::atomic<bool> omittedReplyMessage{false};

// The argument view's object; a view made without one has no fields.
JsonVariantConst field(const void *arguments, const char *key)
{
    if (arguments == NULL || key == NULL)
    {
        return JsonVariantConst();
    }
    return (*static_cast<const JsonObjectConst *>(arguments))[key];
}
} // namespace

// --- NivaloArgs ----------------------------------------------------------------------------------
// Only actual JSON values of the requested type count: "false", 0 or a missing field is never a
// boolean, 3.0 is not an integer, and an integer outside int32_t fails. The prepared arguments
// already refused null, non-finite and unrepresentable numbers (NivaloPreparedArguments).

bool NivaloArgs::has(const char *key) const
{
    return _arguments != NULL && key != NULL && static_cast<const JsonObjectConst *>(_arguments)->containsKey(key);
}

bool NivaloArgs::getBool(const char *key, bool &out) const
{
    const JsonVariantConst value = field(_arguments, key);
    if (!value.is<bool>()) return false;
    out = value.as<bool>();
    return true;
}

bool NivaloArgs::getInt(const char *key, int32_t &out) const
{
    const JsonVariantConst value = field(_arguments, key);
    if (!value.is<int32_t>()) return false;
    out = value.as<int32_t>();
    return true;
}

bool NivaloArgs::getNumber(const char *key, double &out) const
{
    const JsonVariantConst value = field(_arguments, key);
    if (!value.is<double>()) return false;
    out = value.as<double>();
    return true;
}

bool NivaloArgs::getString(const char *key, const char *&out) const
{
    const JsonVariantConst value = field(_arguments, key);
    if (!value.is<const char *>()) return false;
    out = value.as<const char *>();
    return true;
}

bool NivaloArgs::getBool(const char *key, bool &out, bool ifMissing) const
{
    if (!has(key))
    {
        if (key == NULL) return false;
        out = ifMissing;
        return true;
    }
    return getBool(key, out);
}

bool NivaloArgs::getInt(const char *key, int32_t &out, int32_t ifMissing) const
{
    if (!has(key))
    {
        if (key == NULL) return false;
        out = ifMissing;
        return true;
    }
    return getInt(key, out);
}

bool NivaloArgs::getNumber(const char *key, double &out, double ifMissing) const
{
    if (!has(key))
    {
        if (key == NULL) return false;
        out = ifMissing;
        return true;
    }
    return getNumber(key, out);
}

bool NivaloArgs::getString(const char *key, const char *&out, const char *ifMissing) const
{
    if (!has(key))
    {
        if (key == NULL) return false;
        out = ifMissing;
        return true;
    }
    return getString(key, out);
}

// --- NivaloReply ---------------------------------------------------------------------------------

NivaloReply::NivaloReply(NivaloFunctionOutcome outcome, const char *message)
    : _outcome(outcome), _message(), _messageOmitted(false)
{
    // nullptr: no message. Any text given, an empty one too, must be protocol text.
    if (message == nullptr)
    {
        return;
    }
    if (nivaloIsText(message, NivaloV11::MaxAckMessageBytes))
    {
        memcpy(_message, message, strlen(message) + 1U);
    }
    else
    {
        _messageOmitted = true;
    }
}

NivaloReply NivaloReply::ok(const char *message) { return NivaloReply(NIVALO_FUNCTION_SUCCEEDED, message); }
NivaloReply NivaloReply::fail(const char *message) { return NivaloReply(NIVALO_FUNCTION_FAILED, message); }
NivaloReply NivaloReply::unknown(const char *message) { return NivaloReply(NIVALO_FUNCTION_UNKNOWN, message); }
NivaloReply NivaloReply::pending() { return NivaloReply(NIVALO_FUNCTION_PENDING, nullptr); }

NivaloFunctionOptions::NivaloFunctionOptions(const char *displayName, NivaloDanger danger, const char *argumentExample)
    : displayName(displayName), danger(danger), argumentExample(argumentExample)
{
}

// --- The adapter ---------------------------------------------------------------------------------

NivaloFunctionOutcome nivaloCallSketchHandler(NivaloSketchHandler handler, JsonObjectConst arguments, char *message)
{
    message[0] = '\0';
    const NivaloReply reply = NivaloSketchAccess::handler(handler)(NivaloSketchAccess::arguments(&arguments));
    const char *text = NivaloSketchAccess::message(reply);
    memcpy(message, text, strlen(text) + 1U);
    if (NivaloSketchAccess::messageOmitted(reply))
    {
        nivaloNoteOmittedReplyMessage();
    }
    return NivaloSketchAccess::outcome(reply);
}

void nivaloNoteOmittedReplyMessage() { omittedReplyMessage.store(true, std::memory_order_relaxed); }

bool nivaloTakeOmittedReplyMessage() { return omittedReplyMessage.exchange(false, std::memory_order_relaxed); }

bool nivaloDangerLevel(NivaloDanger danger, const char **level)
{
    switch (danger)
    {
    case NivaloDanger::NotStated:
        *level = NULL;
        return true;
    case NivaloDanger::Safe:
        *level = "safe";
        return true;
    case NivaloDanger::Operational:
        *level = "operational";
        return true;
    case NivaloDanger::Disruptive:
        *level = "disruptive";
        return true;
    case NivaloDanger::Dangerous:
        *level = "dangerous";
        return true;
    }
    // Not a level: never taken for "safe" or for no level; the registration is refused.
    *level = NULL;
    return false;
}
