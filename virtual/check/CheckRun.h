// The checker of a checks file (checks/grammar.md, "When things happen" and "Results"): it walks the statements,
// applies their inputs through hooks, watches what the board reports to it, and decides each expectation from those
// observations at the sketch's time. It never runs the sketch. Check mode calls it with the time: at each moment
// first boundary(), so what is due in the file happens before the sketch runs then, again whenever a task waits,
// and quiet() once every task waits beyond that moment. Plain C++; times are microseconds of the sketch's time.
#ifndef NIVALO_CHECK_RUN_H
#define NIVALO_CHECK_RUN_H

#include "CheckFile.h"

#include <stdint.h>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nivalo_check
{
// A value the sketch reported, as Nivalo heard it.
struct Reported
{
    enum Kind
    {
        Number,
        Text,
        True,
        False,
        Null,
        Other // a JSON object or array: matches no value of the language
    } kind = Null;
    double number = 0.0;
    std::string text; // Text: the characters; Other: the JSON
};

struct Hooks
{
    std::function<void(const Input &)> apply;
    std::function<void(int pin)> release;
    std::function<void(const Statement &)> call;
    std::function<void(const std::string &line)> emit;
};

class Run
{
public:
    Run(const File &file, Hooks hooks);

    // Before setup(): the start values, then the first lines, so the first group watches setup() from its start.
    void begin();
    // What is due in the file at now runs: an advance that ends, the lines after a group that is done.
    void boundary(uint64_t now);
    // Every task waits beyond now: invariants get their first look, windows that end at now are decided, and the
    // next lines may run. True when lines ran: the moment isn't over, and quiet() comes again once tasks have run.
    bool quiet(uint64_t now);
    // The earliest time the checker must see (a window's end, an advance's end); UINT64_MAX when none.
    uint64_t nextDeadline() const;
    bool done() const { return _done; }

    // What the board saw.
    void pin(int pin, bool output, bool pwm, bool high, uint64_t now);
    void sensorRead(const std::string &sensor, uint64_t now);
    void report(const std::string &name, const Reported &value, uint64_t at, uint64_t now);
    void callAnswered(int callLine, bool succeeded, const std::string &why, uint64_t now);

    // The run stops: every line not decided yet gets state and seen, and the run is done.
    void stop(const char *state, const std::string &seen, uint64_t now);

private:
    struct Watch
    {
        const Statement *statement = nullptr;
        uint64_t start = 0U;
        uint64_t end = 0U;
        bool decided = false;
        bool passed = false;
        bool everOutput = false; // PinIs: the pin was an output at some moment of the window
        bool looked = false;     // PinStays: its state at the end of the first moment was looked at
    };
    struct PinState
    {
        bool output = false;
        bool pwm = false;
        bool high = false;
    };
    struct CallState
    {
        bool answered = false;
        bool succeeded = false;
        std::string why;
        uint64_t at = 0U;
    };

    void progress(uint64_t now);
    void startGroup(uint64_t now);
    void decide(Watch &watch, bool passed, uint64_t at, const std::string &seen);
    void emitResult(int line, const char *state, bool hasTime, uint64_t at, const std::string &seen);
    void finish(uint64_t now);
    void evaluateValue(Watch &watch, uint64_t now);
    bool valueMatches(const Expect &expect, const Reported &value) const;
    const Reported *newestAt(const std::string &name, uint64_t t) const;
    bool groupDecided() const;
    bool sketchOutput(int pin, const PinState &state) const;

    std::vector<Statement> _statements;
    Hooks _hooks;
    size_t _next = 0U;
    std::vector<Watch> _group;
    uint64_t _advanceUntil = 0U;
    bool _advancing = false;
    bool _done = false;
    int _failedLine = 0;
    std::map<int, PinState> _pins;
    // Pins the file drives, from start or set until release: never the sketch's output.
    std::set<int> _driven;
    std::map<std::string, std::vector<std::pair<uint64_t, Reported>>> _reports;
    std::map<int, CallState> _calls;
};

// The sketch's time as people read it: "61 s", "12.5 s".
std::string seconds(uint64_t us);
// A reported value as people read it.
std::string describe(const Reported &value);
} // namespace nivalo_check

#endif
