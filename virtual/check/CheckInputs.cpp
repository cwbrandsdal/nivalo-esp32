// What the virtual board takes from outside (CheckInputs.h): a device run's wiring and its inputs, read with the
// language's own reader, applied to the pin table (NivaloVirtualBoard.h, nivaloVirtualPinOutside()) and to check
// mode's sensor models, and kept in the run's memory for the next start.
#include "CheckInputs.h"

#include "CheckFile.h"
#include "CheckMode.h"
#include "CheckPins.h"
#include "CheckWire.h"

#include <NivaloVirtualBoard.h>
#include <soc/soc_caps.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mutex>
#include <string>
#include <vector>

// The pins with an ADC channel (Arduino.cpp, soc_caps.h's NIVALO_VIRTUAL_ADC_GPIO_MASK).
bool nivaloVirtualPinHasAdc(int pin);

namespace
{
const size_t LineBytesMax = 256U;
const size_t WhyBytesMax = 256U;
const size_t SensorsMax = 8U; // checks/grammar.md: a file has at most 8 sensors
const size_t FieldsMax = sizeof(nivalo_check::PartSpec::fields) / sizeof(nivalo_check::PartSpec::fields[0]);
const int PinsMax = 64;
static_assert(SOC_GPIO_PIN_COUNT <= PinsMax, "every GPIO has its place in the run's memory");

const char NotOneLine[] = "an input is one line of 1 to 256 bytes of UTF-8, without a line end or a control character";
const char OnlySetAndRelease[] = "only set and release lines are inputs";

std::recursive_mutex &sensorsLock()
{
    static std::recursive_mutex lock;
    return lock;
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

void say(const std::string &line)
{
    const std::string text = "[virtual board] " + line + "\r\n";
    nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(text.data()), text.size());
}

uint32_t crc32(const uint8_t *data, size_t length, uint32_t crc = 0U)
{
    crc = ~crc;
    for (size_t i = 0U; i < length; ++i)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

// 1 to 256 bytes of UTF-8 (shortest forms, no surrogates, at most U+10FFFF) without a control character (C0, DEL,
// C1), as the platform checks it (RunInputRules.ValidLine).
bool oneLine(const std::string &line)
{
    if (line.empty() || line.size() > LineBytesMax) return false;
    const unsigned char *at = reinterpret_cast<const unsigned char *>(line.data());
    const unsigned char *end = at + line.size();
    while (at < end)
    {
        const unsigned char first = *at;
        if (first < 0x20U || first == 0x7FU) return false;
        if (first < 0x80U)
        {
            ++at;
            continue;
        }
        size_t length = 0U;
        uint32_t code = 0U;
        if (first >= 0xC2U && first <= 0xDFU) length = 2U, code = first & 0x1FU;
        else if (first >= 0xE0U && first <= 0xEFU) length = 3U, code = first & 0x0FU;
        else if (first >= 0xF0U && first <= 0xF4U) length = 4U, code = first & 0x07U;
        else return false;
        if ((size_t)(end - at) < length) return false;
        for (size_t i = 1U; i < length; ++i)
        {
            if ((at[i] & 0xC0U) != 0x80U) return false;
            code = (code << 6) | (at[i] & 0x3FU);
        }
        if ((length == 3U && code < 0x800U) || (length == 4U && (code < 0x10000U || code > 0x10FFFFU))) return false;
        if (code >= 0xD800U && code <= 0xDFFFU) return false;
        if (code >= 0x80U && code <= 0x9FU) return false;
        at += length;
    }
    return true;
}

// Words for an 'O' record: at most 256 bytes, cut on a character's boundary (a long word the reader quotes).
std::string fitted(const std::string &why)
{
    if (why.size() <= WhyBytesMax) return why;
    size_t cut = WhyBytesMax - 3U;
    while (cut > 0U && (static_cast<unsigned char>(why[cut]) & 0xC0U) == 0x80U) --cut;
    return why.substr(0, cut) + "...";
}

std::string answer(uint32_t number, bool applied, const std::string &why)
{
    std::string payload;
    for (int shift = 0; shift < 32; shift += 8) payload.push_back((char)((number >> shift) & 0xFFU));
    payload.push_back(applied ? (char)0 : (char)1);
    if (!applied) payload += fitted(why);
    return payload;
}

// A device run's wiring: its sensors, in the file's order (the run's memory numbers them so), and their lines as
// written, which an input is read after.
struct WiredSensor
{
    std::string name;
    const nivalo_check::PartSpec *part;
};
struct Wiring
{
    std::string text;
    std::vector<nivalo_check::Statement> placing; // the sensor and start lines
    std::vector<std::string> sensorLines;
    std::vector<WiredSensor> sensors;
};
Wiring &wiring()
{
    static Wiring wired;
    return wired;
}

// What the inputs hold, as the run's memory keeps it: every pin's level and voltage from outside (-1 for none), every
// sensor field's value, and the last input's number with its answer. Two copies in the run's memory, written in turn:
// a start reads the newer one that is whole, so a program that ends while it writes leaves the one before.
struct Kept
{
    uint32_t generation; // 0: never written
    uint32_t wiring;     // the wiring's CRC: a start with another file doesn't take it
    uint32_t last;       // the last input's number, 0 for none
    uint8_t lastApplied;
    uint8_t reserved;
    uint16_t whyLength;
    char why[WhyBytesMax];
    int8_t level[PinsMax];
    int16_t millivolts[PinsMax];
    double field[SensorsMax][FieldsMax];
    uint32_t crc; // of everything before it
};

std::mutex &stateLock()
{
    static std::mutex lock;
    return lock;
}
Kept current; // under stateLock()
std::once_flag startOnce;

uint32_t keptCrc(const Kept &kept) { return crc32(reinterpret_cast<const uint8_t *>(&kept), offsetof(Kept, crc)); }

bool loadKept(Kept *out)
{
    size_t length = 0U;
    const uint8_t *memory = nivaloVirtualRunMemory(&length);
    if (length < 2U * sizeof(Kept)) return false;
    bool found = false;
    for (int copy = 0; copy < 2; ++copy)
    {
        Kept each;
        memcpy(&each, memory + (size_t)copy * sizeof(Kept), sizeof(Kept));
        if (each.generation == 0U || each.crc != keptCrc(each) || each.wiring != current.wiring) continue;
        if (each.whyLength > WhyBytesMax) continue;
        if (!found || each.generation > out->generation) *out = each;
        found = true;
    }
    return found;
}

void keep(Kept *state)
{
    size_t length = 0U;
    uint8_t *memory = nivaloVirtualRunMemory(&length);
    if (length < 2U * sizeof(Kept)) return;
    // The older copy (or a broken one) is overwritten; the newer stays whole meanwhile.
    Kept copies[2];
    memcpy(copies, memory, sizeof(copies));
    uint32_t newest = 0U;
    int target = 0;
    for (int copy = 0; copy < 2; ++copy)
    {
        const bool whole = copies[copy].generation != 0U && copies[copy].crc == keptCrc(copies[copy]);
        if (whole && copies[copy].generation >= newest)
        {
            newest = copies[copy].generation;
            target = 1 - copy;
        }
    }
    state->generation = newest + 1U;
    state->crc = keptCrc(*state);
    memcpy(memory + (size_t)target * sizeof(Kept), state, sizeof(Kept));
}

int sensorIndex(const std::string &name)
{
    const std::vector<WiredSensor> &sensors = wiring().sensors;
    for (size_t i = 0U; i < sensors.size(); ++i)
    {
        if (sensors[i].name == name) return (int)i;
    }
    return -1;
}

int fieldIndex(const nivalo_check::PartSpec &part, const std::string &field)
{
    for (size_t i = 0U; i < FieldsMax && part.fields[i].field != nullptr; ++i)
    {
        if (field == part.fields[i].field) return (int)i;
    }
    return -1;
}

void setField(const std::string &sensor, const std::string &field, double value, uint64_t at)
{
    NivaloSensorsGuard guard;
    nivaloCheckWireSet(sensor, field, value, at);
    nivaloCheckPinsSet(sensor, field, value, at);
}

// What a start applies: the pins' levels and voltages, and every field, from time 0 (before setup()).
void applyAll(const Kept &state)
{
    for (int pin = 0; pin < PinsMax; ++pin)
    {
        if (state.level[pin] >= 0)
            (void)nivaloVirtualPinOutside(pin, state.level[pin] != 0 ? NIVALO_VIRTUAL_OUTSIDE_HIGH : NIVALO_VIRTUAL_OUTSIDE_LOW,
                                          0U, false);
        if (state.millivolts[pin] >= 0)
            (void)nivaloVirtualPinOutside(pin, NIVALO_VIRTUAL_OUTSIDE_MILLIVOLTS, (uint16_t)state.millivolts[pin], false);
    }
    const std::vector<WiredSensor> &sensors = wiring().sensors;
    for (size_t i = 0U; i < sensors.size(); ++i)
    {
        for (size_t j = 0U; j < FieldsMax && sensors[i].part->fields[j].field != nullptr; ++j)
            setField(sensors[i].name, sensors[i].part->fields[j].field, state.field[i][j], 0U);
    }
}

bool readFile(const char *path, std::string *text)
{
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    char buffer[4096];
    size_t got = 0U;
    while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0U)
    {
        text->append(buffer, got);
        if (text->size() > 1024U * 1024U) break;
    }
    fclose(file);
    return true;
}

// NIVALO_VIRTUAL_WIRING's file: true with its sensors placed, or false (one serial line says why) with nothing wired.
bool readWiring()
{
    const char *path = getenv("NIVALO_VIRTUAL_WIRING");
    if (path == nullptr || path[0] == '\0') return false;
    const char *slash = strrchr(path, '/');
    const std::string name = slash != nullptr ? slash + 1 : path;
    std::string text;
    if (!readFile(path, &text))
    {
        say(name + " can't be read; nothing is wired");
        return false;
    }
    const nivalo_check::File parsed = nivalo_check::parse(text);
    if (!parsed.ok)
    {
        say(format("%s line %d: %s; nothing is wired", name.c_str(), parsed.errorLine, parsed.error.c_str()));
        return false;
    }
    nivalo_check::File placing;
    placing.ok = true;
    for (const nivalo_check::Statement &statement : parsed.statements)
    {
        if (statement.kind == nivalo_check::Statement::Sensor || statement.kind == nivalo_check::Statement::Start)
            placing.statements.push_back(statement);
    }
    int line = 0;
    std::string why;
    if (!nivaloCheckChipAllows(placing, &line, &why))
    {
        say(format("%s line %d: %s; nothing is wired", name.c_str(), line, why.c_str()));
        return false;
    }
    Wiring &wired = wiring();
    wired.text = text;
    wired.placing = placing.statements;
    std::vector<std::string> lines;
    size_t from = 0U;
    for (;;)
    {
        const size_t end = text.find('\n', from);
        std::string each = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
        if (!each.empty() && each.back() == '\r') each.pop_back();
        lines.push_back(each);
        if (end == std::string::npos) break;
        from = end + 1U;
    }
    NivaloSensorsGuard guard;
    for (const nivalo_check::Statement &statement : wired.placing)
    {
        if (statement.kind != nivalo_check::Statement::Sensor || wired.sensors.size() >= SensorsMax) continue;
        if (statement.address < 0) nivaloCheckPinsAttach(statement.sensor, statement.part, statement.pin);
        else nivaloCheckWireAttach(statement.sensor, statement.part, statement.address);
        wired.sensorLines.push_back(lines[(size_t)statement.line - 1U]);
        wired.sensors.push_back({statement.sensor, nivalo_check::partNamed(statement.part)});
    }
    return true;
}

// The inputs' state at a first start: nothing on the pins, the fields at their parts' start values, then the
// wiring's start lines.
void startState(Kept *state)
{
    memset(state, 0, sizeof(*state));
    memset(state->level, 0xFF, sizeof(state->level));
    memset(state->millivolts, 0xFF, sizeof(state->millivolts));
    const Wiring &wired = wiring();
    state->wiring = wired.text.empty() ? 0U : crc32(reinterpret_cast<const uint8_t *>(wired.text.data()), wired.text.size());
    for (size_t i = 0U; i < wired.sensors.size(); ++i)
    {
        for (size_t j = 0U; j < FieldsMax && wired.sensors[i].part->fields[j].field != nullptr; ++j)
            state->field[i][j] = wired.sensors[i].part->fields[j].start;
    }
    for (const nivalo_check::Statement &statement : wired.placing)
    {
        if (statement.kind != nivalo_check::Statement::Start) continue;
        const nivalo_check::Input &input = statement.input;
        if (input.type == nivalo_check::Input::Pin) state->level[input.pin] = input.high ? 1 : 0;
        else if (input.type == nivalo_check::Input::Analog) state->millivolts[input.pin] = (int16_t)input.millivolts;
        else
        {
            const int sensor = sensorIndex(input.sensor);
            const int field = sensor < 0 ? -1 : fieldIndex(*wired.sensors[(size_t)sensor].part, input.field);
            if (field >= 0) state->field[sensor][field] = input.value;
        }
    }
}

// One input's line, read and applied to the board and to next: true, or false with why.
bool apply(const std::string &line, Kept *next, std::string *why)
{
    if (!oneLine(line))
    {
        *why = NotOneLine;
        return false;
    }
    // Only these two: a line of any other kind is refused before the reader, whatever else is wrong with it.
    size_t from = 0U;
    while (from < line.size() && line[from] == ' ') ++from;
    const size_t space = line.find(' ', from);
    const std::string first = line.substr(from, space == std::string::npos ? std::string::npos : space - from);
    if (first != "set" && first != "release")
    {
        *why = OnlySetAndRelease;
        return false;
    }
    const Wiring &wired = wiring();
    std::string text = "checks 1";
    for (const std::string &each : wired.sensorLines) text += "\n" + each;
    text += "\n" + line;
    const nivalo_check::File parsed = nivalo_check::parse(text);
    if (!parsed.ok)
    {
        *why = parsed.error;
        return false;
    }
    const nivalo_check::Statement &statement = parsed.statements.back();
    if (statement.line != (int)wired.sensorLines.size() + 2 ||
        (statement.kind != nivalo_check::Statement::Set && statement.kind != nivalo_check::Statement::Release))
    {
        *why = OnlySetAndRelease;
        return false;
    }
    int pin = -1;
    bool analog = false;
    if (statement.kind == nivalo_check::Statement::Release) pin = statement.pin;
    else if (statement.input.type != nivalo_check::Input::Field)
    {
        pin = statement.input.pin;
        analog = statement.input.type == nivalo_check::Input::Analog;
    }
    if (pin >= 0 && !nivaloVirtualPinExists(pin))
    {
        *why = format("GPIO %d doesn't exist on the %s", pin, nivaloCheckChipName());
        return false;
    }
    if (analog && !nivaloVirtualPinHasAdc(pin))
    {
        *why = format("GPIO %d has no ADC on the %s", pin, nivaloCheckChipName());
        return false;
    }
    if (statement.kind == nivalo_check::Statement::Release)
    {
        (void)nivaloVirtualPinOutside(pin, NIVALO_VIRTUAL_OUTSIDE_RELEASE, 0U, false);
        next->level[pin] = -1;
        next->millivolts[pin] = -1;
        return true;
    }
    const nivalo_check::Input &input = statement.input;
    if (input.type == nivalo_check::Input::Field)
    {
        const int sensor = sensorIndex(input.sensor);
        const int field = sensor < 0 ? -1 : fieldIndex(*wired.sensors[(size_t)sensor].part, input.field);
        if (field < 0)
        {
            // The reader placed only the wiring's sensors, so this doesn't happen; refused all the same.
            *why = format("no sensor named \"%s\" above", input.sensor.c_str());
            return false;
        }
        setField(input.sensor, input.field, input.value, nivaloVirtualMicros());
        next->field[sensor][field] = input.value;
        return true;
    }
    const bool level = input.type == nivalo_check::Input::Pin;
    const NivaloVirtualOutside what =
        level ? (input.high ? NIVALO_VIRTUAL_OUTSIDE_HIGH : NIVALO_VIRTUAL_OUTSIDE_LOW) : NIVALO_VIRTUAL_OUTSIDE_MILLIVOLTS;
    if (!nivaloVirtualPinOutside(pin, what, level ? 0U : (uint16_t)input.millivolts, true))
    {
        *why = format("GPIO %d is the sketch's output; an input can't drive it", pin);
        return false;
    }
    if (level) next->level[pin] = input.high ? 1 : 0;
    else next->millivolts[pin] = (int16_t)input.millivolts;
    return true;
}
} // namespace

