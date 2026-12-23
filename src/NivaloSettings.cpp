#include "NivaloSettings.h"

#include <Arduino.h>
#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "NivaloDeviceStore.h"
#include "NivaloJournal.h"
#include "NivaloServiceWake.h"

#if defined(ARDUINO)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#else
#include <thread>
#endif

// A generation, one NVS blob of its own (NivaloDeviceStore::writeSettings()), of at most RecordBytes:
//   'N' 'V' 1 | owner: the identity's device ID, 36 bytes | write, cat, rev: u32 LE each | count: u8 |
//   count x (name length u8, name, type u8, value: a number as i64 LE, a bool as u8, a text as length u8 and bytes) |
//   CRC-32 of everything before it, u32 LE.
// Which record decides: of the two generations, the complete one of this identity with the higher write number. A
// set or a new catalog's values are written into the other one and read back before they count, so a power cut at
// any byte leaves the generation before it (a torn one fails its CRC and counts as none).
//
// Three copies of each value: the default; the offered one, the newest set's, which the sketch's task copies; the
// present one, which polls report: the offered one once the sketch has copied it (taken()).

namespace
{
const uint8_t RecordVersion = 1U;
const size_t HeaderBytes = 3U + 36U + 12U + 1U;

enum Reason : uint8_t
{
    REASON_NONE = 0,
    REASON_RANGE,
    REASON_TYPE,
    REASON_UNKNOWN,
    REASON_MISSING,
    REASON_STORAGE
};

const char *reasonName(uint8_t reason)
{
    switch (reason)
    {
    case REASON_RANGE: return "range";
    case REASON_TYPE: return "type";
    case REASON_UNKNOWN: return "unknown";
    case REASON_MISSING: return "missing";
    default: return "storage";
    }
}

void putU32(uint8_t *output, uint32_t value)
{
    for (int i = 0; i < 4; i++) output[i] = (uint8_t)(value >> (8 * i));
}

uint32_t getU32(const uint8_t *input)
{
    return (uint32_t)input[0] | ((uint32_t)input[1] << 8U) | ((uint32_t)input[2] << 16U) | ((uint32_t)input[3] << 24U);
}

// A double, rounded to the nearest millionth; false when it isn't finite or lies outside +-4294967295.999999.
bool toMicro(double value, int64_t *micro)
{
    if (!(fabs(value) < 4294967296.0))
    {
        return false;
    }
    const long long rounded = llround(value * 1000000.0);
    if (rounded > NivaloMaxMicro || rounded < -NivaloMaxMicro)
    {
        return false;
    }
    *micro = (int64_t)rounded;
    return true;
}

// A float as its shortest decimal, of 1 to 9 significant digits, that reads back as the same float (100.1f is 100.1,
// not the 100.099998 its double is; 868100000.0f is 868100000, not 868099968), in millionths: the nearest one, which
// is exact for a decimal of at most six places. Read back, those millionths give the same float (Nivalo.h).
bool floatToMicro(float value, int64_t *micro)
{
    if (!toMicro((double)value, micro))
    {
        return false;
    }
    char text[32];
    for (int digits = 0; digits < 9; digits++)
    {
        const int length = snprintf(text, sizeof(text), "%.*e", digits, (double)value);
        if (length > 0 && (size_t)length < sizeof(text) && strtof(text, nullptr) == value)
        {
            return toMicro(strtod(text, nullptr), micro);
        }
    }
    return true;
}

bool sameValue(uint8_t type, int64_t aNumber, const char *aText, size_t aLength, int64_t bNumber, const char *bText,
               size_t bLength)
{
    if (type != NIVALO_SETTING_TEXT)
    {
        return aNumber == bNumber;
    }
    return aLength == bLength && memcmp(aText, bText, aLength) == 0;
}

// The bytes a value takes in the writers' one form (section 20.1).
size_t valueBytes(uint8_t type, int64_t number, const char *text, size_t textLength)
{
    if (type == NIVALO_SETTING_BOOL)
    {
        return number != 0 ? 4U : 5U;
    }
    if (type == NIVALO_SETTING_NUMBER)
    {
        char digits[24];
        return nivaloFormatMicro(number, digits, sizeof(digits));
    }
    // A setting's text has no control characters: only " and \ are escaped.
    size_t bytes = 2U + textLength;
    for (size_t i = 0U; i < textLength; i++)
    {
        bytes += text[i] == '"' || text[i] == '\\' ? 1U : 0U;
    }
    return bytes;
}

// One member of a values object: "name":value, and its comma.
size_t memberBytes(const char *name, uint8_t type, int64_t number, const char *text, size_t textLength)
{
    return strlen(name) + 3U + valueBytes(type, number, text, textLength) + 1U;
}

void yieldToSketch()
{
#if defined(ARDUINO)
    vTaskDelay(1);
#else
    std::this_thread::yield();
#endif
}

// A problem, by name; both live through check().
struct Problem
{
    const char *name;
    uint8_t reason;
};

const char *refusalText(NivaloSettingRefusal refusal)
{
    switch (refusal)
    {
    case NIVALO_SETTING_DECLARED: return "declared";
    case NIVALO_SETTING_TOO_LATE: return "settings are declared before Nivalo.begin()";
    case NIVALO_SETTING_BAD_NAME:
        return "a name is 1-24 letters, digits and _.- starting with a letter, and one no other setting has (in any "
               "letter case)";
    case NIVALO_SETTING_BAD_RANGE:
        return "min must not be above max, and the default must lie within them and within +-4294967295.999999 (for "
               "an int or long, within what it holds); a bool or String setting takes no range and no unit";
    case NIVALO_SETTING_BAD_TEXT:
        return "a unit is text of at most 32 bytes, a label at most 48, and a String's default at most 64 bytes "
               "without control characters";
    case NIVALO_SETTING_TOO_MANY: return "a sketch declares at most 16 settings";
    case NIVALO_SETTING_TOO_LARGE: return "the defaults of all settings would take more than 1,024 bytes";
    case NIVALO_SETTING_SAME_VARIABLE: return "a variable is one setting only";
    default: return "not enough memory";
    }
}
} // namespace

