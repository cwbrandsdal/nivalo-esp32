// An update's download, alone (NivaloOtaDownload.h).
#include "NivaloOtaDownload.h"

#include <stdio.h>
#include <string.h>

// The result's message (at most 95 bytes of text, section 11.4 step 1): what happened to the download, in plain words.
// Written in full first, then cut to the result's length without a trailing space, which a message can't end in.
void NivaloOtaDownload::writeMessage()
{
    char status[24] = {0};
    if (_httpStatus >= 100 && _httpStatus <= 999) snprintf(status, sizeof(status), " (HTTP %d)", _httpStatus);
    const char *why = describe(_why);
    char text[192] = {0};
    if (_outcome == NIVALO_DOWNLOAD_ABORTED)
    {
        // The executor's code says why (expired or clock_unsynced), from its own fresh reading: no message beside it.
        _message[0] = '\0';
        return;
    }
    if (_outcome == NIVALO_DOWNLOAD_UNCERTAIN)
    {
        snprintf(text, sizeof(text), "The image could be neither verified nor cleared from the update slot");
    }
    else if (_tries <= 1U)
    {
        snprintf(text, sizeof(text), "The download failed: %s%s", why, status);
    }
    else
    {
        snprintf(text, sizeof(text), "The download failed %u times: %s%s", (unsigned)_tries, why, status);
    }
    size_t length = strlen(text);
    if (length > MessageBytes) length = MessageBytes;
    while (length > 0U && text[length - 1U] == ' ') length--;
    memcpy(_message, text, length);
    _message[length] = '\0';
}

NivaloImageTransfer::Result NivaloImageTransfer::run(Port &port, uint32_t sizeBytes, uint8_t *chunk, size_t chunkBytes,
                                                     uint32_t idleTimeoutMs, uint32_t serviceMs)
{
    Result result;
    uint8_t header[16];
    size_t headerBytes = 0U;
    uint32_t lastData = port.nowMs();
    bool serviced = false;
    uint32_t lastService = 0U;
    while (result.received < sizeBytes)
    {
        if (!serviced || port.nowMs() - lastService >= serviceMs)
        {
            serviced = true;
            lastService = port.nowMs();
            // A transfer that could no longer be activated stops at once (section 9: a fresh reading).
            if (!port.service())
            {
                result.aborted = true;
                return result;
            }
        }
        const int available = port.available();
        if (available <= 0)
        {
            // Closed, or nothing for too long: the connection broke off, worth another try.
            if (available < 0 || port.nowMs() - lastData > idleTimeoutMs)
            {
                result.why = NIVALO_DOWNLOAD_FAILURE_TRANSFER;
                return result;
            }
            port.idle();
            continue;
        }
        size_t wanted = (size_t)available < chunkBytes ? (size_t)available : chunkBytes;
        if (wanted > (size_t)(sizeBytes - result.received)) wanted = (size_t)(sizeBytes - result.received);
        const int read = port.read(chunk, wanted);
        if (read <= 0)
        {
            result.why = NIVALO_DOWNLOAD_FAILURE_TRANSFER;
            return result;
        }
        if (headerBytes < sizeof(header))
        {
            const size_t take = sizeof(header) - headerBytes < (size_t)read ? sizeof(header) - headerBytes : (size_t)read;
            memcpy(header + headerBytes, chunk, take);
            headerBytes += take;
            if (headerBytes == sizeof(header) && !port.forThisChip(header))
            {
                result.why = NIVALO_DOWNLOAD_FAILURE_IMAGE;
                result.otherChip = true;
                return result;
            }
        }
        // The slot's write (or the digest's) failed: the slot's error, never another erase and download.
        if (!port.write(chunk, (size_t)read))
        {
            result.why = NIVALO_DOWNLOAD_FAILURE_SLOT;
            return result;
        }
        result.received += (uint32_t)read;
        lastData = port.nowMs();
        port.progress(result.received);
    }
    // Exactly sizeBytes: anything after them is ignored only if it never arrives.
    if (port.available() > 0) result.why = NIVALO_DOWNLOAD_FAILURE_IMAGE;
    return result;
}
