// The sensors on a pin in check mode (CheckPins.h). Each is alone on its pin, externally powered, and the line idles
// high (the module's pull-up). A pin with no sensor that the sketch reads as a 1-Wire bus, or counts pulses on after
// a start signal, ends the check: the file has nothing there.
#include "CheckPins.h"

#include "CheckChips.h"
#include "CheckInputs.h"
#include "CheckMode.h"

#include <NivaloVirtualBoard.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <map>
#include <memory>
#include <vector>

namespace
{
const uint64_t None = UINT64_MAX;

std::string nothingOn(int pin)
{
    char words[96];
    snprintf(words, sizeof(words), "nothing answers on pin %d. Add: sensor <name> <part> on pin %d", pin, pin);
    return words;
}

// The 1-Wire CRC-8 (x^8 + x^5 + x^4 + 1, least significant bit first), as the ROM and the scratchpad carry it.
uint8_t dallasCrc(const uint8_t *data, size_t length)
{
    uint8_t crc = 0U;
    for (size_t i = 0U; i < length; ++i)
    {
        uint8_t byte = data[i];
        for (int bit = 0; bit < 8; ++bit)
        {
            const bool mix = ((crc ^ byte) & 0x01U) != 0U;
            crc = (uint8_t)(crc >> 1);
            if (mix) crc ^= 0x8CU;
            byte = (uint8_t)(byte >> 1);
        }
    }
    return crc;
}

// DS18B20 (Maxim 19-7487 rev 6). Its ROM is family 0x28, a serial number made from the pin, and their CRC. After a
// reset it takes a ROM command: read 0x33, match 0x55, skip 0xCC or search 0xF0 (an alarm search, 0xEC, ends the
// check); then a function. Convert 0x44 takes 93.75, 187.5, 375 or 750 ms by the resolution (read slots are 0 until
// it ends) and writes the temperature of its start, in steps of the resolution, two's complement in 1/16 C. Read
// scratchpad 0xBE sends its 9 bytes, the last their CRC, and the sketch has read the temperature once the first byte
// has left; until the first conversion it holds the power-on 85 C (0x0550, byte 6 0x0C). Write scratchpad 0x4E takes TH, TL and the configuration; copy 0x48 writes them to the EEPROM (10 ms,
// read slots 0 meanwhile), recall 0xB8 reads them back; read power supply 0xB4 answers 1, external power.
class Ds18b20
{
public:
    Ds18b20(const std::string &name, int pin) : _name(name), _inputs("ds18b20")
    {
        const uint8_t rom[7] = {0x28U, (uint8_t)pin, 0xA1U, 0x6CU, 0x3BU, 0x0DU, 0x00U};
        memcpy(_rom, rom, sizeof(rom));
        _rom[7] = dallasCrc(_rom, 7U);
        memcpy(_scratch + 2, _eeprom, sizeof(_eeprom));
    }
    nivalo_check::Inputs &inputs() { return _inputs; }

    void reset(uint64_t now)
    {
        update(now);
        receive(Rom);
    }

    int slot(int bit, uint64_t now)
    {
        update(now);
        bit &= 1;
        switch (_state)
        {
        case Idle: return bit;
        case Send:
        {
            const int level = bit & _out[_sent++];
            if (_reading && _sent == 8U) nivaloCheckSensorRead(_name.c_str());
            if (_sent == _out.size()) receive(_after);
            return level;
        }
        case Converting: return _converting ? 0 : bit;
        case Busy: return now < _busyUntil ? 0 : bit;
        case Match:
            if (bit != romBit(_index)) _state = Idle;
            else if (++_index == 64) receive(Function);
            return bit;
        case Search:
            // The ROM's bit, its complement, then the board's choice: a device whose bit it isn't drops out.
            if (_phase < 2) return bit & (romBit(_index) ^ _phase++);
            _phase = 0;
            if (bit != romBit(_index)) _state = Idle;
            else if (++_index == 64) receive(Function);
            return bit;
        default:
            _byte = (uint8_t)(_byte | (bit << _count));
            if (++_count == 8) take(_byte, now);
            return bit;
        }
    }

private:
    enum State
    {
        Idle,
        Rom,
        Match,
        Search,
        Function,
        Write,
        Send,
        Converting,
        Busy
    };