NivaloSettings::~NivaloSettings()
{
    delete[] _slots;
    delete[] _record;
    delete[] _why;
}

// --- Declarations ----------------------------------------------------------------------------------------------

NivaloSettingRefusal NivaloSettings::declare(const char *name, NivaloSettingVariable variable, void *reference,
                                             double min, double max, const char *unit, const char *label)
{
    const NivaloSettingRefusal refusal = declareOne(name, variable, reference, min, max, unit, label);
    if (refusal != NIVALO_SETTING_DECLARED && _refusedDeclarations++ == 0U)
    {
        snprintf(_firstRefusedName, sizeof(_firstRefusedName), "%s", name != nullptr ? name : "(no name)");
        _firstRefusal = refusal;
        for (size_t i = 0U; refusal == NIVALO_SETTING_SAME_VARIABLE && i < _count; i++)
        {
            if (_slots[i].reference == reference)
            {
                memcpy(_firstRefusedOwner, _slots[i].name, sizeof(_firstRefusedOwner));
            }
        }
    }
    return refusal;
}

bool NivaloSettings::describeRefused(char *line, size_t capacity) const
{
    if (_refusedDeclarations == 0U || line == nullptr || capacity == 0U)
    {
        return false;
    }
    if (_refusedDeclarations == 1U && _firstRefusal == NIVALO_SETTING_SAME_VARIABLE)
        snprintf(line, capacity,
                 "start: setting \"%s\" was refused (its variable is setting \"%s\"'s already: a variable is one setting "
                 "only); the sketch goes on without it",
                 _firstRefusedName, _firstRefusedOwner);
    else if (_refusedDeclarations == 1U)
        snprintf(line, capacity, "start: setting \"%s\" was refused (%s); the sketch goes on without it", _firstRefusedName,
                 refusalText(_firstRefusal));
    else if (_firstRefusal == NIVALO_SETTING_SAME_VARIABLE)
        snprintf(line, capacity,
                 "start: %u settings were refused, the first \"%s\" (its variable is setting \"%s\"'s already); the sketch "
                 "goes on without them",
                 _refusedDeclarations, _firstRefusedName, _firstRefusedOwner);
    else
        snprintf(line, capacity, "start: %u settings were refused, the first \"%s\" (%s); the sketch goes on without them",
                 _refusedDeclarations, _firstRefusedName, refusalText(_firstRefusal));
    return true;
}

