// What check mode's sensor models share (CheckWire.cpp, CheckChips.cpp, CheckPins.cpp): the values the file gives a
// sensor's fields over the sketch's time, and a chip on Wire as its bus sees it.
#ifndef NIVALO_CHECK_CHIPS_H
#define NIVALO_CHECK_CHIPS_H

#include <stddef.h>
#include <stdint.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nivalo_check
{
// A sensor's fields, each from the part's start value (CheckFile.h), then the file's values (or a device run's inputs)
// from their moments on: the newest HistoryMax of each field, the oldest going first.
class Inputs
{
public:
    static const size_t HistoryMax = 256U;
    explicit Inputs(const std::string &part);
    void set(const std::string &field, double value, uint64_t at);
    double at(const std::string &field, uint64_t t) const;
    // The first change of any field after t; UINT64_MAX when none.
    uint64_t changeAfter(uint64_t t) const;

private:
    std::map<std::string, std::vector<std::pair<uint64_t, double>>> _history;
};

// A chip on Wire. Times are the sketch's, in microseconds.
class Chip
{
public:
    Chip(const std::string &sensor, const std::string &part) : name(sensor), inputs(part) {}
    virtual ~Chip() {}
    // A write transaction: false when the chip doesn't acknowledge it.
    virtual bool write(const uint8_t *data, size_t length, uint64_t now) = 0;
    // A read: the bytes read, 0 when the chip doesn't acknowledge it.
    virtual size_t read(uint8_t *data, size_t length, uint64_t now) = 0;

    const std::string name;
    Inputs inputs;
};

Chip *makeIna219(const std::string &sensor);
Chip *makeSi7021(const std::string &sensor);
Chip *makeSht31(const std::string &sensor);
Chip *makeBh1750(const std::string &sensor);

// CRC-8 with the polynomial 0x31, as the Si7021 (from 0x00) and the SHT31 (from 0xFF) send it.
uint8_t crc8(const uint8_t *data, size_t length, uint8_t initial);
} // namespace nivalo_check

#endif
