// A checks file, read (checks/grammar.md): its statements in order, or the one error that refuses it. Plain C++,
// no Arduino: the check mode reads the file with it, and so does the host test against checks/examples.json.
#ifndef NIVALO_CHECK_FILE_H
#define NIVALO_CHECK_FILE_H

#include <stdint.h>

#include <string>
#include <vector>

namespace nivalo_check
{
// A value after "is": true, false, null, a number or a JSON string.
struct Literal
{
    enum Type
    {
        Null,
        True,
        False,
        Number,
        Text
    } type = Null;
    double number = 0.0;
    std::string text; // a string's characters, unescaped
};

// What start and set give: a driven pin, an analog voltage or a sensor's field.
struct Input
{
    enum Type
    {
        Pin,
        Analog,
        Field
    } type = Pin;
    int pin = -1;
    bool high = false;
    int millivolts = 0;
    std::string sensor;
    std::string field;
    std::string unit;
    double value = 0.0;
};

struct Expect
{
    enum Type
    {
        PinIs,       // within: pin <pin> is high|low
        Read,        // within: <sensor> was read
        CallSucceeded,
        Value,       // within: <name> is <value> [+- <tolerance>]
        PinStays,    // for: pin <pin> stays high|low
        NotRead      // for: <sensor> is not read
    } type = PinIs;
    int pin = -1;
    bool high = false;
    std::string sensor;
    std::string name;
    Literal value;
    bool hasTolerance = false;
    double tolerance = 0.0;
    int callLine = 0; // CallSucceeded: the line of the newest call above
};

struct Statement
{
    enum Kind
    {
        Checks,
        Sensor,
        Start,
        Set,
        Release,
        Advance,
        Call,
        Within,
        For
    } kind = Checks;
    int line = 0;
    // Sensor
    std::string sensor;
    std::string part;
    int address = 0;
    // Start, Set
    Input input;
    // Release
    int pin = -1;
    // Advance, Within, For
    uint64_t ms = 0U;
    // Call: the function and its arguments as written (a JSON object)
    std::string function;
    std::string arguments;
    // Within, For
    Expect expect;
};

struct File
{
    bool ok = false;
    std::vector<Statement> statements;
    int errorLine = 0;
    int errorColumn = 0;
    std::string error;
};

File parse(const std::string &text);

// A statement as JSON, in the shapes of checks/examples.json.
std::string statementJson(const Statement &statement);
// A string as a JSON string, quotes included.
std::string jsonString(const std::string &text);
// A number as the shortest decimal that reads back the same.
std::string jsonNumber(double value);
} // namespace nivalo_check

#endif