NivaloSettingRefusal NivaloSettings::declareOne(const char *name, NivaloSettingVariable variable, void *reference,
                                                double min, double max, const char *unit, const char *label)
{
    if (_prepared)
    {
        return NIVALO_SETTING_TOO_LATE;
    }
    if (reference == nullptr || !nivaloIsSettingName(name))
    {
        return NIVALO_SETTING_BAD_NAME;
    }
    for (size_t i = 0U; i < _count; i++)
    {
        if (nivaloAsciiCaseEqual(_slots[i].name, name))
        {
            return NIVALO_SETTING_BAD_NAME;
        }
    }
    // Two settings on one variable would both be reported, but the sketch would hold only the one copied last.
    for (size_t i = 0U; i < _count; i++)
    {
        if (_slots[i].reference == reference)
        {
            return NIVALO_SETTING_SAME_VARIABLE;
        }
    }
    if (_count == NivaloSettingsMax)
    {
        return NIVALO_SETTING_TOO_MANY;
    }
    if ((unit != nullptr && !nivaloIsText(unit, 32U)) || (label != nullptr && !nivaloIsText(label, 48U)))
    {
        return NIVALO_SETTING_BAD_TEXT;
    }
    Slot slot;
    memset(static_cast<void *>(&slot), 0, sizeof(slot));
    memcpy(slot.name, name, strlen(name) + 1U);
    if (unit != nullptr) memcpy(slot.unit, unit, strlen(unit) + 1U);
    if (label != nullptr) memcpy(slot.label, label, strlen(label) + 1U);
    slot.variable = variable;
    slot.reference = reference;
    const bool ranged = !isnan(min) || !isnan(max);
    switch (variable)
    {
    case NIVALO_SETTING_IS_BOOL:
        slot.type = NIVALO_SETTING_BOOL;
        slot.defaultValue.number = *static_cast<bool *>(reference) ? 1 : 0;
        break;
    case NIVALO_SETTING_IS_STRING:
    {
        slot.type = NIVALO_SETTING_TEXT;
        const String &text = *static_cast<String *>(reference);
        const size_t length = text.c_str() == nullptr ? 65U : text.length();
        if (length > 64U || !nivaloIsSettingText(text.c_str(), length))
        {
            return NIVALO_SETTING_BAD_TEXT;
        }
        memcpy(slot.defaultValue.text, text.c_str(), length);
        slot.defaultValue.textLength = (uint8_t)length;
        break;
    }
    case NIVALO_SETTING_IS_INT:
    case NIVALO_SETTING_IS_LONG:
    {
        // A whole number within what the variable holds, which the definition states as its range.
        slot.type = NIVALO_SETTING_NUMBER;
        const bool isInt = variable == NIVALO_SETTING_IS_INT;
        const int64_t holdsBelow = isInt ? (int64_t)INT32_MIN : (sizeof(long) == 4U ? (int64_t)INT32_MIN : -4294967295LL);
        const int64_t holdsAbove = isInt ? (int64_t)INT32_MAX : (sizeof(long) == 4U ? (int64_t)INT32_MAX : 4294967295LL);
        const int64_t value =
            isInt ? (int64_t)(*static_cast<int *>(reference)) : (int64_t)(*static_cast<long *>(reference));
        int64_t low = holdsBelow, high = holdsAbove;
        if ((!isnan(min) && !(fabs(min) < 4294967296.0)) || (!isnan(max) && !(fabs(max) < 4294967296.0)) ||
            value < holdsBelow || value > holdsAbove)
        {
            return NIVALO_SETTING_BAD_RANGE;
        }
        if (!isnan(min) && (int64_t)ceil(min) > low) low = (int64_t)ceil(min);
        if (!isnan(max) && (int64_t)floor(max) < high) high = (int64_t)floor(max);
        slot.hasMin = slot.hasMax = true;
        slot.min = low * 1000000LL;
        slot.max = high * 1000000LL;
        slot.defaultValue.number = value * 1000000LL;
        break;
    }
    default:
        slot.type = NIVALO_SETTING_NUMBER;
        if (!(variable == NIVALO_SETTING_IS_FLOAT ? floatToMicro(*static_cast<float *>(reference), &slot.defaultValue.number)
                                                   : toMicro(*static_cast<double *>(reference), &slot.defaultValue.number)) ||
            (!isnan(min) && !toMicro(min, &slot.min)) || (!isnan(max) && !toMicro(max, &slot.max)))
        {
            return NIVALO_SETTING_BAD_RANGE;
        }
        slot.hasMin = !isnan(min);
        slot.hasMax = !isnan(max);
        break;
    }
    if (slot.type != NIVALO_SETTING_NUMBER && (ranged || unit != nullptr))
    {
        return NIVALO_SETTING_BAD_RANGE;
    }
    if (slot.type == NIVALO_SETTING_NUMBER &&
        ((slot.hasMin && slot.hasMax && slot.min > slot.max) || (slot.hasMin && slot.defaultValue.number < slot.min) ||
         (slot.hasMax && slot.defaultValue.number > slot.max)))
    {
        return NIVALO_SETTING_BAD_RANGE;
    }
    // The defaults of every setting taken so far and this one's, in the form the device reports them (section 20.1).
    size_t bytes = 1U + memberBytes(slot.name, slot.type, slot.defaultValue.number, slot.defaultValue.text,
                                    slot.defaultValue.textLength);
    for (size_t i = 0U; i < _count; i++)
    {
        const Slot &taken = _slots[i];
        bytes += memberBytes(taken.name, taken.type, taken.defaultValue.number, taken.defaultValue.text,
                             taken.defaultValue.textLength);
    }
    if (bytes > NivaloSettingsValuesBytes)
    {
        return NIVALO_SETTING_TOO_LARGE;
    }
    // Room for any value now, so taking one later allocates nothing (an allocation that failed then would leave the
    // String empty, after the other settings of its set were copied).
    if (variable == NIVALO_SETTING_IS_STRING && !static_cast<String *>(reference)->reserve(64U))
    {
        return NIVALO_SETTING_NO_MEMORY;
    }
    Slot *grown = new (std::nothrow) Slot[_count + 1U];
    if (grown == nullptr)
    {
        return NIVALO_SETTING_NO_MEMORY;
    }
    if (_count > 0U) memcpy(static_cast<void *>(grown), _slots, _count * sizeof(Slot));
    delete[] _slots;
    _slots = grown;
    slot.value = slot.defaultValue;
    slot.offered = slot.defaultValue;
    _slots[_count++] = slot;
    return NIVALO_SETTING_DECLARED;
}

