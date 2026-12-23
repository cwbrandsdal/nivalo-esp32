#ifndef NIVALO_STAGED_IMAGE_H
#define NIVALO_STAGED_IMAGE_H

// Writes a downloaded application image into its update slot (NivaloDeviceOta.cpp) so that the slot
// holds no image the bootloader could start until every check accepted it. The first block, with the
// image header's magic byte, is held back and written last, by release(); until then the slot's first
// bytes stay as esp_ota_begin() erased them. A refused, cut-off or stopped download therefore never
// starts through a bootloader fallback, whichever slots the bootloader tries (after a selected image
// stops loading, the board's loader (a pack's ESP-IDF 4.4.7 one, or a PlatformIO upload's 6.1.1 one) leaves
// otadata selecting it, and the order depends on
// the table). As
// Arduino's Update library does, but with every check before the release.
// Writes are whole 32-byte blocks at 32-byte offsets: flash encryption writes 16-byte blocks, and the
// original ESP32 encrypts 32-byte rows, which a half-row write would read back and rewrite. A last
// partial block is padded with 0xFF; the padding lies past the image's signed size, so its value is
// the writer's choice. Arduino-free: the write is a callback, so the host tests run it on a fake slot.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

class NivaloStagedImageWriter
{
public:
    // The block size, and how many bytes from the slot's start are held back until release().
    static const size_t BlockBytes = 32U;

    // Writes size bytes (a multiple of 32) at offset (a multiple of 32) in the slot; false on failure.
    typedef bool (*Write)(void *context, uint32_t offset, const uint8_t *data, size_t size);

    NivaloStagedImageWriter(Write write, void *context) : _write(write), _context(context) {}

    // The image's next bytes. False when a write failed.
    bool append(const uint8_t *data, size_t size)
    {
        while (size > 0U)
        {
            if (_pendingBytes > 0U || size < sizeof(_pending))
            {
                const size_t room = sizeof(_pending) - _pendingBytes;
                const size_t take = room < size ? room : size;
                memcpy(_pending + _pendingBytes, data, take);
                _pendingBytes += take;
                data += take;
                size -= take;
                if (_pendingBytes == sizeof(_pending))
                {
                    _pendingBytes = 0U;
                    if (!emit(_pending, sizeof(_pending))) return false;
                }
                continue;
            }
            const size_t run = size - size % sizeof(_pending);
            if (!emit(data, run)) return false;
            data += run;
            size -= run;
        }
        return true;
    }

    // After the last append: a last partial block, padded with 0xFF. The first block stays held.
    bool finish()
    {
        if (_pendingBytes == 0U) return true;
        memset(_pending + _pendingBytes, 0xFF, sizeof(_pending) - _pendingBytes);
        _pendingBytes = 0U;
        return emit(_pending, sizeof(_pending));
    }

    // Once every check accepted the image: writes its first block, which makes the slot an image.
    bool release() { return _held && _write(_context, 0U, _first, sizeof(_first)); }

private:
    // Whole blocks at the next offset; the first block is held instead of written.
    bool emit(const uint8_t *data, size_t size)
    {
        if (_written == 0U)
        {
            memcpy(_first, data, sizeof(_first));
            _held = true;
            _written = sizeof(_first);
            data += sizeof(_first);
            size -= sizeof(_first);
            if (size == 0U) return true;
        }
        if (!_write(_context, _written, data, size)) return false;
        _written += (uint32_t)size;
        return true;
    }

    Write _write;
    void *_context;
    uint8_t _first[BlockBytes] = {};
    uint8_t _pending[BlockBytes] = {};
    size_t _pendingBytes = 0U;
    uint32_t _written = 0U;
    bool _held = false;
};

#endif
