// Check mode's chips on Wire besides the Bosch ones (CheckChips.h): each answers as its datasheet says, at the level
// its library speaks, with the times on the sketch's clock. A conversion samples the inputs at its start: a value that
// changes while it runs counts from the next one. What a model leaves out, it says by name, and the check ends there.
#include "CheckChips.h"

#include "CheckFile.h"
#include "CheckMode.h"

#include <math.h>
#include <stdio.h>

#include <algorithm>

namespace nivalo_check
{
Inputs::Inputs(const std::string &part)
{
    const PartSpec *spec = partNamed(part);
    for (size_t i = 0U; spec != nullptr && i < sizeof(spec->fields) / sizeof(spec->fields[0]); ++i)
    {
        if (spec->fields[i].field != nullptr) _history[spec->fields[i].field].push_back({0U, spec->fields[i].start});
    }
}

void Inputs::set(const std::string &field, double value, uint64_t at)
{
    const auto found = _history.find(field);
    if (found == _history.end()) return;
    found->second.push_back({at, value});
    // A device run's inputs go on as long as it runs; a file has at most 128 lines, so a check never gets here.
    if (found->second.size() > HistoryMax) found->second.erase(found->second.begin());
}

double Inputs::at(const std::string &field, uint64_t t) const
{
    const auto found = _history.find(field);
    if (found == _history.end()) return 0.0;
    double value = found->second.front().second;
    for (const auto &entry : found->second)
    {
        if (entry.first <= t) value = entry.second;
    }
    return value;
}

uint64_t Inputs::changeAfter(uint64_t t) const
{
    uint64_t next = UINT64_MAX;
    for (const auto &field : _history)
    {
        for (const auto &entry : field.second)
        {
            if (entry.first > t && entry.first < next) next = entry.first;
        }
    }
    return next;
}

uint8_t crc8(const uint8_t *data, size_t length, uint8_t initial)
{
    uint8_t crc = initial;
    for (size_t i = 0U; i < length; ++i)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (uint8_t)((crc & 0x80U) != 0U ? (crc << 1) ^ 0x31U : crc << 1);
    }
    return crc;
}

namespace
{
// INA219 (TI SBOS448G) on the breakout's 0.1 ohm shunt. Registers 0x00 configuration (0x399F at power on), 0x01 shunt
// voltage, 0x02 bus voltage, 0x03 power, 0x04 current and 0x05 calibration (0), 16 bits each, the high byte first; a
// write is the pointer and two bytes, a read repeats the pointer's register. The shunt voltage is the current times
// 0.1 ohm in 10 uV steps (10 per mA), signed, held at the gain's full scale (40 mV times 1, 2, 4 or 8); the bus voltage
// is in 4 mV steps up to its range (16 or 32 V), the register's bits 15-3. A conversion takes the ADC's time for its
// settings (532 us at 12 bits, 1.06 to 68.1 ms averaged) for the shunt, then the bus, each sampled as its own part
// starts. Its end gives current = shunt x calibration / 4096 and power = |current| x bus / 5000, setting the overflow
// bit (0) when either doesn't fit, and the conversion-ready bit (1), which reading the power or writing a mode clears.
// Continuous modes convert from the configuration write (or power on) again and again, triggered ones once per write.
// An ADC below 12 bits ends the check.
class Ina219 : public Chip
{
public:
    explicit Ina219(const std::string &sensor) : Chip(sensor, "ina219") {}

    bool write(const uint8_t *data, size_t length, uint64_t now) override
    {
        if (length == 0U) return true;
        update(now);
        _pointer = data[0];
        if (length < 3U) return true;
        const uint16_t value = (uint16_t)((data[1] << 8) | data[2]);
        if (_pointer == 0x00U) configure(value, now);
        if (_pointer == 0x05U) _calibration = (uint16_t)(value & 0xFFFEU);
        return true;
    }

    size_t read(uint8_t *data, size_t length, uint64_t now) override
    {
        update(now);
        uint16_t value = 0U;
        switch (_pointer)
        {
        case 0x00: value = _config; break;
        case 0x01: value = (uint16_t)_shunt; break;
        case 0x02: value = (uint16_t)((_bus << 3) | (_ready ? 0x02U : 0U) | (_overflow ? 0x01U : 0U)); break;
        case 0x03:
            value = _power;
            _ready = false;
            break;
        case 0x04: value = (uint16_t)_current; break;
        case 0x05: value = _calibration; break;
        default: break;
        }
        for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)(i % 2U == 0U ? value >> 8 : value & 0xFFU);
        if (_pointer >= 0x01U && _pointer <= 0x04U) nivaloCheckSensorRead(name.c_str());
        return length;
    }

private:
    // An ADC setting's time (configuration bits 10-7 for the bus, 6-3 for the shunt); 0 below 12 bits.
    static uint64_t adcUs(unsigned setting)
    {
        static const uint64_t Averaged[8] = {532U, 1060U, 2130U, 4260U, 8510U, 17020U, 34050U, 68100U};
        if ((setting & 0x8U) != 0U) return Averaged[setting & 0x7U];
        return (setting & 0x3U) == 0x3U ? 532U : 0U;
    }