bool NivaloSettings::prepare()
{
    if (_prepared)
    {
        return true;
    }
    _record = new (std::nothrow) uint8_t[RecordBytes];
    _why = new (std::nothrow) Why[NivaloSettingsMax];
    if (_record == nullptr || _why == nullptr)
    {
        delete[] _record;
        delete[] _why;
        _record = nullptr;
        _why = nullptr;
        return false;
    }
    _prepared = true;
    return true;
}

size_t NivaloSettings::find(const char *name) const
{
    for (size_t i = 0U; i < _count; i++)
    {
        if (strcmp(_slots[i].name, name) == 0)
        {
            return i;
        }
    }
    return _count;
}

uint8_t NivaloSettings::problem(const Slot &slot, uint8_t type, int64_t number, const char *text, size_t textLength) const
{
    if (type != slot.type)
    {
        return REASON_TYPE;
    }
    if (type == NIVALO_SETTING_NUMBER &&
        ((slot.hasMin && number < slot.min) || (slot.hasMax && number > slot.max) || number > NivaloMaxMicro ||
         number < -NivaloMaxMicro ||
         ((slot.variable == NIVALO_SETTING_IS_INT || slot.variable == NIVALO_SETTING_IS_LONG) && number % 1000000 != 0)))
    {
        return REASON_RANGE;
    }
    if (type == NIVALO_SETTING_TEXT && !nivaloIsSettingText(text, textLength))
    {
        return REASON_RANGE;
    }
    return REASON_NONE;
}

// --- The catalog's setting entries -----------------------------------------------------------------------------

const char *NivaloSettings::capabilityName(size_t index) const
{
    return index < _count ? _slots[index].name : "";
}

void NivaloSettings::writeDefinition(size_t index, NivaloJsonWriter &writer) const
{
    writer.beginObject();
    if (index >= _count)
    {
        writer.endObject();
        return;
    }
    const Slot &slot = _slots[index];
    writer.key("type");
    writer.string(slot.type == NIVALO_SETTING_BOOL ? "bool" : slot.type == NIVALO_SETTING_TEXT ? "text" : "number");
    if (slot.hasMin)
    {
        writer.key("min");
        writer.micro(slot.min);
    }
    if (slot.hasMax)
    {
        writer.key("max");
        writer.micro(slot.max);
    }
    writer.key("default");
    if (slot.type == NIVALO_SETTING_BOOL)
        writer.boolean(slot.defaultValue.number != 0);
    else if (slot.type == NIVALO_SETTING_TEXT)
        writer.string(slot.defaultValue.text, slot.defaultValue.textLength);
    else
        writer.micro(slot.defaultValue.number);
    if (slot.unit[0] != '\0')
    {
        writer.key("unit");
        writer.string(slot.unit);
    }
    if (slot.label[0] != '\0')
    {
        writer.key("label");
        writer.string(slot.label);
    }
    writer.endObject();
}

// --- Generations -----------------------------------------------------------------------------------------------

bool NivaloSettings::readHeader(size_t length, Header *header) const
{
    const uint8_t *record = _record;
    if (length < HeaderBytes + 4U || length > RecordBytes || record[0] != 'N' || record[1] != 'V' ||
        record[2] != RecordVersion || getU32(record + length - 4U) != nivaloCrc32(record, length - 4U) ||
        memcmp(record + 3U, _owner, 36U) != 0)
    {
        return false;
    }
    header->write = getU32(record + 39U);
    header->cat = getU32(record + 43U);
    header->rev = getU32(record + 47U);
    header->count = record[51];
    if (header->count > NivaloSettingsMax)
    {
        return false;
    }
    // Every entry within the record, and nothing after the last.
    size_t position = HeaderBytes;
    const size_t end = length - 4U;
    for (size_t e = 0U; e < header->count; e++)
    {
        if (position >= end || record[position] == 0U || record[position] > 24U || end - position < record[position] + 2U)
        {
            return false;
        }
        position += 1U + record[position];
        const uint8_t type = record[position++];
        const size_t valueLength = type == NIVALO_SETTING_NUMBER ? 8U
                                   : type == NIVALO_SETTING_BOOL ? 1U
                                   : type == NIVALO_SETTING_TEXT && position < end ? 1U + record[position]
                                                                                   : 0U;
        if (valueLength == 0U || end - position < valueLength || (type == NIVALO_SETTING_TEXT && record[position] > 64U))
        {
            return false;
        }
        position += valueLength;
    }
    return position == end;
}

