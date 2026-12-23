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
        if (_tries == 0U)
            snprintf(text, sizeof(text), "The download didn't start before the update's deadline");
        else
            snprintf(text, sizeof(text), "The download stopped at the update's deadline after %u tries: %s%s",
                     (unsigned)_tries, why, status);
    }
    else if (_outcome == NIVALO_DOWNLOAD_UNCERTAIN)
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
