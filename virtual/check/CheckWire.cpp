// The I2C bus in check mode (CheckWire.h): the BME280 and BMP280 as register models.
//
// What the model holds, from the Bosch datasheets (BME280 rev 1.6, BMP280 rev 1.19): chip ID at 0xD0 (0x60, 0x58),
// soft reset at 0xE0 (0xB6; the status register's im_update bit is set while the trims are copied, 2 ms), trims at
// 0x88-0xA1 and 0xE1-0xE7 (humidity, BME280 only), ctrl_hum 0xF2, status 0xF3, ctrl_meas 0xF4, config 0xF5 and the data
// registers 0xF7-0xFE. A forced measurement is taken when ctrl_meas is written with mode 01 or 10: the status register's
// measuring bit is set for the conversion time, the data registers take the values of its start once it ends, and the
// mode reads back as sleep. In normal mode conversions repeat every conversion time plus standby time, each one's data
// appearing at its end. The IIR filter (config bits 4:2, coefficient c of 2 to 16) works on temperature and pressure
// at every conversion, read or not: the new value is (old * (c - 1) + measured) / c, so after n conversions of a
// steady input the old value still weighs ((c - 1) / c)^n. A skipped measurement (oversampling 0) reads 0x80000,
// humidity 0x8000. Writes are register and value pairs; reads go on from the register pointer. The trims are fixed and
// valid; the raw codes are solved through the libraries' own integer compensation, so the library reads the value the
// file set within its resolution.
#include "CheckWire.h"

#include "CheckMode.h"

#include <NivaloVirtualBoard.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <map>
#include <memory>
#include <vector>

// The BMP280 datasheet's example trims (section 3.12), and typical humidity trims.
const NivaloBoschTrims NivaloBoschModelTrims = {27504U, 26435, -1000, 36477U, -10685, 3024, 2855, 140, -7, 15500,
                                                -14600, 6000, 75U, 362, 0U, 313, 50, 30};

int32_t nivaloBoschTemperature(const NivaloBoschTrims &trims, int32_t adcT, int32_t *tFine)
{
    int32_t var1 = (int32_t)((adcT / 8) - ((int32_t)trims.t1 * 2));
    var1 = (var1 * ((int32_t)trims.t2)) / 2048;
    int32_t var2 = (int32_t)((adcT / 16) - ((int32_t)trims.t1));
    var2 = (((var2 * var2) / 4096) * ((int32_t)trims.t3)) / 16384;
    *tFine = var1 + var2;
    return (*tFine * 5 + 128) / 256;
}

double nivaloBoschPressure(const NivaloBoschTrims &trims, int32_t adcP, int32_t tFine)
{
    int64_t var1 = ((int64_t)tFine) - 128000;
    int64_t var2 = var1 * var1 * (int64_t)trims.p6;
    var2 = var2 + ((var1 * (int64_t)trims.p5) * 131072);
    var2 = var2 + (((int64_t)trims.p4) * 34359738368LL);
    var1 = ((var1 * var1 * (int64_t)trims.p3) / 256) + ((var1 * ((int64_t)trims.p2) * 4096));
    const int64_t var3 = ((int64_t)1) * 140737488355328LL;
    var1 = (var3 + var1) * ((int64_t)trims.p1) / 8589934592LL;
    if (var1 == 0) return 0.0;
    int64_t var4 = 1048576 - adcP;
    var4 = (((var4 * 2147483648LL) - var2) * 3125) / var1;
    var1 = (((int64_t)trims.p9) * (var4 / 8192) * (var4 / 8192)) / 33554432;
    var2 = (((int64_t)trims.p8) * var4) / 524288;
    var4 = ((var4 + var1 + var2) / 256) + (((int64_t)trims.p7) * 16);
    return (double)var4 / 256.0;
}