bool NivaloSettings::takeValues(size_t length)
{
    Header header;
    for (size_t i = 0U; i < _count; i++)
    {
        _slots[i].offered = _slots[i].defaultValue;
    }
    if (!readHeader(length, &header))
    {
        return false;
    }
    bool found[NivaloSettingsMax] = {false};
    bool whole = header.count == _count;
    size_t position = HeaderBytes;
    for (size_t e = 0U; e < header.count; e++)
    {
        char name[25] = {0};
        const uint8_t nameLength = _record[position++];
        memcpy(name, _record + position, nameLength);
        position += nameLength;
        const uint8_t type = _record[position++];
        int64_t number = 0;
        const char *text = nullptr;
        size_t textLength = 0U;
        if (type == NIVALO_SETTING_NUMBER)
        {
            uint64_t bits = 0U;
            for (int i = 7; i >= 0; i--) bits = (bits << 8U) | _record[position + (size_t)i];
            number = (int64_t)bits;
            position += 8U;
        }
        else if (type == NIVALO_SETTING_BOOL)
        {
            number = _record[position++] != 0U ? 1 : 0;
        }
        else
        {
            textLength = _record[position++];
            text = reinterpret_cast<const char *>(_record + position);
            position += textLength;
        }
        const size_t index = find(name);
        if (index == _count || found[index])
        {
            whole = false;
            continue;
        }
        found[index] = true;
        Slot &slot = _slots[index];
        // Kept only where its declaration still takes it: the same type, and a value it accepts (section 20.4 step 5).
        if (problem(slot, type, number, text, textLength) != REASON_NONE)
        {
            whole = false;
            continue;
        }
        slot.offered.number = number;
        slot.offered.textLength = (uint8_t)textLength;
        memset(slot.offered.text, 0, sizeof(slot.offered.text));
        if (textLength > 0U) memcpy(slot.offered.text, text, textLength);
    }
    // More than 1,024 bytes kept takes every default (section 20.4 step 5).
    size_t bytes = 1U;
    for (size_t i = 0U; i < _count; i++)
    {
        bytes += memberBytes(_slots[i].name, _slots[i].type, _slots[i].offered.number, _slots[i].offered.text,
                             _slots[i].offered.textLength);
    }
    if (bytes > NivaloSettingsValuesBytes)
    {
        for (size_t i = 0U; i < _count; i++) _slots[i].offered = _slots[i].defaultValue;
        return false;
    }
    return whole;
}

size_t NivaloSettings::encodeOffered(uint32_t write, uint32_t cat, uint32_t rev) const
{
    uint8_t *record = _record;
    record[0] = 'N';
    record[1] = 'V';
    record[2] = RecordVersion;
    memcpy(record + 3U, _owner, 36U);
    putU32(record + 39U, write);
    putU32(record + 43U, cat);
    putU32(record + 47U, rev);
    record[51] = (uint8_t)_count;
    size_t position = HeaderBytes;
    for (size_t i = 0U; i < _count; i++)
    {
        const Slot &slot = _slots[i];
        const size_t nameLength = strlen(slot.name);
        record[position++] = (uint8_t)nameLength;
        memcpy(record + position, slot.name, nameLength);
        position += nameLength;
        record[position++] = slot.type;
        if (slot.type == NIVALO_SETTING_NUMBER)
        {
            for (int b = 0; b < 8; b++) record[position++] = (uint8_t)((uint64_t)slot.offered.number >> (8 * b));
        }
        else if (slot.type == NIVALO_SETTING_BOOL)
        {
            record[position++] = slot.offered.number != 0 ? 1U : 0U;
        }
        else
        {
            record[position++] = slot.offered.textLength;
            memcpy(record + position, slot.offered.text, slot.offered.textLength);
            position += slot.offered.textLength;
        }
    }
    putU32(record + position, nivaloCrc32(record, position));
    return position + 4U;
}

bool NivaloSettings::writeRecord(size_t length)
{
    const int target = _newest == 0 ? 1 : 0;
    if (_store == nullptr || !_store->writeSettings((uint8_t)target, _record, length))
    {
        return false;
    }
    _newest = target;
    _newestWrite++;
    return true;
}

void NivaloSettings::lockValues()
{
    uint8_t expected = 0U;
    while (!_lock.compare_exchange_weak(expected, 2U, std::memory_order_acq_rel))
    {
        expected = 0U;
        yieldToSketch();
    }
}

// --- The device's task -----------------------------------------------------------------------------------------