    int romBit(int index) const { return (_rom[index / 8] >> (index % 8)) & 1; }

    void receive(State state)
    {
        _state = state;
        _count = 0;
        _byte = 0U;
        _index = 0;
        _phase = 0;
    }

    // reading: the bytes carry the measurement, which the sketch has read once the first has left.
    void send(const uint8_t *bytes, size_t length, State after, bool reading)
    {
        _out.clear();
        for (size_t i = 0U; i < length; ++i)
        {
            for (int bit = 0; bit < 8; ++bit) _out.push_back((bytes[i] >> bit) & 1);
        }
        _sent = 0U;
        _after = after;
        _reading = reading;
        _state = Send;
    }

    void take(uint8_t byte, uint64_t now)
    {
        const State state = _state;
        receive(Idle);
        if (state == Rom)
        {
            if (byte == 0x33U) send(_rom, sizeof(_rom), Function, false);
            else if (byte == 0x55U) _state = Match;
            else if (byte == 0xCCU) receive(Function);
            else if (byte == 0xF0U) _state = Search;
            else if (byte == 0xECU)
                nivaloCheckCannot("the sketch searches for DS18B20 alarms, which checks don't simulate");
            return;
        }
        if (state == Write)
        {
            // TH, TL, then the configuration: only its resolution bits (6, 5) are written.
            _scratch[2 + _written] = _written == 2 ? (uint8_t)((byte & 0x60U) | 0x1FU) : byte;
            if (++_written < 3) receive(Write);
            return;
        }
        switch (byte)
        {
        case 0x44:
            _converting = true;
            _convertStart = now;
            _convertSteps = 8 >> ((_scratch[4] >> 5) & 3);
            _convertEnd = now + ConversionUs[(_scratch[4] >> 5) & 3];
            _state = Converting;
            break;
        case 0xBE:
            _scratch[8] = dallasCrc(_scratch, 8U);
            send(_scratch, sizeof(_scratch), Idle, true);
            break;
        case 0x4E:
            _written = 0;
            receive(Write);
            break;
        case 0x48:
            memcpy(_eeprom, _scratch + 2, sizeof(_eeprom));
            _busyUntil = now + 10000U;
            _state = Busy;
            break;
        case 0xB8:
            memcpy(_scratch + 2, _eeprom, sizeof(_eeprom));
            _busyUntil = now;
            _state = Busy;
            break;
        default: break; // read power supply (0xB4) leaves the line high; other commands aren't the DS18B20's
        }
    }

    void update(uint64_t now)
    {
        if (!_converting || now < _convertEnd) return;
        _converting = false;
        const double steps = (double)_convertSteps;
        const int16_t raw = (int16_t)(steps * nearbyint(_inputs.at("temperature", _convertStart) * 16.0 / steps));
        _scratch[0] = (uint8_t)((uint16_t)raw & 0xFFU);
        _scratch[1] = (uint8_t)((uint16_t)raw >> 8);
        _scratch[6] = (uint8_t)(0x10U - ((uint16_t)raw & 0x0FU));
    }

    static constexpr uint64_t ConversionUs[4] = {93750U, 187500U, 375000U, 750000U};

