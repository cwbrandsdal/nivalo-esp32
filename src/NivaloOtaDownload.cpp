// An update's download, alone (NivaloOtaDownload.h).
#include "NivaloOtaDownload.h"

#include <stdio.h>

// The result's message (at most 95 bytes, section 11.4 step 1): what happened to the download, in plain words.
void NivaloOtaDownload::writeMessage()
{
    char status[24] = {0};
    if (_httpStatus >= 100 && _httpStatus <= 999) snprintf(status, sizeof(status), " (HTTP %d)", _httpStatus);
    const char *why = describe(_why);
    if (_outcome == NIVALO_DOWNLOAD_ABORTED)
    {
        if (_tries == 0U)
            snprintf(_message, sizeof(_message), "The download didn't start before the update's deadline");
        else
            snprintf(_message, sizeof(_message), "The download stopped at the update's deadline after %u tries: %s%s",
                     (unsigned)_tries, why, status);
        return;
    }
    if (_outcome == NIVALO_DOWNLOAD_UNCERTAIN)
    {
        snprintf(_message, sizeof(_message), "The image could be neither verified nor cleared from the update slot");
        return;
    }
    if (_tries <= 1U)
        snprintf(_message, sizeof(_message), "The download failed: %s%s", why, status);
    else
        snprintf(_message, sizeof(_message), "The download failed %u times: %s%s", (unsigned)_tries, why, status);
}