void NivaloSettings::start(NivaloDeviceStore &store, const char *deviceId)
{
    _store = &store;
    memset(_owner, 0, sizeof(_owner));
    if (deviceId != nullptr) memcpy(_owner, deviceId, strnlen(deviceId, 36U));
    _catalogKnown = _exactFit = _storageUnknown = _refused = _pending = _held = false;
    _cat = _rev = _offeredRev = _recordCat = _recordRev = 0U;
    _newest = -1;
    _newestWrite = 0U;
    if (!_prepared)
    {
        _storageUnknown = true;
        return;
    }
    // Both generations' headers; the newer complete one of this identity decides.
    Header headers[2];
    size_t lengths[2] = {0U, 0U};
    bool complete[2] = {false, false};
    for (uint8_t slot = 0U; slot < 2U; slot++)
    {
        const NivaloStoreRead read = store.loadSettings(slot, _record, RecordBytes, &lengths[slot]);
        _storageUnknown = _storageUnknown || read == NIVALO_STORE_UNREADABLE;
        complete[slot] = read == NIVALO_STORE_OK && readHeader(lengths[slot], &headers[slot]);
    }
    const int newest = complete[0] && complete[1] ? (headers[1].write > headers[0].write ? 1 : 0)
                       : complete[0]              ? 0
                       : complete[1]              ? 1
                                                  : -1;
    // When the sketch has the present values and they are this start's too (the device's start after the service's
    // read, say), nothing is offered again: polls go on reporting them. Never the first values of a boot: until the
    // sketch has copied a set (0 is none), its variables hold their initializers, which a default finer than a
    // millionth doesn't equal.
    const uint32_t generation = _generation.load(std::memory_order_relaxed);
    const uint32_t seen = _seen.load(std::memory_order_acquire);
    bool same = seen != 0U && _reported == generation && seen == generation;
    lockValues();
    bool read = newest == 1;
    if (newest == 0)
    {
        // The second read is in the buffer: the first one again. If that fails, which one is newest is unknown.
        size_t length = 0U;
        read = store.loadSettings(0U, _record, RecordBytes, &length) == NIVALO_STORE_OK && length == lengths[0];
        _storageUnknown = _storageUnknown || !read;
    }
    _exactFit = read && takeValues(lengths[newest]);
    if (!read)
    {
        for (size_t i = 0U; i < _count; i++) _slots[i].offered = _slots[i].defaultValue;
    }
    if (newest >= 0 && read)
    {
        _newest = newest;
        _newestWrite = headers[newest].write;
        _recordCat = headers[newest].cat;
        _recordRev = headers[newest].rev;
    }
    for (size_t i = 0U; same && i < _count; i++)
    {
        const Slot &slot = _slots[i];
        same = sameValue(slot.type, slot.offered.number, slot.offered.text, slot.offered.textLength, slot.value.number,
                         slot.value.text, slot.value.textLength);
    }
    if (!same)
    {
        _generation.fetch_add(1U, std::memory_order_acq_rel);
    }
    unlockValues();
    // Not reported before the sketch has them (reportable()).
    for (size_t i = 0U; i < _count; i++) _slots[i].value = _slots[i].offered;
    _reported = _generation.load(std::memory_order_relaxed);
}

void NivaloSettings::catalog(uint32_t revision)
{
    if (_catalogKnown || !_prepared)
    {
        return;
    }
    _catalogKnown = true;
    _cat = revision;
    if (_exactFit && _recordCat == revision)
    {
        _rev = _offeredRev = _recordRev;
        return;
    }
    // New declarations, or the same ones again under another revision: revision 0 for this catalog, written before
    // it is reported. Without a generation of this identity there is nothing to keep: the defaults need no record.
    // A write that fails leaves the generation these values come from, which gives the same ones again.
    _rev = _offeredRev = 0U;
    if (_newest >= 0 && !_storageUnknown && !_held)
    {
        (void)writeRecord(encodeOffered(_newestWrite + 1U, revision, 0U));
    }
}

void NivaloSettings::refuseAll(uint32_t rev, uint8_t reason)
{
    // Every name of the set, which check() found to be the declared ones.
    _refused = true;
    _refusedRev = rev;
    _whyCount = 0U;
    for (size_t i = 0U; i < _count; i++)
    {
        Why &why = _why[_whyCount++];
        memcpy(why.name, _slots[i].name, sizeof(why.name));
        why.reason = reason;
        for (size_t j = _whyCount - 1U; j > 0U && strcmp(_why[j - 1U].name, _why[j].name) > 0; j--)
        {
            const Why swap = _why[j - 1U];
            _why[j - 1U] = _why[j];
            _why[j] = swap;
        }
    }
}