NivaloSensorsGuard::NivaloSensorsGuard() : _held(!nivaloCheckMode())
{
    if (_held) sensorsLock().lock();
}

NivaloSensorsGuard::~NivaloSensorsGuard()
{
    if (_held) sensorsLock().unlock();
}

const char *nivaloCheckChipName()
{
#if defined(NIVALO_VIRTUAL_CHIP_ESP32S2)
    return "ESP32-S2";
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32S3)
    return "ESP32-S3";
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32C3)
    return "ESP32-C3";
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32C6)
    return "ESP32-C6";
#else
    return "ESP32";
#endif
}

bool nivaloCheckChipAllows(const nivalo_check::File &file, int *line, std::string *why)
{
    for (const nivalo_check::Statement &statement : file.statements)
    {
        int pin = -1;
        bool output = false;
        bool analog = false;
        if ((statement.kind == nivalo_check::Statement::Start || statement.kind == nivalo_check::Statement::Set))
        {
            if (statement.input.type == nivalo_check::Input::Pin) pin = statement.input.pin;
            if (statement.input.type == nivalo_check::Input::Analog)
            {
                pin = statement.input.pin;
                analog = true;
            }
        }
        else if (statement.kind == nivalo_check::Statement::Release)
        {
            pin = statement.pin;
        }
        else if (statement.kind == nivalo_check::Statement::Sensor && statement.address < 0)
        {
            // A sensor on a pin: the board drives its line (a start signal, a 1-Wire slot).
            pin = statement.pin;
            output = true;
        }
        else if ((statement.kind == nivalo_check::Statement::Within || statement.kind == nivalo_check::Statement::For) &&
                 (statement.expect.type == nivalo_check::Expect::PinIs ||
                  statement.expect.type == nivalo_check::Expect::PinStays))
        {
            pin = statement.expect.pin;
            output = true;
        }
        if (pin < 0) continue;
        *line = statement.line;
        if (!nivaloVirtualPinExists(pin))
        {
            *why = format("GPIO %d doesn't exist on the %s", pin, nivaloCheckChipName());
            return false;
        }
        if (output && !nivaloVirtualPinCanOutput(pin))
        {
            *why = format("GPIO %d is input only", pin);
            return false;
        }
        if (analog && !nivaloVirtualPinHasAdc(pin))
        {
            *why = format("GPIO %d has no ADC on the %s", pin, nivaloCheckChipName());
            return false;
        }
    }
    return true;
}