    std::string _name;
    nivalo_check::Inputs _inputs;
    uint8_t _rom[8];
    uint8_t _eeprom[3] = {0x4BU, 0x46U, 0x7FU};
    uint8_t _scratch[9] = {0x50U, 0x05U, 0x4BU, 0x46U, 0x7FU, 0xFFU, 0x0CU, 0x10U, 0x00U};
    State _state = Idle;
    State _after = Idle;
    int _count = 0;
    uint8_t _byte = 0U;
    int _index = 0;
    int _phase = 0;
    int _written = 0;
    std::vector<int> _out;
    size_t _sent = 0U;
    bool _reading = false;
    bool _converting = false;
    int _convertSteps = 1;
    uint64_t _convertStart = 0U;
    uint64_t _convertEnd = 0U;
    uint64_t _busyUntil = 0U;
};

// DHT22 (Aosong AM2302). The board drives the line low for at least 0.8 ms and lets it go; the sensor answers with
// levels, each so long: high 30 us, low 80, high 80, then 40 bits, each low 50 and high 26 (a 0) or 70 (a 1), and low
// 50 to end. The bits are the humidity and the temperature in tenths (the temperature's highest bit its sign) and the
// low byte of their sum. Each digitalRead() of the pin takes 1 us of the answer, on top of the sketch's time since the
// line was let go: a library that counts reads, as DHT sensor library's expectPulse does, measures the pulses without
// the host's clock, and at the answer's end the time its reads took passes on the check's clock. The sketch has read
// the measurement once it samples the data bits. As the AM2302 does, an answer carries the measurement made at the
// answer before (at power on, the first time). In a device run the answer goes by the reads alone from the first one,
// as in a check, where the clock stands while the sketch reads: the host's putting the thread aside mid-answer
// changes nothing. That first read counts as at most 100 us after the line was let go, inside the 80 us the sensor
// holds it low.
class Dht22
{
public:
    explicit Dht22(const std::string &name) : _name(name), _inputs("dht22") {}
    nivalo_check::Inputs &inputs() { return _inputs; }

    void shown(bool drivenLow, uint64_t now)
    {
        if (drivenLow)
        {
            if (_lowSince == None) _lowSince = now;
            _answerAt = None;
            return;
        }
        if (_lowSince == None) return;
        const bool start = now - _lowSince >= 800U;
        _lowSince = None;
        if (!start) return;
        frame(_measuredAt);
        _measuredAt = now;
        _answerAt = now;
        _reads = 0U;
        _told = false;
        _charged = false;
    }

    int level(uint64_t now)
    {
        if (_answerAt == None) return 1;
        uint64_t elapsed = now - _answerAt;
        if (!nivaloCheckMode())
        {
            if (_reads == 0U) _firstRead = elapsed < 100U ? elapsed : 100U;
            elapsed = _firstRead;
        }
        const uint64_t at = elapsed + _reads++;
        if (at < 30U) return 1;
        if (at < 110U) return 0;
        if (at < 190U) return 1;
        if (!_told)
        {
            _told = true;
            nivaloCheckSensorRead(_name.c_str());
        }
        uint64_t edge = 190U;
        for (int bit = 0; bit < 40; ++bit)
        {
            if (at < edge + 50U) return 0;
            edge += 50U + (((_frame[bit / 8] >> (7 - bit % 8)) & 1U) != 0U ? 70U : 26U);
            if (at < edge) return 1;
        }
        if (at < edge + 50U)
        {
            if (!_charged)
            {
                _charged = true;
                nivaloCheckSleep(at - elapsed);
            }
            return 0;
        }
        _answerAt = None;
        return 1;
    }

private:
    void frame(uint64_t at)
    {
        const long humidity = lround(_inputs.at("humidity", at) * 10.0);
        const long tenths = lround(_inputs.at("temperature", at) * 10.0);
        const uint16_t temperature = (uint16_t)((tenths < 0 ? 0x8000U : 0U) | (uint16_t)labs(tenths));
        _frame[0] = (uint8_t)(humidity >> 8);
        _frame[1] = (uint8_t)(humidity & 0xFF);
        _frame[2] = (uint8_t)(temperature >> 8);
        _frame[3] = (uint8_t)(temperature & 0xFFU);
        _frame[4] = (uint8_t)(_frame[0] + _frame[1] + _frame[2] + _frame[3]);
    }

    std::string _name;
    nivalo_check::Inputs _inputs;
    uint64_t _lowSince = None;
    uint64_t _answerAt = None;
    uint64_t _measuredAt = 0U;
    uint64_t _reads = 0U;
    uint64_t _firstRead = 0U; // a device run's: where the first read of this answer fell
    bool _told = false;    // the sketch sampled this answer's data bits
    bool _charged = false; // this answer's reads took their time on the check's clock
    uint8_t _frame[5] = {0U, 0U, 0U, 0U, 0U};
};

struct OnPin
{
    std::unique_ptr<Ds18b20> ds18b20;
    std::unique_ptr<Dht22> dht22;
};
std::map<int, OnPin> &onPins()
{
    static std::map<int, OnPin> all;
    return all;
}
std::map<std::string, int> &pinOf()
{
    static std::map<std::string, int> all;
    return all;
}

// A pin with no sensor, after a start signal (driven low for at least 0.8 ms, then let go): reads since.
struct Watched
{
    uint64_t lowSince = None;
    uint64_t releasedAt = None;
    uint32_t reads = 0U;
};
std::map<int, Watched> &watched()
{
    static std::map<int, Watched> all;
    return all;
}
} // namespace