NivaloSettingsOutcome NivaloSettings::check(const NivaloSettingsSet &set)
{
    // None on trial (section 20.4 step 1): the server sends it again once the image is kept.
    if (!_catalogKnown || _pending || _held)
    {
        return NIVALO_SETTINGS_IGNORED;
    }
    // Another catalog's: ignored, and the device polls. A lower revision than the newest written is a late repeat;
    // an equal one is answered with a poll and never written, even with other values (section 20.4 step 2). The
    // poll for a set the sketch hasn't copied yet comes once it has (taken()).
    if (set.cat != _cat)
    {
        return NIVALO_SETTINGS_POLL;
    }
    if (set.rev < _offeredRev)
    {
        return NIVALO_SETTINGS_IGNORED;
    }
    if (set.rev == _offeredRev)
    {
        return _generation.load(std::memory_order_relaxed) == _reported ? NIVALO_SETTINGS_POLL : NIVALO_SETTINGS_IGNORED;
    }
    // A higher one is checked whole.
    Problem problems[2U * NivaloSettingsMax];
    size_t problemCount = 0U;
    bool named[NivaloSettingsMax] = {false};
    size_t bytes = 1U;
    for (size_t e = 0U; e < set.count; e++)
    {
        const NivaloSettingsSet::Entry &entry = set.entries[e];
        bytes += memberBytes(entry.name, entry.type, entry.number, entry.text, entry.textLength);
        const size_t index = find(entry.name);
        const uint8_t reason = index == _count ? (uint8_t)REASON_UNKNOWN
                                               : problem(_slots[index], entry.type, entry.number, entry.text, entry.textLength);
        if (index < _count) named[index] = true;
        if (reason != REASON_NONE) problems[problemCount++] = Problem{entry.name, reason};
    }
    for (size_t i = 0U; i < _count; i++)
    {
        if (!named[i]) problems[problemCount++] = Problem{_slots[i].name, (uint8_t)REASON_MISSING};
    }
    if (problemCount > 0U)
    {
        // By name, in ordinal order, at most 16.
        for (size_t i = 1U; i < problemCount; i++)
        {
            for (size_t j = i; j > 0U && strcmp(problems[j - 1U].name, problems[j].name) > 0; j--)
            {
                const Problem swap = problems[j - 1U];
                problems[j - 1U] = problems[j];
                problems[j] = swap;
            }
        }
        _refused = true;
        _refusedRev = set.rev;
        _whyCount = (uint8_t)(problemCount < NivaloSettingsMax ? problemCount : NivaloSettingsMax);
        for (size_t i = 0U; i < _whyCount; i++)
        {
            memset(_why[i].name, 0, sizeof(_why[i].name));
            memcpy(_why[i].name, problems[i].name, strnlen(problems[i].name, 24U));
            _why[i].reason = problems[i].reason;
        }
        return NIVALO_SETTINGS_REFUSED;
    }
    // The values as the device reports them must fit 1,024 bytes too: a set written in another form (numbers with
    // exponents) can take more in the writers' one.
    if (bytes > NivaloSettingsValuesBytes)
    {
        refuseAll(set.rev, REASON_RANGE);
        return NIVALO_SETTINGS_REFUSED;
    }
    if (_storageUnknown)
    {
        refuseAll(set.rev, REASON_STORAGE);
        return NIVALO_SETTINGS_REFUSED;
    }
    // The set as a generation, in the declarations' order; the offered values stay as they are until it is written.
    uint8_t *record = _record;
    record[0] = 'N';
    record[1] = 'V';
    record[2] = RecordVersion;
    memcpy(record + 3U, _owner, 36U);
    putU32(record + 39U, _newestWrite + 1U);
    putU32(record + 43U, set.cat);
    putU32(record + 47U, set.rev);
    record[51] = (uint8_t)_count;
    size_t position = HeaderBytes;
    for (size_t i = 0U; i < _count; i++)
    {
        const NivaloSettingsSet::Entry *entry = nullptr;
        for (size_t e = 0U; entry == nullptr && e < set.count; e++)
        {
            entry = strcmp(set.entries[e].name, _slots[i].name) == 0 ? &set.entries[e] : nullptr;
        }
        const size_t nameLength = strlen(_slots[i].name);
        record[position++] = (uint8_t)nameLength;
        memcpy(record + position, _slots[i].name, nameLength);
        position += nameLength;
        record[position++] = entry->type;
        if (entry->type == NIVALO_SETTING_NUMBER)
        {
            for (int b = 0; b < 8; b++) record[position++] = (uint8_t)((uint64_t)entry->number >> (8 * b));
        }
        else if (entry->type == NIVALO_SETTING_BOOL)
        {
            record[position++] = entry->number != 0 ? 1U : 0U;
        }
        else
        {
            record[position++] = (uint8_t)entry->textLength;
            memcpy(record + position, entry->text, entry->textLength);
            position += entry->textLength;
        }
    }
    putU32(record + position, nivaloCrc32(record, position));
    _pendingLength = position + 4U;
    _pendingRev = set.rev;
    _pending = true;
    return NIVALO_SETTINGS_WRITE;
}

NivaloSettingsOutcome NivaloSettings::write()
{
    if (!_pending)
    {
        return NIVALO_SETTINGS_IGNORED;
    }
    _pending = false;
    if (!writeRecord(_pendingLength))
    {
        // storage for each of its names; an empty why for a set without values (section 20.4 step 3).
        refuseAll(_pendingRev, REASON_STORAGE);
        return NIVALO_SETTINGS_REFUSED;
    }
    // Written and read back: offered to the sketch, all of it at once. It is the present set once the sketch has
    // copied it (taken()); until then polls report the one before.
    lockValues();
    (void)takeValues(_pendingLength);
    _offeredRev = _pendingRev;
    _generation.fetch_add(1U, std::memory_order_acq_rel);
    unlockValues();
    return NIVALO_SETTINGS_WRITTEN;
}