double nivaloBoschHumidity(const NivaloBoschTrims &trims, int32_t adcH, int32_t tFine)
{
    int32_t var1 = tFine - ((int32_t)76800);
    int32_t var2 = (int32_t)(adcH * 16384);
    int32_t var3 = (int32_t)(((int32_t)trims.h4) * 1048576);
    int32_t var4 = ((int32_t)trims.h5) * var1;
    int32_t var5 = (((var2 - var3) - var4) + (int32_t)16384) / 32768;
    var2 = (var1 * ((int32_t)trims.h6)) / 1024;
    var3 = (var1 * ((int32_t)trims.h3)) / 2048;
    var4 = ((var2 * (var3 + (int32_t)32768)) / 1024) + (int32_t)2097152;
    var2 = ((var4 * ((int32_t)trims.h2)) + 8192) / 16384;
    var3 = var5 * var2;
    var4 = ((var3 / 32768) * (var3 / 32768)) / 128;
    var5 = var3 - ((var4 * ((int32_t)trims.h1)) / 16);
    var5 = (var5 < 0 ? 0 : var5);
    var5 = (var5 > 419430400 ? 419430400 : var5);
    return (double)((uint32_t)(var5 / 4096)) / 1024.0;
}

namespace
{
// The code in [low, high] whose value is closest to the target, for a value that rises (rises) or falls with the code.
template <typename Value> int32_t solve(int32_t low, int32_t high, double target, bool rises, Value value)
{
    int32_t a = low, b = high;
    while (b - a > 1)
    {
        const int32_t middle = a + (b - a) / 2;
        if ((value(middle) < target) == rises) a = middle;
        else b = middle;
    }
    return fabs(value(a) - target) <= fabs(value(b) - target) ? a : b;
}
} // namespace

void nivaloBoschRaw(const NivaloBoschTrims &trims, double celsius, double hectopascal, double humidity, int32_t *adcT,
                    int32_t *adcP, int32_t *adcH)
{
    int32_t tFine = 0;
    *adcT = solve(0, 0xFFFFF, celsius * 100.0, true, [&trims](int32_t code) {
        int32_t fine = 0;
        return (double)nivaloBoschTemperature(trims, code, &fine);
    });
    (void)nivaloBoschTemperature(trims, *adcT, &tFine);
    *adcP = solve(0, 0xFFFFF, hectopascal * 100.0, false,
                  [&trims, tFine](int32_t code) { return nivaloBoschPressure(trims, code, tFine); });
    *adcH = solve(0, 0xFFFF, humidity, true, [&trims, tFine](int32_t code) { return nivaloBoschHumidity(trims, code, tFine); });
}

namespace
{
const double OversamplingFactor[8] = {0, 1, 2, 4, 8, 16, 16, 16};
const double Bme280StandbyMs[8] = {0.5, 62.5, 125, 250, 500, 1000, 10, 20};
const double Bmp280StandbyMs[8] = {0.5, 62.5, 125, 250, 500, 1000, 2000, 4000};

class Field
{
public:
    explicit Field(double initial) { _history.push_back(std::make_pair(0ULL, initial)); }
    void set(uint64_t at, double value) { _history.push_back(std::make_pair(at, value)); }
    // The first change after t; UINT64_MAX when none.
    uint64_t changeAfter(uint64_t t) const
    {
        uint64_t next = UINT64_MAX;
        for (const auto &entry : _history)
        {
            if (entry.first > t && entry.first < next) next = entry.first;
        }
        return next;
    }
    double at(uint64_t t) const
    {
        double value = _history.front().second;
        for (const auto &entry : _history)
        {
            if (entry.first <= t) value = entry.second;
        }
        return value;
    }

private:
    std::vector<std::pair<uint64_t, double>> _history;
};

class Bosch
{
public:
    Bosch(const std::string &name, bool humidity)
        : _name(name), _humidity(humidity), _temperature(20.0), _pressure(1013.25), _relative(50.0)
    {
        reset(0U);
    }

    void set(const std::string &field, double value, uint64_t now)
    {
        if (field == "temperature") _temperature.set(now, value);
        else if (field == "pressure") _pressure.set(now, value);
        else if (field == "humidity") _relative.set(now, value);
    }

    void write(const uint8_t *data, size_t length, uint64_t now)
    {
        if (length == 0U) return;
        _pointer = data[0];
        for (size_t i = 0U; i + 1U < length; i += 2U) writeRegister(data[i], data[i + 1U], now);
    }