    uint64_t cycleUs() const
    {
        uint64_t us = 0U;
        if ((_config & 0x1U) != 0U) us += adcUs((_config >> 3) & 0xFU);
        if ((_config & 0x2U) != 0U) us += adcUs((_config >> 7) & 0xFU);
        return us;
    }

    void configure(uint16_t value, uint64_t now)
    {
        if ((value & 0x8000U) != 0U)
        {
            // The reset bit: every register as at power on.
            value = 0x399FU;
            _calibration = 0U;
            _shunt = 0;
            _bus = 0U;
            _current = 0;
            _power = 0U;
            _overflow = false;
        }
        _config = (uint16_t)(value & 0x3FFFU);
        const unsigned mode = _config & 0x7U;
        _converting = mode != 0U && mode != 4U;
        if (!_converting) return;
        if (((mode & 0x1U) != 0U && adcUs((_config >> 3) & 0xFU) == 0U) ||
            ((mode & 0x2U) != 0U && adcUs((_config >> 7) & 0xFU) == 0U))
            nivaloCheckCannot("the sketch sets the INA219's ADC below 12 bits, which checks don't simulate");
        _ready = false;
        _start = now;
        _applied = -1;
    }

    void update(uint64_t now)
    {
        const uint64_t cycle = cycleUs();
        if (!_converting || cycle == 0U || now < _start + cycle) return;
        const bool continuous = (_config & 0x4U) != 0U;
        const int64_t last = continuous ? (int64_t)((now - _start) / cycle) - 1 : 0;
        if (last <= _applied) return;
        convert(_start + (uint64_t)last * cycle);
        _applied = last;
        if (!continuous) _converting = false;
    }

    void convert(uint64_t at)
    {
        if ((_config & 0x1U) != 0U)
        {
            const long full = 4000L << ((_config >> 11) & 0x3U);
            _shunt = (int16_t)std::max(-full, std::min(full, lround(inputs.at("current", at) * 10.0)));
        }
        if ((_config & 0x2U) != 0U)
        {
            // The bus conversion starts when the shunt's ends.
            const uint64_t busAt = at + ((_config & 0x1U) != 0U ? adcUs((_config >> 3) & 0xFU) : 0U);
            const long full = (_config & 0x2000U) != 0U ? 8000L : 4000L;
            _bus = (uint16_t)std::min(full, lround(inputs.at("voltage", busAt) * 250.0));
        }
        const int32_t current = (int32_t)_shunt * (int32_t)_calibration / 4096;
        const int64_t power = (int64_t)(current < 0 ? -current : current) * (int64_t)_bus / 5000;
        _overflow = current < INT16_MIN || current > INT16_MAX || power > UINT16_MAX;
        // Out of range, the datasheet calls both meaningless: they keep their low 16 bits.
        _current = (int16_t)current;
        _power = (uint16_t)power;
        _ready = true;
    }

    uint8_t _pointer = 0U;
    uint16_t _config = 0x399FU;
    uint16_t _calibration = 0U;
    int16_t _shunt = 0;
    uint16_t _bus = 0U; // 4 mV steps
    int16_t _current = 0;
    uint16_t _power = 0U;
    bool _ready = false;
    bool _overflow = false;
    bool _converting = true; // continuous from power on, at time 0
    uint64_t _start = 0U;
    int64_t _applied = -1; // the last conversion taken, counted from _start
};

std::string command(const char *part, unsigned code, int digits)
{
    char words[96];
    snprintf(words, sizeof(words), "the sketch sends the %s the command 0x%0*X, which checks don't simulate", part, digits,
             code);
    return words;
}

// A code of the datasheet's formula, rounded to a step of 2^(16 - bits) and held to the 16 bits.
uint16_t code16(double exact, int bits)
{
    const double step = (double)(1U << (16 - bits));
    return (uint16_t)std::max(0.0, std::min(65536.0 - step, step * nearbyint(exact / step)));
}

