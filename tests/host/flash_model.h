// A partition of NOR flash for the readings log (NivaloLogFlash): an erase sets a 4 KiB sector to 0xFF, a write only
// clears bits. A power cut can be armed at any write or erase: that one is done in part (a write programs a prefix
// and some bits of the next byte; an erase raises a random part of the sector's bits, or leaves it reading blank but
// weak, so that bits written to it later without a new erase come out wrong), and FlashModel::Cut is thrown. Reading
// back what a cut left is the device's restart.
#ifndef NIVALO_HOST_FLASH_MODEL_H
#define NIVALO_HOST_FLASH_MODEL_H

#include <NivaloReadingsLog.h>

#include <stdint.h>
#include <string.h>

#include <functional>
#include <random>
#include <vector>

class FlashModel : public NivaloLogFlash
{
public:
    struct Cut
    {
    };
    enum Op
    {
        OP_WRITE = 1,
        OP_ERASE = 2
    };

    explicit FlashModel(uint32_t sectors, uint32_t seed = 1U)
        : _bytes(sectors * SectorBytes, 0xFFU), _weak(sectors, false), _sectors(sectors), _random(seed)
    {
    }

    uint32_t sectors() const override { return _sectors; }

    bool read(uint32_t address, void *data, size_t length) override
    {
        if (failReads || address + length > _bytes.size()) return false;
        if (failRead && failRead(address, length)) return false;
        memcpy(data, _bytes.data() + address, length);
        return true;
    }

    bool write(uint32_t address, const void *data, size_t length) override
    {
        if (address + length > _bytes.size()) return false;
        ++ops;
        ++writes;
        const uint8_t *source = static_cast<const uint8_t *>(data);
        const bool weak = _weak[address / SectorBytes];
        if (ops == cutAt || (cutWrite && cutWrite(address, source, length)))
        {
            if (cutWritesNothing) throw Cut();
            if (cutBytes >= 0)
            {
                const size_t done = (size_t)cutBytes < length ? (size_t)cutBytes : length;
                for (size_t i = 0U; i < done; ++i) program(address + (uint32_t)i, source[i], weak);
                throw Cut();
            }
            const size_t done = length == 0U ? 0U : (size_t)(_random() % (length + 1U));
            for (size_t i = 0U; i < done; ++i) program(address + (uint32_t)i, source[i], weak);
            if (done < length) program(address + (uint32_t)done, (uint8_t)(source[done] | (uint8_t)_random()), weak);
            throw Cut();
        }
        if (failWrites || ops == failAt) return false;
        for (size_t i = 0U; i < length; ++i) program(address + (uint32_t)i, source[i], weak);
        if (afterOp) afterOp(ops);
        return true;
    }

    bool erase(uint32_t sector) override
    {
        if (sector >= _sectors) return false;
        ++ops;
        ++erases;
        eraseCount.resize(_sectors, 0U);
        eraseCount[sector]++;
        uint8_t *bytes = _bytes.data() + sector * SectorBytes;
        if (ops == cutAt)
        {
            if (_random() % 2U == 0U)
            {
                // Reads blank, doesn't hold.
                memset(bytes, 0xFF, SectorBytes);
                _weak[sector] = true;
            }
            else
            {
                for (uint32_t i = 0U; i < SectorBytes; ++i) bytes[i] |= (uint8_t)_random();
            }
            throw Cut();
        }
        if (failErases || ops == failAt) return false;
        memset(bytes, 0xFF, SectorBytes);
        _weak[sector] = false;
        if (afterOp) afterOp(ops);
        return true;
    }

    // Raw access for tests: another program's data, damage.
    uint8_t *raw() { return _bytes.data(); }
    void scribble(uint32_t address, const void *data, size_t length) { memcpy(_bytes.data() + address, data, length); }

    long ops = 0;
    long cutAt = -1;
    // The write or erase with this number fails without a cut (nothing is changed).
    long failAt = -1;
    long writes = 0;
    long erases = 0;
    // A cut write leaves nothing written (the cut came just before it), or exactly this many bytes (-1: random).
    bool cutWritesNothing = false;
    long cutBytes = -1;
    // The power cut at a write this says yes to; a read this says yes to fails.
    std::function<bool(uint32_t address, const uint8_t *data, size_t length)> cutWrite;
    std::function<bool(uint32_t address, size_t length)> failRead;
    bool failWrites = false;
    bool failErases = false;
    bool failReads = false;
    std::vector<uint32_t> eraseCount;
    // Called after each write or erase that completed, with its number: another program's work in between.
    std::function<void(long)> afterOp;

private:
    void program(uint32_t address, uint8_t value, bool weak)
    {
        uint8_t written = value;
        // A sector whose erase was cut short gives some written bits wrong.
        if (weak) written = (uint8_t)(written & (uint8_t)~(1U << (_random() % 8U)));
        _bytes[address] &= written;
    }

    std::vector<uint8_t> _bytes;
    std::vector<bool> _weak;
    uint32_t _sectors;
    std::mt19937 _random;
};

#endif