bool NivaloSettings::taken()
{
    const uint32_t generation = _generation.load(std::memory_order_relaxed);
    if (generation == _reported || _seen.load(std::memory_order_acquire) != generation)
    {
        return false;
    }
    for (size_t i = 0U; i < _count; i++) _slots[i].value = _slots[i].offered;
    _rev = _offeredRev;
    _reported = generation;
    // A refusal of a set older than this one is over (section 20.3).
    _refused = _refused && _refusedRev > _rev;
    return true;
}

bool NivaloSettings::reportable() const
{
    return _catalogKnown && (int32_t)(_seen.load(std::memory_order_acquire) - _reported) >= 0;
}

bool NivaloSettings::writePollSettings(NivaloJsonWriter &writer) const
{
    writer.beginObject();
    writer.key("cat");
    writer.uint(_cat);
    writer.key("rev");
    writer.uint(_rev);
    writer.key("values");
    writer.beginObject();
    for (size_t i = 0U; i < _count; i++)
    {
        const Slot &slot = _slots[i];
        writer.key(slot.name);
        if (slot.type == NIVALO_SETTING_BOOL)
            writer.boolean(slot.value.number != 0);
        else if (slot.type == NIVALO_SETTING_TEXT)
            writer.string(slot.value.text, slot.value.textLength);
        else
            writer.micro(slot.value.number);
    }
    writer.endObject();
    if (_refused)
    {
        writer.key("refused");
        writer.beginObject();
        writer.key("rev");
        writer.uint(_refusedRev);
        writer.key("why");
        writer.beginObject();
        for (size_t i = 0U; i < _whyCount; i++)
        {
            writer.key(_why[i].name);
            writer.string(reasonName(_why[i].reason));
        }
        writer.endObject();
        writer.endObject();
    }
    writer.endObject();
    return !writer.failed();
}

void NivaloSettings::describe(char *line, size_t capacity) const
{
    if (line == nullptr || capacity == 0U)
    {
        return;
    }
    if (!_refused)
    {
        snprintf(line, capacity, "revision %lu of catalog %lu", (unsigned long)_rev, (unsigned long)_cat);
        return;
    }
    int written = snprintf(line, capacity, "revision %lu refused:", (unsigned long)_refusedRev);
    for (size_t i = 0U; i < _whyCount && written > 0 && (size_t)written < capacity; i++)
    {
        written += snprintf(line + written, capacity - (size_t)written, "%s %s %s", i == 0U ? "" : ",", _why[i].name,
                            reasonName(_why[i].reason));
    }
    if (_whyCount == 0U && written > 0 && (size_t)written < capacity)
    {
        snprintf(line + written, capacity - (size_t)written, " not written (storage)");
    }
}

// --- The sketch's task -----------------------------------------------------------------------------------------

bool NivaloSettings::apply()
{
    if (_generation.load(std::memory_order_acquire) == _seen.load(std::memory_order_relaxed))
    {
        return false;
    }
    uint8_t expected = 0U;
    if (!_lock.compare_exchange_strong(expected, 1U, std::memory_order_acq_rel))
    {
        // The device's task is writing them: the next pass copies them all.
        return false;
    }
    const uint32_t copying = _generation.load(std::memory_order_relaxed);
    bool changed = false;
    for (size_t i = 0U; i < _count; i++)
    {
        const Slot &slot = _slots[i];
        // A float gets its value by way of the double: the same float as from the decimal itself (floatToMicro()).
        const int64_t whole = slot.offered.number / 1000000;
        const double number = (double)slot.offered.number / 1000000.0;
        switch (slot.variable)
        {
        case NIVALO_SETTING_IS_BOOL:
        {
            bool &variable = *static_cast<bool *>(slot.reference);
            changed = changed || variable != (slot.offered.number != 0);
            variable = slot.offered.number != 0;
            break;
        }
        case NIVALO_SETTING_IS_INT:
        {
            int &variable = *static_cast<int *>(slot.reference);
            changed = changed || variable != (int)whole;
            variable = (int)whole;
            break;
        }
        case NIVALO_SETTING_IS_LONG:
        {
            long &variable = *static_cast<long *>(slot.reference);
            changed = changed || variable != (long)whole;
            variable = (long)whole;
            break;
        }
        case NIVALO_SETTING_IS_FLOAT:
        {
            float &variable = *static_cast<float *>(slot.reference);
            changed = changed || variable != (float)number;
            variable = (float)number;
            break;
        }
        case NIVALO_SETTING_IS_DOUBLE:
        {
            double &variable = *static_cast<double *>(slot.reference);
            changed = changed || variable != number;
            variable = number;
            break;
        }
        default:
        {
            String &variable = *static_cast<String *>(slot.reference);
            if (variable.c_str() == nullptr || variable.length() != slot.offered.textLength ||
                memcmp(variable.c_str(), slot.offered.text, slot.offered.textLength) != 0)
            {
                variable = slot.offered.text;
                changed = true;
            }
            break;
        }
        }
    }
    // Copied, whether or not a value changed: the device's task reports the set now (taken()).
    _seen.store(copying, std::memory_order_release);
    _lock.store(0U, std::memory_order_release);
    NIVALO_SERVICE_WAKE();
    return changed;
}