// A measurement, its two bytes and their CRC-8.
void measurement(uint16_t code, uint8_t initial, uint8_t *out)
{
    out[0] = (uint8_t)(code >> 8);
    out[1] = (uint8_t)(code & 0xFFU);
    out[2] = crc8(out, 2U, initial);
}

// Si7021 (Silicon Labs datasheet rev 1.2): one- and two-byte commands. 0xF5 and 0xE5 measure humidity (and the
// temperature with it, which 0xE0 then reads, two bytes), 0xF3 and 0xE3 the temperature. Until the conversion ends a
// read isn't acknowledged (0xF5, 0xF3) or is held (0xE5, 0xE3: the clock stretched); then it gives the code's two
// bytes and their CRC-8, once. The code's two lowest bits say what it is: binary 10 humidity, 00 temperature. The user register (0xE7 reads, 0xE6 writes; 0x3A at power on and reset) sets the
// resolution, and with it the conversion: the datasheet's longest, 12, 3.1, 4.5 or 7 ms for humidity plus 10.8, 3.8,
// 6.2 or 2.4 ms for the temperature. A reset (0xFE) leaves it unacknowledged for 15 ms. The electronic ID (0xFA 0x0F,
// 0xFC 0xC9) is an Si7021's with its CRCs, the firmware (0x84 0xB8) 2.0. Its heater, and other commands, end the check.
class Si7021 : public Chip
{
public:
    explicit Si7021(const std::string &sensor) : Chip(sensor, "si7021") {}

    bool write(const uint8_t *data, size_t length, uint64_t now) override
    {
        if (now < _resetUntil) return false;
        if (length == 0U) return true;
        _reply.clear();
        const uint8_t second = length > 1U ? data[1] : 0U;
        const int resolution = ((_user >> 6) & 0x2) | (_user & 0x1);
        switch (data[0])
        {
        case 0xF5:
        case 0xE5:
        case 0xF3:
        case 0xE3:
            _humidity = data[0] == 0xF5 || data[0] == 0xE5;
            _hold = data[0] == 0xE5 || data[0] == 0xE3;
            _measuring = true;
            _start = now;
            _end = now + (_humidity ? HumidityUs[resolution] : 0U) + TemperatureUs[resolution];
            if (_humidity) _humidityAt = now;
            break;
        case 0xE0:
        {
            const uint16_t code = temperatureCode(_humidityAt);
            _reply = {(uint8_t)(code >> 8), (uint8_t)(code & 0xFFU)};
            _replyIsMeasurement = true;
            break;
        }
        case 0xFE:
            _user = 0x3AU;
            _heater = 0U;
            _measuring = false;
            _resetUntil = now + 15000U;
            break;
        case 0xE6:
            if (length < 2U) break;
            _user = (uint8_t)(0x3AU | (second & 0x85U));
            if ((_user & 0x04U) != 0U) nivaloCheckCannot("the sketch turns on the Si7021's heater, which checks don't simulate");
            break;
        case 0xE7: _reply.assign(1U, _user); break;
        case 0x51: _heater = (uint8_t)(second & 0x0FU); break;
        case 0x11: _reply.assign(1U, _heater); break;
        case 0xFA:
        case 0xFC:
        {
            if (length < 2U || second != (data[0] == 0xFA ? 0x0FU : 0xC9U))
            {
                nivaloCheckCannot(command("Si7021", (unsigned)((data[0] << 8) | second), 4));
                break;
            }
            // SNA_3 to SNA_0, each with the CRC of those before; SNB_3 (0x15: an Si7021) to SNB_0, a CRC after each two.
            static const uint8_t Serial[8] = {0x8AU, 0x41U, 0x6CU, 0x03U, 0x15U, 0xFFU, 0xB5U, 0xFFU};
            const uint8_t *serial = Serial + (data[0] == 0xFA ? 0 : 4);
            for (size_t i = 0U; i < 4U; ++i)
            {
                _reply.push_back(serial[i]);
                if (data[0] == 0xFA || i % 2U == 1U) _reply.push_back(crc8(serial, i + 1U, 0x00U));
            }
            break;
        }
        case 0x84:
            if (length < 2U || second != 0xB8U) nivaloCheckCannot(command("Si7021", (unsigned)((data[0] << 8) | second), 4));
            else _reply.assign(1U, 0x20U);
            break;
        default: nivaloCheckCannot(command("Si7021", data[0], 2)); break;
        }
        return true;
    }