    size_t read(uint8_t *data, size_t length, uint64_t now)
    {
        bool measurement = false;
        for (size_t i = 0U; i < length; ++i)
        {
            const uint8_t reg = (uint8_t)(_pointer + i);
            if (reg >= 0xF7U && reg <= 0xFEU && (_humidity || reg <= 0xFCU)) measurement = true;
            data[i] = readRegister(reg, now);
        }
        _pointer = (uint8_t)(_pointer + length);
        if (measurement) nivaloCheckSensorRead(_name.c_str());
        return length;
    }

private:
    void reset(uint64_t now)
    {
        _ctrlHum = 0U;
        _ctrlMeas = 0U;
        _config = 0U;
        _resetUntil = now + 2000U;
        _forcedEnd = 0U;
        _forcedPending = false;
        _normalStart = 0U;
        _normalApplied = -1;
        _filtered = false;
        _latchedT = 0x80000;
        _latchedP = 0x80000;
        _latchedH = 0x8000;
    }

    // A conversion takes the datasheets' typical time (BME280 section 9.1, the same terms for the BMP280): what a chip
    // usually needs, and what drivers wait for (Adafruit's begin() reads 100 ms after starting 16-times oversampling,
    // 98 ms typical, 112.8 ms at most). Until the first one ends, the data registers hold their reset value 0x80000,
    // which a driver that doesn't look for it turns into a number, as on the chip.
    uint64_t conversionUs() const
    {
        const double t = OversamplingFactor[(_ctrlMeas >> 5) & 7U];
        const double p = OversamplingFactor[(_ctrlMeas >> 2) & 7U];
        const double h = _humidity ? OversamplingFactor[_ctrlHum & 7U] : 0.0;
        double ms = 1.0 + 2.0 * t;
        if (p > 0.0) ms += 2.0 * p + 0.5;
        if (h > 0.0) ms += 2.0 * h + 0.5;
        return (uint64_t)(ms * 1000.0);
    }

    uint64_t cycleUs() const
    {
        const double standby = (_humidity ? Bme280StandbyMs : Bmp280StandbyMs)[(_config >> 5) & 7U];
        return conversionUs() + (uint64_t)(standby * 1000.0);
    }

    double coefficient() const
    {
        static const double Coefficients[8] = {1, 2, 4, 8, 16, 16, 16, 16};
        return Coefficients[(_config >> 2) & 7U];
    }

    // count conversions, all of the inputs at sampleAt: the filter takes them, and the data registers the result.
    void convert(uint64_t sampleAt, uint64_t count)
    {
        int32_t t = 0, p = 0, h = 0;
        nivaloBoschRaw(NivaloBoschModelTrims, _temperature.at(sampleAt), _pressure.at(sampleAt), _relative.at(sampleAt), &t, &p,
                       &h);
        const double c = coefficient();
        if (!_filtered || c <= 1.0)
        {
            _filterT = t;
            _filterP = p;
            _filtered = true;
        }
        else
        {
            const double old = pow((c - 1.0) / c, (double)count);
            _filterT = t + (_filterT - t) * old;
            _filterP = p + (_filterP - p) * old;
        }
        _latchedT = ((_ctrlMeas >> 5) & 7U) == 0U ? 0x80000 : (int32_t)lround(_filterT);
        _latchedP = ((_ctrlMeas >> 2) & 7U) == 0U ? 0x80000 : (int32_t)lround(_filterP);
        _latchedH = !_humidity || (_ctrlHum & 7U) == 0U ? 0x8000 : h;
    }

    // The first change of an input after t; UINT64_MAX when none.
    uint64_t changeAfter(uint64_t t) const
    {
        uint64_t next = _temperature.changeAfter(t);
        const uint64_t pressure = _pressure.changeAfter(t);
        const uint64_t humidity = _relative.changeAfter(t);
        if (pressure < next) next = pressure;
        if (humidity < next) next = humidity;
        return next;
    }

