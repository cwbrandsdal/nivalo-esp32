// Reads a checks file as checks/grammar.md says, word by word, and refuses it at the first thing wrong.
#include "CheckFile.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <set>

namespace nivalo_check
{
namespace
{
const size_t MaxBytes = 16384U;
const int MaxLines = 128;
const size_t MaxSensors = 8U;
const size_t MaxArgumentBytes = 1024U;
const uint64_t MaxMs = 6ULL * 3600ULL * 1000ULL;

const PartSpec Parts[] = {
    {"bme280", true, false, 0x76, 0x77, 0, "at 0x76 or 0x77",
     {{"temperature", "C", -40.0, 85.0, 20.0}, {"humidity", "%RH", 0.0, 100.0, 50.0}, {"pressure", "hPa", 300.0, 1100.0, 1013.25}}},
    {"bmp280", true, false, 0x76, 0x77, 0, "at 0x76 or 0x77",
     {{"temperature", "C", -40.0, 85.0, 20.0}, {"pressure", "hPa", 300.0, 1100.0, 1013.25}}},
    {"ina219", true, false, 0x40, 0x4f, 0, "at 0x40 to 0x4f",
     {{"current", "mA", -2000.0, 2000.0, 0.0}, {"voltage", "V", 0.0, 26.0, 0.0}}},
    {"si7021", false, false, 0x40, 0x40, 0, "at 0x40",
     {{"temperature", "C", -40.0, 125.0, 20.0}, {"humidity", "%RH", 0.0, 100.0, 50.0}}},
    {"sht31", false, false, 0x44, 0x45, 0, "at 0x44 or 0x45",
     {{"temperature", "C", -40.0, 125.0, 20.0}, {"humidity", "%RH", 0.0, 100.0, 50.0}}},
    {"bh1750", false, false, 0x23, 0x23, 0x5c, "at 0x23 or 0x5c", {{"light", "lx", 0.0, 54612.0, 0.0}}},
    {"ds18b20", false, true, 0, -1, 0, "on a pin", {{"temperature", "C", -55.0, 125.0, 20.0}}},
    {"dht22", false, true, 0, -1, 0, "on a pin", {{"temperature", "C", -40.0, 80.0, 20.0}, {"humidity", "%RH", 0.0, 100.0, 50.0}}},
    {"bme680", false, false, 0x76, 0x77, 0, "at 0x76 or 0x77", {}},
};

const char *const Keywords[] = {"checks", "sensor", "start", "set",  "release", "advance",
                                "call",   "within", "for",   "pin",  "analog"};

bool isSpace(char c) { return c == ' ' || c == '\t'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isLower(char c) { return c >= 'a' && c <= 'z'; }
bool isLetter(char c) { return isLower(c) || (c >= 'A' && c <= 'Z'); }

// The refusal: the first one found wins.
struct Refusal
{
    int column;
    std::string error;
};

// One line's words, read from left to right. Columns count bytes from 1.
class Line
{
public:
    explicit Line(const std::string &text) : _text(text), _at(0U) {}

    bool done()
    {
        skip();
        return _at >= _text.size();
    }
    int column()
    {
        skip();
        return (int)_at + 1;
    }
    // The next word (up to a space or tab); empty at the end.
    std::string word()
    {
        skip();
        const size_t start = _at;
        while (_at < _text.size() && !isSpace(_text[_at])) ++_at;
        return _text.substr(start, _at - start);
    }
    std::string peek()
    {
        const size_t at = _at;
        std::string next = word();
        _at = at;
        return next;
    }
    // Everything left on the line.
    std::string rest()
    {
        skip();
        std::string all = _text.substr(_at);
        _at = _text.size();
        return all;
    }
    char current()
    {
        skip();
        return _at < _text.size() ? _text[_at] : '\0';
    }
    const std::string &text() const { return _text; }
    size_t position() const { return _at; }
    void moveTo(size_t at) { _at = at; }

private:
    void skip()
    {
        while (_at < _text.size() && isSpace(_text[_at])) ++_at;
    }
    std::string _text;
    size_t _at;
};

bool validUtf8(const std::string &text)
{
    size_t i = 0U;
    while (i < text.size())
    {
        const unsigned char c = (unsigned char)text[i];
        if (c < 0x80U)
        {
            if ((c < 0x20U && c != '\t') || c == 0x7fU) return false;
            ++i;
            continue;
        }
        size_t length = 0U;
        uint32_t point = 0U;
        if ((c & 0xe0U) == 0xc0U)
        {
            length = 2U;
            point = c & 0x1fU;
        }
        else if ((c & 0xf0U) == 0xe0U)
        {
            length = 3U;
            point = c & 0x0fU;
        }
        else if ((c & 0xf8U) == 0xf0U)
        {
            length = 4U;
            point = c & 0x07U;
        }
        else
        {
            return false;
        }
        if (i + length > text.size()) return false;
        for (size_t k = 1U; k < length; ++k)
        {
            const unsigned char next = (unsigned char)text[i + k];
            if ((next & 0xc0U) != 0x80U) return false;
            point = (point << 6U) | (next & 0x3fU);
        }
        const uint32_t smallest[] = {0U, 0U, 0x80U, 0x800U, 0x10000U};
        if (point < smallest[length] || point > 0x10ffffU || (point >= 0xd800U && point <= 0xdfffU)) return false;
        if (point >= 0x80U && point < 0xa0U) return false; // C1 controls
        i += length;
    }
    return true;
}

bool parseTime(const std::string &word, uint64_t *ms)
{
    size_t digits = 0U;
    while (digits < word.size() && isDigit(word[digits])) ++digits;
    if (digits == 0U || digits > 9U) return false;
    const uint64_t number = strtoull(word.substr(0, digits).c_str(), NULL, 10);
    const std::string unit = word.substr(digits);
    uint64_t scale = 0U;
    if (unit == "ms") scale = 1U;
    else if (unit == "s") scale = 1000U;
    else if (unit == "m") scale = 60000U;
    else if (unit == "h") scale = 3600000U;
    else return false;
    const uint64_t value = number * scale;
    if (value < 1U || value > MaxMs) return false;
    *ms = value;
    return true;
}

bool parseNumber(const std::string &word, double *value)
{
    size_t i = 0U;
    if (i < word.size() && word[i] == '-') ++i;
    const size_t first = i;
    while (i < word.size() && isDigit(word[i])) ++i;
    // The whole part is held exactly: at most 2^53, compared as digits (a double would round it).
    const std::string whole = word.substr(first, i - first);
    if (whole.empty() || whole.size() > 16U || (whole.size() == 16U && whole > "9007199254740992")) return false;
    if (i < word.size())
    {
        if (word[i] != '.') return false;
        ++i;
        const size_t fraction = i;
        while (i < word.size() && isDigit(word[i])) ++i;
        if (i == fraction || i - fraction > 6U || i != word.size()) return false;
    }
    *value = strtod(word.c_str(), NULL);
    return isfinite(*value) != 0;
}

bool parsePinNumber(const std::string &word, int *pin)
{
    if (word.empty() || word.size() > 2U) return false;
    for (char c : word)
    {
        if (!isDigit(c)) return false;
    }
    const int value = atoi(word.c_str());
    if (value > 63) return false;
    *pin = value;
    return true;
}

bool isSensorName(const std::string &word)
{
    if (word.empty() || word.size() > 32U || !isLower(word[0])) return false;
    for (char c : word)
    {
        if (!isLower(c) && !isDigit(c) && c != '_') return false;
    }
    for (const char *keyword : Keywords)
    {
        if (word == keyword) return false;
    }
    return true;
}

// The SDK's name rule: ^[A-Za-z][A-Za-z0-9_.-]{0,63}$.
bool isName(const std::string &word)
{
    if (word.empty() || word.size() > 64U || !isLetter(word[0])) return false;
    for (char c : word)
    {
        if (!isLetter(c) && !isDigit(c) && c != '_' && c != '.' && c != '-') return false;
    }
    return true;
}

// --- A small strict JSON reader for the call's arguments and string values ------------------------

class Json
{
public:
    Json(const std::string &text, size_t at) : _text(text), _at(at) {}
    size_t at() const { return _at; }

    bool string(std::string *out)
    {
        if (_at >= _text.size() || _text[_at] != '"') return false;
        ++_at;
        std::string value;
        while (_at < _text.size())
        {
            const unsigned char c = (unsigned char)_text[_at];
            if (c == '"')
            {
                ++_at;
                if (out != NULL) *out = value;
                return true;
            }
            if (c < 0x20U) return false;
            if (c != '\\')
            {
                value += (char)c;
                ++_at;
                continue;
            }
            if (++_at >= _text.size()) return false;
            const char escape = _text[_at++];
            switch (escape)
            {
            case '"': value += '"'; break;
            case '\\': value += '\\'; break;
            case '/': value += '/'; break;
            case 'b': value += '\b'; break;
            case 'f': value += '\f'; break;
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            case 'u':
            {
                uint32_t point = 0U;
                if (!hex4(&point)) return false;
                if (point >= 0xd800U && point <= 0xdbffU)
                {
                    uint32_t low = 0U;
                    if (_at + 1U >= _text.size() || _text[_at] != '\\' || _text[_at + 1U] != 'u') return false;
                    _at += 2U;
                    if (!hex4(&low) || low < 0xdc00U || low > 0xdfffU) return false;
                    point = 0x10000U + ((point - 0xd800U) << 10U) + (low - 0xdc00U);
                }
                else if (point >= 0xdc00U && point <= 0xdfffU)
                {
                    return false;
                }
                utf8(point, &value);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool value(int depth)
    {
        if (depth > 32) return false;
        space();
        if (_at >= _text.size()) return false;
        const char c = _text[_at];
        if (c == '{') return object(depth);
        if (c == '[')
        {
            ++_at;
            space();
            if (_at < _text.size() && _text[_at] == ']')
            {
                ++_at;
                return true;
            }
            for (;;)
            {
                if (!value(depth + 1)) return false;
                space();
                if (_at < _text.size() && _text[_at] == ',')
                {
                    ++_at;
                    continue;
                }
                if (_at < _text.size() && _text[_at] == ']')
                {
                    ++_at;
                    return true;
                }
                return false;
            }
        }
        if (c == '"') return string(NULL);
        if (literal("true") || literal("false") || literal("null")) return true;
        return number();
    }

    bool object(int depth)
    {
        if (_at >= _text.size() || _text[_at] != '{') return false;
        ++_at;
        std::set<std::string> keys;
        space();
        if (_at < _text.size() && _text[_at] == '}')
        {
            ++_at;
            return true;
        }
        for (;;)
        {
            space();
            std::string key;
            if (!string(&key) || !keys.insert(key).second) return false;
            space();
            if (_at >= _text.size() || _text[_at] != ':') return false;
            ++_at;
            if (!value(depth + 1)) return false;
            space();
            if (_at < _text.size() && _text[_at] == ',')
            {
                ++_at;
                continue;
            }
            if (_at < _text.size() && _text[_at] == '}')
            {
                ++_at;
                return true;
            }
            return false;
        }
    }

    void space()
    {
        while (_at < _text.size() &&
               (_text[_at] == ' ' || _text[_at] == '\t' || _text[_at] == '\n' || _text[_at] == '\r'))
            ++_at;
    }

private:
    bool hex4(uint32_t *point)
    {
        if (_at + 4U > _text.size()) return false;
        uint32_t value = 0U;
        for (int k = 0; k < 4; ++k)
        {
            const char c = _text[_at++];
            value <<= 4U;
            if (isDigit(c)) value |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') value |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        *point = value;
        return true;
    }
    static void utf8(uint32_t point, std::string *out)
    {
        if (point < 0x80U)
        {
            *out += (char)point;
        }
        else if (point < 0x800U)
        {
            *out += (char)(0xc0U | (point >> 6U));
            *out += (char)(0x80U | (point & 0x3fU));
        }
        else if (point < 0x10000U)
        {
            *out += (char)(0xe0U | (point >> 12U));
            *out += (char)(0x80U | ((point >> 6U) & 0x3fU));
            *out += (char)(0x80U | (point & 0x3fU));
        }
        else
        {
            *out += (char)(0xf0U | (point >> 18U));
            *out += (char)(0x80U | ((point >> 12U) & 0x3fU));
            *out += (char)(0x80U | ((point >> 6U) & 0x3fU));
            *out += (char)(0x80U | (point & 0x3fU));
        }
    }
    bool literal(const char *word)
    {
        const size_t length = strlen(word);
        if (_text.compare(_at, length, word) != 0) return false;
        _at += length;
        return true;
    }
    bool number()
    {
        const size_t start = _at;
        if (_at < _text.size() && _text[_at] == '-') ++_at;
        if (_at >= _text.size() || !isDigit(_text[_at])) return false;
        if (_text[_at] == '0') ++_at;
        else
            while (_at < _text.size() && isDigit(_text[_at])) ++_at;
        if (_at < _text.size() && _text[_at] == '.')
        {
            ++_at;
            if (_at >= _text.size() || !isDigit(_text[_at])) return false;
            while (_at < _text.size() && isDigit(_text[_at])) ++_at;
        }
        if (_at < _text.size() && (_text[_at] == 'e' || _text[_at] == 'E'))
        {
            ++_at;
            if (_at < _text.size() && (_text[_at] == '+' || _text[_at] == '-')) ++_at;
            if (_at >= _text.size() || !isDigit(_text[_at])) return false;
            while (_at < _text.size() && isDigit(_text[_at])) ++_at;
        }
        return _at > start;
    }

    const std::string &_text;
    size_t _at;
};

// --- The file -------------------------------------------------------------------------------------

struct SensorEntry
{
    std::string name;
    const PartSpec *part;
    int address; // on Wire, else -1
    int pin;     // on a pin, else -1
};

class Reader
{
public:
    File read(const std::string &text)
    {
        File file;
        if (text.size() > MaxBytes)
        {
            refuse(file, 1, 1, "the file is longer than 16,384 bytes");
            return file;
        }
        std::vector<std::string> lines;
        size_t start = 0U;
        while (start < text.size())
        {
            size_t end = text.find('\n', start);
            const bool newline = end != std::string::npos;
            if (!newline) end = text.size();
            std::string line = text.substr(start, end - start);
            if (newline && !line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
            start = end + 1U;
        }
        bool headerSeen = false;
        for (size_t index = 0U; index < lines.size(); ++index)
        {
            const int number = (int)index + 1;
            if (number > MaxLines)
            {
                refuse(file, number, 1, "the file has more than 128 lines");
                return file;
            }
            if (!validUtf8(lines[index]))
            {
                refuse(file, number, 1, "the file isn't UTF-8 text");
                return file;
            }
            Line line(lines[index]);
            if (line.done() || line.current() == '#') continue;
            if (!headerSeen)
            {
                if (line.word() != "checks" || line.word() != "1" || !line.done())
                {
                    refuse(file, number, 1, "the first line must be \"checks 1\"");
                    return file;
                }
                Statement header;
                header.kind = Statement::Checks;
                header.line = number;
                file.statements.push_back(header);
                headerSeen = true;
                continue;
            }
            Statement statement;
            statement.line = number;
            Refusal refusal = {0, ""};
            if (!statementOf(line, &statement, &refusal))
            {
                refuse(file, number, refusal.column, refusal.error);
                return file;
            }
            file.statements.push_back(statement);
        }
        if (!headerSeen)
        {
            refuse(file, 1, 1, "the first line must be \"checks 1\"");
            return file;
        }
        if (total(file.statements) > MaxMs)
        {
            refuse(file, 1, 1, "the checks add up to more than 6 hours");
            return file;
        }
        file.ok = true;
        return file;
    }

private:
    static void refuse(File &file, int line, int column, const std::string &error)
    {
        file.ok = false;
        file.statements.clear();
        file.errorLine = line;
        file.errorColumn = column;
        file.error = error;
    }

    // Every advance, plus the longest time of each group.
    static uint64_t total(const std::vector<Statement> &statements)
    {
        uint64_t sum = 0U;
        uint64_t group = 0U;
        for (const Statement &statement : statements)
        {
            if (statement.kind == Statement::Within || statement.kind == Statement::For)
            {
                if (statement.ms > group) group = statement.ms;
                continue;
            }
            sum += group;
            group = 0U;
            if (statement.kind == Statement::Advance) sum += statement.ms;
        }
        return sum + group;
    }

    bool statementOf(Line &line, Statement *statement, Refusal *refusal)
    {
        const std::string first = line.word();
        if (first == "sensor" || first == "start")
        {
            if (_declarationsDone) return fail(refusal, 1, "sensor and start lines come first");
            if (first == "sensor") return sensor(line, statement, refusal);
            statement->kind = Statement::Start;
            const int column = line.column();
            if (!input(line, &statement->input, refusal)) return false;
            const std::string target = targetOf(statement->input);
            if (!_started.insert(target).second) return fail(refusal, column, "\"" + target + "\" is started twice");
            return leftover(line, refusal);
        }
        _declarationsDone = true;
        if (first == "set")
        {
            statement->kind = Statement::Set;
            return input(line, &statement->input, refusal) && leftover(line, refusal);
        }
        if (first == "release")
        {
            statement->kind = Statement::Release;
            int column = line.column();
            if (line.word() != "pin") return fail(refusal, column, "expected pin");
            column = line.column();
            if (!pinNumber(line, &statement->pin, refusal) || !drivable(statement->pin, column, refusal)) return false;
            return leftover(line, refusal);
        }
        if (first == "advance")
        {
            statement->kind = Statement::Advance;
            return time(line, &statement->ms, refusal) && leftover(line, refusal);
        }
        if (first == "call")
        {
            statement->kind = Statement::Call;
            const int column = line.column();
            const std::string function = line.word();
            if (!isName(function)) return fail(refusal, column, "expected a function name");
            statement->function = function;
            const int argumentsColumn = line.done() ? 1 : line.column();
            std::string arguments = line.rest();
            while (!arguments.empty() && isSpace(arguments.back())) arguments.pop_back();
            Json json(arguments, 0U);
            if (arguments.empty() || arguments.size() > MaxArgumentBytes || !json.object(1))
                return fail(refusal, argumentsColumn, "the arguments must be a JSON object of at most 1,024 bytes");
            json.space();
            if (json.at() != arguments.size())
                return fail(refusal, argumentsColumn, "the arguments must be a JSON object of at most 1,024 bytes");
            statement->arguments = arguments;
            _lastCallLine = statement->line;
            return true;
        }
        if (first == "within")
        {
            statement->kind = Statement::Within;
            return time(line, &statement->ms, refusal) && expectation(line, &statement->expect, refusal) &&
                   leftover(line, refusal);
        }
        if (first == "for")
        {
            statement->kind = Statement::For;
            return time(line, &statement->ms, refusal) && invariant(line, &statement->expect, refusal) &&
                   leftover(line, refusal);
        }
        return fail(refusal, 1, "\"" + first + "\" isn't a line of checks 1");
    }

    bool sensor(Line &line, Statement *statement, Refusal *refusal)
    {
        statement->kind = Statement::Sensor;
        if (_sensors.size() >= MaxSensors) return fail(refusal, 1, "there are more than 8 sensors");
        int column = line.column();
        const std::string name = line.word();
        if (!isSensorName(name)) return fail(refusal, column, "expected a sensor name");
        for (const SensorEntry &each : _sensors)
        {
            if (each.name == name) return fail(refusal, column, "\"" + name + "\" is already a sensor");
        }
        column = line.column();
        const std::string partName = line.word();
        const PartSpec *part = partNamed(partName);
        if (partName.empty()) return fail(refusal, column, "expected a part");
        if (part == NULL) return fail(refusal, column, "\"" + partName + "\" isn't a part checks know");
        if (!part->simulated) return fail(refusal, column, partName + " isn't simulated yet");
        column = line.column();
        const std::string placement = line.word();
        statement->sensor = name;
        statement->part = partName;
        if (placement == "on")
        {
            if (!part->onPin) return fail(refusal, column, partName + " is on Wire, not on a pin");
            if (!keyword(line, "pin")) return fail(refusal, line.column(), "expected pin");
            column = line.column();
            int pin = -1;
            if (!pinNumber(line, &pin, refusal)) return false;
            const std::string where = "pin " + std::to_string(pin);
            if (sensorOnPin(pin) != NULL) return fail(refusal, column, where + " already has a sensor");
            if (_started.count(where) != 0U || _started.count("analog " + std::to_string(pin)) != 0U)
                return fail(refusal, column, where + " is driven by the file");
            statement->address = -1;
            statement->pin = pin;
            _sensors.push_back({name, part, -1, pin});
            return leftover(line, refusal);
        }
        if (placement != "at") return fail(refusal, column, "expected at or on");
        if (part->onPin) return fail(refusal, column, partName + " is on a pin, not on Wire");
        column = line.column();
        const std::string address = line.word();
        if (address.size() != 4U || address[0] != '0' || address[1] != 'x' || !isxdigit((unsigned char)address[2]) ||
            !isxdigit((unsigned char)address[3]))
            return fail(refusal, column, "expected an address such as 0x76");
        const int value = (int)strtol(address.c_str() + 2, NULL, 16);
        if ((value < part->first || value > part->last) && (part->other == 0 || value != part->other))
            return fail(refusal, column, partName + " is " + part->placed);
        char normal[8];
        snprintf(normal, sizeof(normal), "0x%02x", value);
        for (const SensorEntry &each : _sensors)
        {
            if (each.address == value) return fail(refusal, column, std::string(normal) + " already has a sensor");
        }
        statement->address = value;
        _sensors.push_back({name, part, value, -1});
        return leftover(line, refusal);
    }

    const SensorEntry *sensorOnPin(int pin) const
    {
        for (const SensorEntry &each : _sensors)
        {
            if (each.pin == pin) return &each;
        }
        return NULL;
    }

    // A pin the file gives (start, set, release) isn't a sensor's.
    bool drivable(int pin, int column, Refusal *refusal) const
    {
        if (sensorOnPin(pin) == NULL) return true;
        return fail(refusal, column, "pin " + std::to_string(pin) + " has a sensor");
    }

    static std::string targetOf(const Input &input)
    {
        if (input.type == Input::Pin) return "pin " + std::to_string(input.pin);
        if (input.type == Input::Analog) return "analog " + std::to_string(input.pin);
        return input.sensor + "." + input.field;
    }

    const SensorEntry *findSensor(const std::string &name) const
    {
        for (const SensorEntry &each : _sensors)
        {
            if (each.name == name) return &each;
        }
        return NULL;
    }

    bool input(Line &line, Input *input, Refusal *refusal)
    {
        int column = line.column();
        const std::string first = line.word();
        if (first == "pin")
        {
            input->type = Input::Pin;
            column = line.column();
            return pinNumber(line, &input->pin, refusal) && drivable(input->pin, column, refusal) &&
                   level(line, &input->high, refusal);
        }
        if (first == "analog")
        {
            input->type = Input::Analog;
            column = line.column();
            if (!pinNumber(line, &input->pin, refusal) || !drivable(input->pin, column, refusal)) return false;
            column = line.column();
            const std::string millivolts = line.word();
            if (millivolts.empty() || millivolts.size() > 9U ||
                millivolts.find_first_not_of("0123456789") != std::string::npos)
                return fail(refusal, column, "expected a number");
            const long value = atol(millivolts.c_str());
            const int unitColumn = line.column();
            if (line.word() != "mV") return fail(refusal, unitColumn, "expected a unit");
            if (value > 3300L) return fail(refusal, column, millivolts + " mV is outside 0 to 3300");
            input->millivolts = (int)value;
            return true;
        }
        input->type = Input::Field;
        const size_t dot = first.find('.');
        const std::string sensorName = first.substr(0, dot);
        const SensorEntry *sensor = findSensor(sensorName);
        if (first.empty()) return fail(refusal, column, "expected a sensor name");
        if (sensor == NULL) return fail(refusal, column, "no sensor named \"" + sensorName + "\" above");
        const std::string fieldName = dot == std::string::npos ? std::string() : first.substr(dot + 1U);
        const FieldSpec *field = fieldOf(*sensor->part, fieldName);
        if (field == NULL) return fail(refusal, column, std::string(sensor->part->name) + " has no " + fieldName);
        const int numberColumn = line.column();
        const std::string number = line.word();
        double value = 0.0;
        if (!parseNumber(number, &value)) return fail(refusal, numberColumn, "expected a number");
        const int unitColumn = line.column();
        const std::string unit = line.word();
        if (unit.empty()) return fail(refusal, unitColumn, "expected a unit");
        if (unit != field->unit) return fail(refusal, unitColumn, fieldName + " is in " + field->unit);
        if (value < field->min || value > field->max)
            return fail(refusal, numberColumn,
                        number + " " + unit + " is outside " + jsonNumber(field->min) + " to " + jsonNumber(field->max));
        input->sensor = sensorName;
        input->field = fieldName;
        input->unit = unit;
        input->value = value;
        return true;
    }

    bool expectation(Line &line, Expect *expect, Refusal *refusal)
    {
        const int column = line.column();
        const std::string first = line.word();
        if (first == "pin")
        {
            expect->type = Expect::PinIs;
            if (!pinNumber(line, &expect->pin, refusal)) return false;
            if (!keyword(line, "is")) return fail(refusal, line.column(), "expected an expectation");
            return level(line, &expect->high, refusal);
        }
        if (first == "call" && line.peek() == "succeeded")
        {
            (void)line.word();
            if (_lastCallLine == 0) return fail(refusal, column, "call succeeded needs a call above it");
            expect->type = Expect::CallSucceeded;
            expect->callLine = _lastCallLine;
            return true;
        }
        if (!isName(first)) return fail(refusal, column, "expected an expectation");
        if (keyword(line, "was"))
        {
            if (!keyword(line, "read")) return fail(refusal, line.column(), "expected an expectation");
            if (findSensor(first) == NULL) return fail(refusal, column, "no sensor named \"" + first + "\" above");
            expect->type = Expect::Read;
            expect->sensor = first;
            return true;
        }
        if (!keyword(line, "is")) return fail(refusal, line.column(), "expected an expectation");
        expect->type = Expect::Value;
        expect->name = first;
        if (!literal(line, &expect->value, refusal)) return false;
        if (expect->value.type == Literal::Number && line.peek() == "+-")
        {
            (void)line.word();
            const int toleranceColumn = line.column();
            double tolerance = 0.0;
            if (!parseNumber(line.word(), &tolerance) || tolerance < 0.0)
                return fail(refusal, toleranceColumn, "expected a tolerance");
            expect->hasTolerance = true;
            expect->tolerance = tolerance;
        }
        return true;
    }

    bool invariant(Line &line, Expect *expect, Refusal *refusal)
    {
        const int column = line.column();
        const std::string first = line.word();
        if (first == "pin")
        {
            expect->type = Expect::PinStays;
            if (!pinNumber(line, &expect->pin, refusal)) return false;
            if (!keyword(line, "stays")) return fail(refusal, line.column(), "expected an invariant");
            return level(line, &expect->high, refusal);
        }
        if (!isName(first)) return fail(refusal, column, "expected an invariant");
        for (const char *word : {"is", "not", "read"})
        {
            if (!keyword(line, word)) return fail(refusal, line.column(), "expected an invariant");
        }
        if (findSensor(first) == NULL) return fail(refusal, column, "no sensor named \"" + first + "\" above");
        expect->type = Expect::NotRead;
        expect->sensor = first;
        return true;
    }

    bool literal(Line &line, Literal *value, Refusal *refusal)
    {
        const int column = line.column();
        if (line.current() == '"')
        {
            Json json(line.text(), line.position());
            std::string text;
            if (!json.string(&text) || (json.at() < line.text().size() && !isSpace(line.text()[json.at()])))
                return fail(refusal, column, "expected a value");
            line.moveTo(json.at());
            value->type = Literal::Text;
            value->text = text;
            return true;
        }
        const std::string word = line.word();
        if (word == "true") value->type = Literal::True;
        else if (word == "false") value->type = Literal::False;
        else if (word == "null") value->type = Literal::Null;
        else if (parseNumber(word, &value->number)) value->type = Literal::Number;
        else return fail(refusal, column, "expected a value");
        return true;
    }

    // The next word, read only when it is the one expected: a refusal then points at the word that is there.
    static bool keyword(Line &line, const char *expected)
    {
        if (line.peek() != expected) return false;
        (void)line.word();
        return true;
    }

    bool pinNumber(Line &line, int *pin, Refusal *refusal)
    {
        const int column = line.column();
        if (!parsePinNumber(line.word(), pin)) return fail(refusal, column, "expected a pin number");
        return true;
    }

    bool level(Line &line, bool *high, Refusal *refusal)
    {
        const int column = line.column();
        const std::string word = line.word();
        if (word == "high") *high = true;
        else if (word == "low") *high = false;
        else return fail(refusal, column, "expected high or low");
        return true;
    }

    bool time(Line &line, uint64_t *ms, Refusal *refusal)
    {
        const int column = line.column();
        if (!parseTime(line.word(), ms)) return fail(refusal, column, "expected a time such as 2s");
        return true;
    }

    static bool leftover(Line &line, Refusal *refusal)
    {
        if (line.done()) return true;
        const int column = line.column();
        return fail(refusal, column, "\"" + line.word() + "\" is left over");
    }

    static bool fail(Refusal *refusal, int column, const std::string &error)
    {
        refusal->column = column;
        refusal->error = error;
        return false;
    }

    std::vector<SensorEntry> _sensors;
    std::set<std::string> _started;
    bool _declarationsDone = false;
    int _lastCallLine = 0;
};

std::string levelText(bool high) { return high ? "\"high\"" : "\"low\""; }

std::string literalJson(const Literal &value)
{
    switch (value.type)
    {
    case Literal::Null: return "null";
    case Literal::True: return "true";
    case Literal::False: return "false";
    case Literal::Number: return jsonNumber(value.number);
    case Literal::Text: return jsonString(value.text);
    }
    return "null";
}

std::string inputJson(const Input &input)
{
    if (input.type == Input::Pin)
        return "{\"kind\":\"pin\",\"pin\":" + std::to_string(input.pin) + ",\"level\":" + levelText(input.high) + "}";
    if (input.type == Input::Analog)
        return "{\"kind\":\"analog\",\"pin\":" + std::to_string(input.pin) +
               ",\"millivolts\":" + std::to_string(input.millivolts) + "}";
    return "{\"kind\":\"field\",\"sensor\":" + jsonString(input.sensor) + ",\"field\":" + jsonString(input.field) +
           ",\"value\":" + jsonNumber(input.value) + ",\"unit\":" + jsonString(input.unit) + "}";
}

std::string expectJson(const Expect &expect)
{
    switch (expect.type)
    {
    case Expect::PinIs:
        return "{\"kind\":\"pin\",\"pin\":" + std::to_string(expect.pin) + ",\"level\":" + levelText(expect.high) + "}";
    case Expect::PinStays:
        return "{\"kind\":\"pinStays\",\"pin\":" + std::to_string(expect.pin) + ",\"level\":" + levelText(expect.high) +
               "}";
    case Expect::Read: return "{\"kind\":\"read\",\"sensor\":" + jsonString(expect.sensor) + "}";
    case Expect::NotRead: return "{\"kind\":\"notRead\",\"sensor\":" + jsonString(expect.sensor) + "}";
    case Expect::CallSucceeded: return "{\"kind\":\"callSucceeded\"}";
    case Expect::Value:
    {
        std::string json = "{\"kind\":\"value\",\"name\":" + jsonString(expect.name) + ",\"value\":" + literalJson(expect.value);
        if (expect.hasTolerance) json += ",\"tolerance\":" + jsonNumber(expect.tolerance);
        return json + "}";
    }
    }
    return "{}";
}
} // namespace

File parse(const std::string &text)
{
    Reader reader;
    return reader.read(text);
}

const PartSpec *partNamed(const std::string &name)
{
    for (const PartSpec &each : Parts)
    {
        if (name == each.name) return &each;
    }
    return NULL;
}

const FieldSpec *fieldOf(const PartSpec &part, const std::string &field)
{
    for (const FieldSpec &each : part.fields)
    {
        if (each.field != NULL && field == each.field) return &each;
    }
    return NULL;
}

std::string jsonString(const std::string &text)
{
    std::string out = "\"";
    for (unsigned char c : text)
    {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c < 0x20U)
        {
            char escape[8];
            snprintf(escape, sizeof(escape), "\\u%04x", c);
            out += escape;
        }
        else out += (char)c;
    }
    return out + "\"";
}

std::string jsonNumber(double value)
{
    char text[40];
    for (int digits = 1; digits <= 17; ++digits)
    {
        snprintf(text, sizeof(text), "%.*g", digits, value);
        if (strtod(text, NULL) == value) break;
    }
    if (strchr(text, 'e') == NULL) return text;
    // %g answers 1e+06 or 1e-06: written out when that keeps every digit (a whole number up to 10^17, or a fraction
    // with at most 20 decimals), else left as a JSON exponent.
    if (fabs(value) >= 1.0)
    {
        if (fabs(value) < 1e17)
        {
            snprintf(text, sizeof(text), "%.0f", value);
            return text;
        }
        return text;
    }
    char plain[40];
    for (int decimals = 1; decimals <= 20; ++decimals)
    {
        snprintf(plain, sizeof(plain), "%.*f", decimals, value);
        if (strtod(plain, NULL) == value) return plain;
    }
    return text;
}

std::string statementJson(const Statement &statement)
{
    const std::string head = "{\"line\":" + std::to_string(statement.line) + ",\"kind\":";
    switch (statement.kind)
    {
    case Statement::Checks: return head + "\"checks\",\"version\":1}";
    case Statement::Sensor:
    {
        const std::string sensor =
            head + "\"sensor\",\"sensor\":" + jsonString(statement.sensor) + ",\"part\":" + jsonString(statement.part);
        if (statement.address < 0) return sensor + ",\"pin\":" + std::to_string(statement.pin) + "}";
        char address[16];
        snprintf(address, sizeof(address), "0x%02x", statement.address);
        return sensor + ",\"address\":\"" + address + "\"}";
    }
    case Statement::Start: return head + "\"start\",\"input\":" + inputJson(statement.input) + "}";
    case Statement::Set: return head + "\"set\",\"input\":" + inputJson(statement.input) + "}";
    case Statement::Release: return head + "\"release\",\"pin\":" + std::to_string(statement.pin) + "}";
    case Statement::Advance: return head + "\"advance\",\"ms\":" + std::to_string(statement.ms) + "}";
    case Statement::Call:
        return head + "\"call\",\"function\":" + jsonString(statement.function) + ",\"arguments\":" + statement.arguments +
               "}";
    case Statement::Within:
        return head + "\"within\",\"ms\":" + std::to_string(statement.ms) + ",\"expect\":" + expectJson(statement.expect) +
               "}";
    case Statement::For:
        return head + "\"for\",\"ms\":" + std::to_string(statement.ms) + ",\"expect\":" + expectJson(statement.expect) + "}";
    }
    return "{}";
}
} // namespace nivalo_check