    size_t read(uint8_t *data, size_t length, uint64_t now) override
    {
        if (now < _resetUntil) return 0U;
        uint8_t result[3];
        if (!_reply.empty())
        {
            for (size_t i = 0U; i < length; ++i) data[i] = i < _reply.size() ? _reply[i] : 0xFFU;
            _reply.clear();
            if (_replyIsMeasurement) nivaloCheckSensorRead(name.c_str());
            _replyIsMeasurement = false;
            return length;
        }
        if (!_measuring) return 0U;
        if (now < _end)
        {
            if (!_hold) return 0U;
            nivaloCheckSleep(_end - now);
        }
        _measuring = false;
        const int resolution = ((_user >> 6) & 0x2) | (_user & 0x1);
        const uint16_t code =
            _humidity ? (uint16_t)(code16((inputs.at("humidity", _start) + 6.0) * 65536.0 / 125.0, HumidityBits[resolution]) | 0x02U)
                      : temperatureCode(_start);
        measurement(code, 0x00U, result);
        for (size_t i = 0U; i < length; ++i) data[i] = i < 3U ? result[i] : 0xFFU;
        nivaloCheckSensorRead(name.c_str());
        return length;
    }

private:
    uint16_t temperatureCode(uint64_t at) const
    {
        const int resolution = ((_user >> 6) & 0x2) | (_user & 0x1);
        return code16((inputs.at("temperature", at) + 46.85) * 65536.0 / 175.72, TemperatureBits[resolution]);
    }

    static constexpr int HumidityBits[4] = {12, 8, 10, 11};
    static constexpr int TemperatureBits[4] = {14, 12, 13, 11};
    static constexpr uint64_t HumidityUs[4] = {12000U, 3100U, 4500U, 7000U};
    static constexpr uint64_t TemperatureUs[4] = {10800U, 3800U, 6200U, 2400U};

    uint8_t _user = 0x3AU;
    uint8_t _heater = 0U;
    uint64_t _resetUntil = 0U;
    bool _measuring = false;
    bool _humidity = false;
    bool _hold = false;
    uint64_t _start = 0U;
    uint64_t _end = 0U;
    uint64_t _humidityAt = 0U; // the start of the last humidity measurement, whose temperature 0xE0 reads
    std::vector<uint8_t> _reply;
    bool _replyIsMeasurement = false;
};

// SHT31 (Sensirion SHT3x-DIS datasheet v6): two-byte commands. A single-shot measurement, 0x2400, 0x240B or 0x2416
// (high, medium or low repeatability; with clock stretching 0x2C06, 0x2C0D, 0x2C10), takes the datasheet's longest
// time, 15.5, 6.5 or 4.5 ms. Until it ends a read isn't acknowledged (or is held, stretching); then it gives the
// temperature and the humidity, each two bytes and their CRC-8 (from 0xFF), once. 0xF32D reads the status, 0x8010
// after power on and reset, and 0x3041 clears it; a reset (0x30A2) leaves it unacknowledged for 1.5 ms; 0x3066 turns
// the heater off. Its heater, periodic measurements, alerts and other commands end the check.
class Sht31 : public Chip
{
public:
    explicit Sht31(const std::string &sensor) : Chip(sensor, "sht31") {}

    bool write(const uint8_t *data, size_t length, uint64_t now) override
    {
        if (now < _resetUntil) return false;
        if (length < 2U) return true;
        const unsigned code = (unsigned)((data[0] << 8) | data[1]);
        static const unsigned Measure[6] = {0x2400U, 0x240BU, 0x2416U, 0x2C06U, 0x2C0DU, 0x2C10U};
        static const uint64_t MeasureUs[3] = {15500U, 6500U, 4500U};
        _status = false;
        for (int i = 0; i < 6; ++i)
        {
            if (code != Measure[i]) continue;
            _measuring = true;
            _hold = i >= 3;
            _start = now;
            _end = now + MeasureUs[i % 3];
            return true;
        }
        if (code == 0xF32DU) _status = true;
        else if (code == 0x3041U) _statusWord = 0U;
        else if (code == 0x30A2U)
        {
            _statusWord = 0x8010U;
            _measuring = false;
            _resetUntil = now + 1500U;
        }
        else if (code == 0x306DU) nivaloCheckCannot("the sketch turns on the SHT31's heater, which checks don't simulate");
        else if (code != 0x3066U) nivaloCheckCannot(command("SHT31", code, 4));
        return true;
    }