void nivaloCheckPinsAttach(const std::string &sensor, const std::string &part, int pin)
{
    NivaloSensorsGuard guard;
    OnPin &on = onPins()[pin];
    if (part == "ds18b20") on.ds18b20.reset(new Ds18b20(sensor, pin));
    else if (part == "dht22") on.dht22.reset(new Dht22(sensor));
    pinOf()[sensor] = pin;
}

void nivaloCheckPinsSet(const std::string &sensor, const std::string &field, double value, uint64_t now)
{
    NivaloSensorsGuard guard;
    const auto found = pinOf().find(sensor);
    if (found == pinOf().end()) return;
    OnPin &on = onPins()[found->second];
    if (on.ds18b20) on.ds18b20->inputs().set(field, value, now);
    if (on.dht22) on.dht22->inputs().set(field, value, now);
}

void nivaloCheckPinsShown(int pin, bool drivenLow, uint64_t now)
{
    NivaloSensorsGuard guard;
    const auto found = onPins().find(pin);
    if (found != onPins().end())
    {
        if (found->second.dht22) found->second.dht22->shown(drivenLow, now);
        return;
    }
    // A pin with no sensor ends only a check.
    if (!nivaloCheckMode()) return;
    Watched &line = watched()[pin];
    if (drivenLow)
    {
        if (line.lowSince == None) line.lowSince = now;
        line.releasedAt = None;
        return;
    }
    if (line.lowSince != None && now - line.lowSince >= 800U)
    {
        line.releasedAt = now;
        line.reads = 0U;
    }
    line.lowSince = None;
}

bool nivaloCheckPinsLevel(int pin, int *level, uint64_t now)
{
    NivaloSensorsGuard guard;
    const auto found = onPins().find(pin);
    if (found != onPins().end())
    {
        *level = found->second.dht22 ? found->second.dht22->level(now) : 1;
        return true;
    }
    if (!nivaloCheckMode()) return false;
    const auto line = watched().find(pin);
    bool high = false;
    if (line == watched().end() || line->second.releasedAt == None || nivaloVirtualPinDriven(pin, &high)) return false;
    if (now > line->second.releasedAt + 2000U) line->second.releasedAt = None;
    else if (++line->second.reads >= 1000U) nivaloCheckCannot(nothingOn(pin));
    return false;
}

void nivaloCheckPinsAnalog(int pin)
{
    NivaloSensorsGuard guard;
    for (const auto &each : pinOf())
    {
        if (each.second == pin)
            nivaloCheckCannot("the sketch reads pin " + std::to_string(pin) +
                              " as an analog input, where the file has the sensor \"" + each.first + "\"");
    }
}

bool nivaloVirtualOneWireReset(int pin)
{
    NivaloSensorsGuard guard;
    const auto found = onPins().find(pin);
    if (!nivaloCheckMode() && found == onPins().end())
    {
        static bool told[64] = {};
        if (pin >= 0 && pin < 64 && !told[pin])
        {
            told[pin] = true;
            char words[80];
            snprintf(words, sizeof(words), "[virtual board] OneWire on GPIO %d: nothing answers\r\n", pin);
            nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(words), strlen(words));
        }
        return false;
    }
    if (found == onPins().end())
    {
        nivaloCheckCannot(nothingOn(pin));
        return false;
    }
    if (!found->second.ds18b20) return false;
    // The board's clock is the check's in check mode (NivaloVirtualBoard.h).
    found->second.ds18b20->reset(nivaloVirtualMicros());
    return true;
}

int nivaloVirtualOneWireSlot(int pin, int bit)
{
    NivaloSensorsGuard guard;
    const auto found = onPins().find(pin);
    if (found == onPins().end() || !found->second.ds18b20) return bit & 1;
    return found->second.ds18b20->slot(bit, nivaloVirtualMicros());
}