void nivaloInputsStart()
{
    if (nivaloCheckMode()) return;
    std::call_once(startOnce, []() {
        (void)readWiring();
        std::lock_guard<std::mutex> guard(stateLock());
        startState(&current);
        Kept kept;
        if (loadKept(&kept)) current = kept;
        applyAll(current);
    });
}

std::string nivaloInputsReceive(const uint8_t *payload, size_t length)
{
    if (payload == nullptr || length < 5U) return "";
    const uint32_t number =
        (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) | ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
    if (number == 0U) return "";
    if (nivaloCheckMode()) return answer(number, false, "a check takes no inputs");
    nivaloInputsStart();
    std::lock_guard<std::mutex> guard(stateLock());
    if (number == current.last)
        return answer(number, current.lastApplied != 0U, std::string(current.why, current.whyLength));
    if (number < current.last) return answer(number, false, format("input %u is out of order: the last was %u",
                                                                   (unsigned)number, (unsigned)current.last));
    // Applied, then kept, then answered. A program that ends before it kept the input loses it with its own
    // memory, and the reader sends it again; one that ends after has kept the answer it gives again.
    Kept next = current;
    std::string why;
    const bool applied =
        apply(std::string(reinterpret_cast<const char *>(payload) + 4, length - 4U), &next, &why);
    if (!applied) next = current;
    const std::string words = applied ? std::string() : fitted(why);
    next.last = number;
    next.lastApplied = applied ? 1U : 0U;
    next.whyLength = (uint16_t)words.size();
    memset(next.why, 0, sizeof(next.why));
    memcpy(next.why, words.data(), words.size());
    keep(&next);
    current = next;
    return answer(number, applied, words);
}