    size_t read(uint8_t *data, size_t length, uint64_t now) override
    {
        if (now < _resetUntil) return 0U;
        uint8_t result[6];
        size_t size = 6U;
        if (_status)
        {
            measurement(_statusWord, 0xFFU, result);
            size = 3U;
        }
        else
        {
            if (!_measuring) return 0U;
            if (now < _end)
            {
                if (!_hold) return 0U;
                nivaloCheckSleep(_end - now);
            }
            _measuring = false;
            measurement(code16((inputs.at("temperature", _start) + 45.0) * 65535.0 / 175.0, 16), 0xFFU, result);
            measurement(code16(inputs.at("humidity", _start) * 65535.0 / 100.0, 16), 0xFFU, result + 3);
            nivaloCheckSensorRead(name.c_str());
        }
        _status = false;
        for (size_t i = 0U; i < length; ++i) data[i] = i < size ? result[i] : 0xFFU;
        return length;
    }

private:
    uint16_t _statusWord = 0x8010U;
    bool _status = false; // the next read is the status
    uint64_t _resetUntil = 0U;
    bool _measuring = false;
    bool _hold = false;
    uint64_t _start = 0U;
    uint64_t _end = 0U;
};

// BH1750 (ROHM BH1750FVI datasheet): one-byte instructions, powered down at power on. 0x00 powers down, 0x01 up, 0x07
// sets the data to 0; 0x10, 0x11 and 0x13 measure continuously (high resolution, high resolution 2, low resolution),
// 0x20, 0x21 and 0x23 once and then power down. A measurement takes the datasheet's typical time, 120 ms at high
// resolution and 16 ms at low, which the library's measurementReady() waits for (a slower part isn't simulated); its
// count is the light at its start times 1.2 (2.4 in mode 2, in steps of 4 at low
// resolution), at most 65535. A read gives the newest count, two bytes. The measurement time register may be
// written (0x40-0x47, 0x60-0x7F), and a reading while it isn't 69, its default, ends the check.
class Bh1750 : public Chip
{
public:
    explicit Bh1750(const std::string &sensor) : Chip(sensor, "bh1750") {}

    bool write(const uint8_t *data, size_t length, uint64_t now) override
    {
        for (size_t i = 0U; i < length; ++i)
        {
            const uint8_t op = data[i];
            update(now);
            if (op == 0x00U) _mode = 0U;
            else if (op == 0x01U) _powered = true;
            else if (op == 0x07U) _count = _powered && _mode == 0U ? 0U : _count;
            else if (op == 0x10U || op == 0x11U || op == 0x13U || op == 0x20U || op == 0x21U || op == 0x23U)
            {
                _mode = op;
                _start = now;
                _powered = true;
            }
            else if ((op & 0xF8U) == 0x40U) _time = (uint8_t)((_time & 0x1FU) | ((op & 0x07U) << 5));
            else if ((op & 0xE0U) == 0x60U) _time = (uint8_t)((_time & 0xE0U) | (op & 0x1FU));
            else nivaloCheckCannot(command("BH1750", op, 2));
            if (op == 0x00U) _powered = false;
        }
        return true;
    }

    size_t read(uint8_t *data, size_t length, uint64_t now) override
    {
        update(now);
        if (_time != 69U)
            nivaloCheckCannot("the sketch changes the BH1750's measurement time, which checks don't simulate");
        for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)(i == 0U ? _count >> 8 : (i == 1U ? _count & 0xFFU : 0xFFU));
        nivaloCheckSensorRead(name.c_str());
        return length;
    }

private:
    uint64_t measureUs() const { return (_mode & 0x0FU) == 0x03U ? 16000U : 120000U; }

    uint16_t countAt(uint64_t at) const
    {
        const double light = inputs.at("light", at);
        double count = light * ((_mode & 0x0FU) == 0x01U ? 2.4 : 1.2);
        if ((_mode & 0x0FU) == 0x03U) count = 4.0 * nearbyint(count / 4.0);
        return (uint16_t)std::min(65535.0, nearbyint(count));
    }

    // The newest measurement that ended by now, in the data register.
    void update(uint64_t now)
    {
        if (_mode == 0U || now < _start + measureUs()) return;
        const uint64_t time = measureUs();
        if ((_mode & 0x20U) != 0U)
        {
            _count = countAt(_start);
            _mode = 0U;
            _powered = false;
            return;
        }
        _count = countAt(_start + ((now - _start) / time - 1U) * time);
    }

    bool _powered = false;
    uint8_t _mode = 0U; // the measurement instruction running, 0 for none
    uint8_t _time = 69U;
    uint16_t _count = 0U;
    uint64_t _start = 0U;
};
} // namespace

Chip *makeIna219(const std::string &sensor) { return new Ina219(sensor); }
Chip *makeSi7021(const std::string &sensor) { return new Si7021(sensor); }
Chip *makeSht31(const std::string &sensor) { return new Sht31(sensor); }
Chip *makeBh1750(const std::string &sensor) { return new Bh1750(sensor); }
} // namespace nivalo_check