    void update(uint64_t now)
    {
        if (_forcedPending && now >= _forcedEnd)
        {
            convert(_forcedStart, 1U);
            _forcedPending = false;
            _ctrlMeas = (uint8_t)(_ctrlMeas & ~0x03U); // back to sleep
        }
        if ((_ctrlMeas & 0x03U) == 0x03U && now >= _normalStart + conversionUs())
        {
            // Every conversion that has ended since the last look, in runs of the same inputs.
            const uint64_t cycle = cycleUs();
            const int64_t last = (int64_t)((now - _normalStart - conversionUs()) / cycle);
            int64_t k = _normalApplied + 1;
            while (k <= last)
            {
                const uint64_t sample = _normalStart + (uint64_t)k * cycle;
                const uint64_t change = changeAfter(sample);
                int64_t end = last;
                if (change != UINT64_MAX)
                {
                    const int64_t before = (int64_t)((change - 1U - _normalStart) / cycle);
                    if (before < end) end = before;
                }
                convert(sample, (uint64_t)(end - k + 1));
                k = end + 1;
            }
            _normalApplied = last;
        }
    }

    void writeRegister(uint8_t reg, uint8_t value, uint64_t now)
    {
        update(now);
        switch (reg)
        {
        case 0xE0:
            if (value == 0xB6U) reset(now);
            break;
        case 0xF2:
            if (_humidity) _ctrlHum = (uint8_t)(value & 0x07U);
            break;
        case 0xF4:
            _ctrlMeas = value;
            if ((value & 0x03U) == 0x01U || (value & 0x03U) == 0x02U)
            {
                _forcedStart = now;
                _forcedEnd = now + conversionUs();
                _forcedPending = true;
            }
            else if ((value & 0x03U) == 0x03U)
            {
                _normalStart = now;
                _normalApplied = -1;
            }
            break;
        case 0xF5: _config = (uint8_t)(value & 0xFDU); break;
        default: break;
        }
    }

    uint8_t readRegister(uint8_t reg, uint64_t now)
    {
        update(now);
        const NivaloBoschTrims &trims = NivaloBoschModelTrims;
        uint8_t calibration[42];
        memset(calibration, 0, sizeof(calibration));
        const uint16_t words[12] = {trims.t1, (uint16_t)trims.t2, (uint16_t)trims.t3, trims.p1, (uint16_t)trims.p2,
                                    (uint16_t)trims.p3, (uint16_t)trims.p4, (uint16_t)trims.p5, (uint16_t)trims.p6,
                                    (uint16_t)trims.p7, (uint16_t)trims.p8, (uint16_t)trims.p9};
        if (reg >= 0x88U && reg <= 0x9FU)
        {
            const uint16_t word = words[(reg - 0x88U) / 2U];
            return (uint8_t)(((reg - 0x88U) % 2U) == 0U ? (word & 0xFFU) : (word >> 8));
        }
        if (reg == 0xA1U) return _humidity ? trims.h1 : 0U;
        if (_humidity && reg >= 0xE1U && reg <= 0xE7U)
        {
            switch (reg)
            {
            case 0xE1: return (uint8_t)((uint16_t)trims.h2 & 0xFFU);
            case 0xE2: return (uint8_t)((uint16_t)trims.h2 >> 8);
            case 0xE3: return trims.h3;
            case 0xE4: return (uint8_t)((trims.h4 >> 4) & 0xFF);
            case 0xE5: return (uint8_t)((trims.h4 & 0x0F) | ((trims.h5 & 0x0F) << 4));
            case 0xE6: return (uint8_t)((trims.h5 >> 4) & 0xFF);
            case 0xE7: return (uint8_t)trims.h6;
            default: break;
            }
        }
        switch (reg)
        {
        case 0xD0: return _humidity ? 0x60U : 0x58U;
        case 0xF2: return _humidity ? _ctrlHum : 0U;
        case 0xF3:
        {
            uint8_t status = 0U;
            if (now < _resetUntil) status |= 0x01U;
            bool measuring = _forcedPending && now < _forcedEnd;
            if ((_ctrlMeas & 0x03U) == 0x03U)
            {
                const uint64_t cycle = cycleUs();
                measuring = measuring || (now - _normalStart) % cycle < conversionUs();
            }
            if (measuring) status |= 0x08U;
            return status;
        }
        case 0xF4: return _ctrlMeas;
        case 0xF5: return _config;
        case 0xF7: return (uint8_t)((_latchedP >> 12) & 0xFF);
        case 0xF8: return (uint8_t)((_latchedP >> 4) & 0xFF);
        case 0xF9: return (uint8_t)((_latchedP & 0x0F) << 4);
        case 0xFA: return (uint8_t)((_latchedT >> 12) & 0xFF);
        case 0xFB: return (uint8_t)((_latchedT >> 4) & 0xFF);
        case 0xFC: return (uint8_t)((_latchedT & 0x0F) << 4);
        case 0xFD: return _humidity ? (uint8_t)((_latchedH >> 8) & 0xFF) : 0U;
        case 0xFE: return _humidity ? (uint8_t)(_latchedH & 0xFF) : 0U;
        default: return 0U;
        }
    }

