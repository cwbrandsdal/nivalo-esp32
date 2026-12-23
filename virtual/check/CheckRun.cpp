// The checker: checks/grammar.md's "When things happen" and "Results", on observations at the sketch's time.
#include "CheckRun.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace nivalo_check
{
namespace
{
const char *levelWord(bool high) { return high ? "high" : "low"; }

bool isExpectation(const Statement &statement)
{
    return statement.kind == Statement::Within || statement.kind == Statement::For;
}

std::string format(const char *pattern, ...) __attribute__((format(printf, 1, 2)));
std::string format(const char *pattern, ...)
{
    char text[512];
    va_list arguments;
    va_start(arguments, pattern);
    vsnprintf(text, sizeof(text), pattern, arguments);
    va_end(arguments);
    return text;
}

bool decimalText(const std::string &text, double *value)
{
    if (text.empty()) return false;
    size_t i = 0U;
    if (text[i] == '-') ++i;
    const size_t first = i;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
    if (i == first) return false;
    if (i < text.size() && text[i] == '.')
    {
        ++i;
        const size_t fraction = i;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
        if (i == fraction) return false;
    }
    if (i != text.size()) return false;
    *value = strtod(text.c_str(), NULL);
    return isfinite(*value) != 0;
}
} // namespace

std::string seconds(uint64_t us)
{
    const uint64_t ms = us / 1000U;
    const unsigned long long whole = (unsigned long long)(ms / 1000U);
    unsigned fraction = (unsigned)(ms % 1000U);
    if (fraction == 0U) return format("%llu s", whole);
    char digits[8];
    snprintf(digits, sizeof(digits), "%03u", fraction);
    std::string text = digits;
    while (!text.empty() && text.back() == '0') text.pop_back();
    return format("%llu.%s s", whole, text.c_str());
}

std::string describe(const Reported &value)
{
    switch (value.kind)
    {
    case Reported::Number: return jsonNumber(value.number);
    case Reported::Text: return jsonString(value.text);
    case Reported::True: return "true";
    case Reported::False: return "false";
    case Reported::Null: return "null";
    case Reported::Other: return value.text.size() > 80U ? value.text.substr(0, 77) + "..." : value.text;
    }
    return "null";
}

Run::Run(const File &file, Hooks hooks) : _statements(file.statements), _hooks(hooks) {}

void Run::begin(uint64_t now)
{
    for (const Statement &statement : _statements)
    {
        if (statement.kind == Statement::Start) _hooks.apply(statement.input);
    }
    progress(now);
}

void Run::boundary(uint64_t now) { progress(now); }

void Run::quiet(uint64_t now)
{
    if (_done) return;
    for (Watch &watch : _group)
    {
        if (watch.decided) continue;
        const Expect &expect = watch.statement->expect;
        const std::string window = seconds(watch.end - watch.start);
        switch (expect.type)
        {
        case Expect::PinIs:
            if (now >= watch.end)
            {
                const PinState &state = _pins[expect.pin];
                std::string seen;
                if (state.pwm) seen = format("pin %d was a PWM output", expect.pin);
                else if (state.output) seen = format("pin %d was still %s after %s", expect.pin, levelWord(state.high), window.c_str());
                else if (watch.everOutput) seen = format("pin %d wasn't an output any more after %s", expect.pin, window.c_str());
                else seen = format("pin %d wasn't an output in %s", expect.pin, window.c_str());
                decide(watch, false, watch.end, seen);
            }
            break;
        case Expect::Read:
            if (now >= watch.end)
                decide(watch, false, watch.end, format("%s wasn't read in %s", expect.sensor.c_str(), window.c_str()));
            break;
        case Expect::CallSucceeded:
            if (now >= watch.end) decide(watch, false, watch.end, format("Nivalo heard no answer to the call in %s", window.c_str()));
            break;
        case Expect::Value:
            if (now >= watch.end + ReportGraceUs)
            {
                const Reported *newest = newestAt(expect.name, watch.end);
                const std::string seen =
                    newest == nullptr
                        ? format("nothing named %s was reported in %s", expect.name.c_str(), window.c_str())
                        : format("%s was %s after %s", expect.name.c_str(), describe(*newest).c_str(), window.c_str());
                decide(watch, false, watch.end, seen);
            }
            break;
        case Expect::PinStays:
        case Expect::NotRead:
            if (now >= watch.end) decide(watch, true, watch.end, "");
            break;
        }
    }
    progress(now);
}

uint64_t Run::nextDeadline() const
{
    if (_done) return UINT64_MAX;
    uint64_t next = _advancing ? _advanceUntil : UINT64_MAX;
    for (const Watch &watch : _group)
    {
        if (watch.decided) continue;
        const uint64_t at = watch.statement->expect.type == Expect::Value ? watch.end + ReportGraceUs : watch.end;
        if (at < next) next = at;
    }
    return next;
}

bool Run::groupDecided() const
{
    for (const Watch &watch : _group)
    {
        if (!watch.decided) return false;
    }
    return true;
}

void Run::progress(uint64_t now)
{
    while (!_done)
    {
        if (_advancing)
        {
            if (now < _advanceUntil) return;
            _advancing = false;
        }
        if (!_group.empty())
        {
            if (!groupDecided()) return;
            _group.clear();
            if (_failedLine != 0)
            {
                const std::string seen = format("line %d failed", _failedLine);
                for (size_t i = _next; i < _statements.size(); ++i)
                {
                    if (isExpectation(_statements[i])) emitResult(_statements[i].line, "notChecked", false, 0U, seen);
                }
                finish(now);
                return;
            }
        }
        if (_next >= _statements.size())
        {
            finish(now);
            return;
        }
        const Statement &statement = _statements[_next];
        switch (statement.kind)
        {
        case Statement::Set:
            _hooks.apply(statement.input);
            ++_next;
            break;
        case Statement::Release:
            _hooks.release(statement.pin);
            ++_next;
            break;
        case Statement::Call:
            _calls[statement.line] = CallState();
            ++_next;
            _hooks.call(statement);
            break;
        case Statement::Advance:
            _advanceUntil = now + statement.ms * 1000U;
            _advancing = true;
            ++_next;
            break;
        case Statement::Within:
        case Statement::For:
            startGroup(now);
            break;
        default:
            ++_next;
            break;
        }
    }
}

void Run::startGroup(uint64_t now)
{
    while (_next < _statements.size() && isExpectation(_statements[_next]))
    {
        Watch watch;
        watch.statement = &_statements[_next];
        watch.start = now;
        watch.end = now + _statements[_next].ms * 1000U;
        _group.push_back(watch);
        ++_next;
    }
    for (Watch &watch : _group)
    {
        const Expect &expect = watch.statement->expect;
        const PinState &state = _pins[expect.pin];
        if (expect.type == Expect::PinIs)
        {
            watch.everOutput = state.output && !state.pwm;
            if (state.output && !state.pwm && state.high == expect.high) decide(watch, true, now, "");
        }
        else if (expect.type == Expect::PinStays)
        {
            if (state.pwm) decide(watch, false, now, format("pin %d was a PWM output", expect.pin));
            else if (!state.output) decide(watch, false, now, format("pin %d wasn't an output", expect.pin));
            else if (state.high != expect.high) decide(watch, false, now, format("pin %d was %s", expect.pin, levelWord(state.high)));
        }
        else if (expect.type == Expect::Value)
        {
            evaluateValue(watch, now);
        }
        else if (expect.type == Expect::CallSucceeded)
        {
            const CallState &call = _calls[expect.callLine];
            if (call.answered)
                decide(watch, call.succeeded, now > call.at ? now : call.at,
                       call.succeeded ? "" : format("the call failed: %s", call.why.c_str()));
        }
    }
}

void Run::decide(Watch &watch, bool passed, uint64_t at, const std::string &seen)
{
    watch.decided = true;
    watch.passed = passed;
    emitResult(watch.statement->line, passed ? "passed" : "failed", true, at, seen);
    if (!passed && _failedLine == 0) _failedLine = watch.statement->line;
}

void Run::emitResult(int line, const char *state, bool hasTime, uint64_t at, const std::string &seen)
{
    std::string json = format("{\"line\":%d,\"state\":\"%s\"", line, state);
    if (hasTime) json += format(",\"atMs\":%llu", (unsigned long long)(at / 1000U));
    if (!seen.empty()) json += ",\"seen\":" + jsonString(seen);
    _hooks.emit(json + "}");
}

void Run::finish(uint64_t now)
{
    if (_done) return;
    _done = true;
    _hooks.emit(format("{\"done\":true,\"atMs\":%llu}", (unsigned long long)(now / 1000U)));
}

void Run::stop(const char *state, const std::string &seen, uint64_t now)
{
    if (_done) return;
    const bool timed = strcmp(state, "notChecked") != 0;
    for (Watch &watch : _group)
    {
        if (watch.decided) continue;
        watch.decided = true;
        emitResult(watch.statement->line, state, timed, now, seen);
    }
    for (size_t i = _next; i < _statements.size(); ++i)
    {
        if (isExpectation(_statements[i])) emitResult(_statements[i].line, state, timed, now, seen);
    }
    _group.clear();
    _next = _statements.size();
    finish(now);
}

void Run::pin(int pin, bool output, bool pwm, bool high, uint64_t now)
{
    PinState &state = _pins[pin];
    state.output = output;
    state.pwm = pwm;
    state.high = high;
    for (Watch &watch : _group)
    {
        const Expect &expect = watch.statement->expect;
        if (watch.decided || expect.pin != pin || now < watch.start || now > watch.end) continue;
        if (expect.type == Expect::PinIs)
        {
            if (output && !pwm) watch.everOutput = true;
            if (output && !pwm && high == expect.high) decide(watch, true, now, "");
        }
        else if (expect.type == Expect::PinStays)
        {
            if (pwm) decide(watch, false, now, format("pin %d became a PWM output at %s", pin, seconds(now).c_str()));
            else if (!output)
                decide(watch, false, now, format("pin %d stopped being an output at %s", pin, seconds(now).c_str()));
            else if (high != expect.high)
                decide(watch, false, now, format("pin %d went %s at %s", pin, levelWord(high), seconds(now).c_str()));
        }
    }
}

void Run::sensorRead(const std::string &sensor, uint64_t now)
{
    for (Watch &watch : _group)
    {
        const Expect &expect = watch.statement->expect;
        if (watch.decided || expect.sensor != sensor || now < watch.start || now > watch.end) continue;
        if (expect.type == Expect::Read) decide(watch, true, now, "");
        else if (expect.type == Expect::NotRead)
            decide(watch, false, now, format("%s was read at %s", sensor.c_str(), seconds(now).c_str()));
    }
}

void Run::report(const std::string &name, const Reported &value, uint64_t at, uint64_t now)
{
    _reports[name].push_back(std::make_pair(at, value));
    for (Watch &watch : _group)
    {
        if (!watch.decided && watch.statement->expect.type == Expect::Value && watch.statement->expect.name == name)
            evaluateValue(watch, now);
    }
}

void Run::callAnswered(int callLine, bool succeeded, const std::string &why, uint64_t now)
{
    CallState &call = _calls[callLine];
    if (call.answered) return;
    call.answered = true;
    call.succeeded = succeeded;
    call.why = why;
    call.at = now;
    for (Watch &watch : _group)
    {
        const Expect &expect = watch.statement->expect;
        if (watch.decided || expect.type != Expect::CallSucceeded || expect.callLine != callLine || now > watch.end)
            continue;
        decide(watch, succeeded, now, succeeded ? "" : format("the call failed: %s", why.c_str()));
    }
}

// The newest value reported under the name at or before t: the latest time, and of two at one time the one heard last.
const Reported *Run::newestAt(const std::string &name, uint64_t t) const
{
    const auto found = _reports.find(name);
    if (found == _reports.end()) return nullptr;
    const Reported *newest = nullptr;
    uint64_t newestAt = 0U;
    for (const auto &entry : found->second)
    {
        if (entry.first > t) continue;
        if (newest == nullptr || entry.first >= newestAt)
        {
            newest = &entry.second;
            newestAt = entry.first;
        }
    }
    return newest;
}

// The earliest moment of the window at which the newest value matches: the window's start, or a report's time in it.
void Run::evaluateValue(Watch &watch, uint64_t)
{
    const Expect &expect = watch.statement->expect;
    std::vector<uint64_t> moments(1, watch.start);
    const auto found = _reports.find(expect.name);
    if (found != _reports.end())
    {
        for (const auto &entry : found->second)
        {
            if (entry.first > watch.start && entry.first <= watch.end) moments.push_back(entry.first);
        }
    }
    uint64_t best = UINT64_MAX;
    for (uint64_t t : moments)
    {
        const Reported *newest = newestAt(expect.name, t);
        if (newest != nullptr && valueMatches(expect, *newest) && t < best) best = t;
    }
    if (best != UINT64_MAX) decide(watch, true, best, "");
}

bool Run::valueMatches(const Expect &expect, const Reported &value) const
{
    const Literal &wanted = expect.value;
    switch (wanted.type)
    {
    case Literal::Number:
    {
        double number = 0.0;
        if (value.kind == Reported::Number) number = value.number;
        else if (value.kind != Reported::Text || !decimalText(value.text, &number)) return false;
        const double tolerance = expect.hasTolerance ? expect.tolerance : 0.0;
        // The tolerance is in the file's decimals: a hair of binary rounding never fails it.
        return fabs(number - wanted.number) <= tolerance + 1e-9 * (1.0 + fabs(wanted.number));
    }
    case Literal::True:
        return value.kind == Reported::True || (value.kind == Reported::Text && value.text == "true");
    case Literal::False:
        return value.kind == Reported::False || (value.kind == Reported::Text && value.text == "false");
    case Literal::Text: return value.kind == Reported::Text && value.text == wanted.text;
    case Literal::Null: return value.kind == Reported::Null;
    }
    return false;
}
} // namespace nivalo_check