    std::string _name;
    bool _humidity;
    Field _temperature;
    Field _pressure;
    Field _relative;
    uint8_t _pointer = 0U;
    uint8_t _ctrlHum = 0U;
    uint8_t _ctrlMeas = 0U;
    uint8_t _config = 0U;
    uint64_t _resetUntil = 0U;
    uint64_t _forcedStart = 0U;
    uint64_t _forcedEnd = 0U;
    bool _forcedPending = false;
    uint64_t _normalStart = 0U;
    int64_t _normalApplied = -1; // the last normal-mode conversion taken, counted from _normalStart
    bool _filtered = false;      // the filter has a value (from the first conversion after a reset)
    double _filterT = 0.0;
    double _filterP = 0.0;
    int32_t _latchedT = 0x80000;
    int32_t _latchedP = 0x80000;
    int32_t _latchedH = 0x8000;
};

std::map<int, std::unique_ptr<Bosch>> &chips()
{
    static std::map<int, std::unique_ptr<Bosch>> all;
    return all;
}
std::map<std::string, int> &addresses()
{
    static std::map<std::string, int> all;
    return all;
}

void unanswered(int bus, uint8_t address)
{
    char words[160];
    if (nivaloCheckMode())
    {
        if (bus != 0) nivaloCheckCannot("the sketch uses Wire1; checks simulate only Wire");
        snprintf(words, sizeof(words), "nothing answers at 0x%02x. Add: sensor <name> <part> at 0x%02x", address, address);
        nivaloCheckCannot(words);
    }
    static bool told[2][128] = {};
    if (told[bus & 1][address & 0x7FU]) return;
    told[bus & 1][address & 0x7FU] = true;
    snprintf(words, sizeof(words), "[virtual board] Wire%s: nothing answers at 0x%02x\r\n", bus == 0 ? "" : "1", address);
    nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(words), strlen(words));
}

Bosch *chipAt(int bus, uint8_t address)
{
    if (bus != 0)
    {
        if (nivaloCheckMode()) nivaloCheckCannot("the sketch uses Wire1; checks simulate only Wire");
        return nullptr;
    }
    const auto found = chips().find(address);
    return found == chips().end() ? nullptr : found->second.get();
}
} // namespace

void nivaloCheckWireAttach(const std::string &sensor, const std::string &part, int address)
{
    chips()[address].reset(new Bosch(sensor, part == "bme280"));
    addresses()[sensor] = address;
}

void nivaloCheckWireSet(const std::string &sensor, const std::string &field, double value, uint64_t now)
{
    const auto found = addresses().find(sensor);
    if (found == addresses().end()) return;
    chips()[found->second]->set(field, value, now);
}

bool nivaloVirtualI2cWrite(int bus, uint8_t address, const uint8_t *data, size_t length)
{
    Bosch *chip = chipAt(bus, address);
    if (chip == nullptr)
    {
        unanswered(bus, address);
        return false;
    }
    chip->write(data, length, nivaloCheckMode() ? nivaloCheckNow() : 0U);
    return true;
}

size_t nivaloVirtualI2cRead(int bus, uint8_t address, uint8_t *data, size_t length)
{
    Bosch *chip = chipAt(bus, address);
    if (chip == nullptr)
    {
        unanswered(bus, address);
        return 0U;
    }
    return chip->read(data, length, nivaloCheckMode() ? nivaloCheckNow() : 0U);
}
