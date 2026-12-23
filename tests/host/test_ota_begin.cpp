// nivaloOtaBegin() against a model of ESP-IDF 6.1.1's esp_ota_begin(): the update is listed with its handle before
// the slot is erased, and an erase that fails returns an error with it still listed. A failed begin must leave nothing
// open, so the next begin of the slot on the same start succeeds.
#include "NivaloOtaBegin.h"

#include <stdint.h>
#include <stdio.h>

namespace
{
int failures = 0;

void expect(bool condition, const char *what)
{
    if (condition) return;
    ++failures;
    printf("FAILED: %s\n", what);
}

// One slot as esp_ota_ops.c keeps it: at most one update in progress.
struct Slot
{
    bool inProgress = false;
    uint32_t openHandle = 0U;
    uint32_t nextHandle = 1U;
    int erasesToFail = 0;
    int aborts = 0;

    bool begin(uint32_t *handle)
    {
        if (inProgress) return false; // ESP_ERR_OTA_ALREADY_IN_PROGRESS, no handle given
        inProgress = true;
        openHandle = nextHandle++;
        *handle = openHandle;
        if (erasesToFail > 0)
        {
            --erasesToFail;
            return false; // the erase failed: the update stays listed
        }
        return true;
    }
    int abort(uint32_t handle)
    {
        ++aborts;
        if (!inProgress || handle != openHandle) return -1;
        inProgress = false;
        openHandle = 0U;
        return 0;
    }
};

bool beginOn(Slot &slot, uint32_t *handle)
{
    return nivaloOtaBegin(
        handle, [&slot](uint32_t *opened) { return slot.begin(opened); },
        [&slot](uint32_t opened) { return slot.abort(opened); });
}
} // namespace

int main()
{
    {
        Slot slot;
        slot.erasesToFail = 1;
        uint32_t handle = 99U;
        expect(!beginOn(slot, &handle), "a begin whose erase fails reports the failure");
        expect(handle == 0U, "a failed begin leaves no handle");
        expect(!slot.inProgress, "a failed begin leaves no update open");
        expect(beginOn(slot, &handle), "the next begin on the same start succeeds");
        expect(handle != 0U && slot.inProgress && slot.openHandle == handle, "it holds the open update");
    }
    {
        Slot slot;
        uint32_t handle = 0U;
        expect(beginOn(slot, &handle) && slot.aborts == 0, "a begin that succeeds aborts nothing");
        uint32_t second = 0U;
        expect(!beginOn(slot, &second), "a second begin while one is open is refused");
        expect(second == 0U && slot.inProgress && slot.openHandle == handle,
               "a refused begin that gave no handle leaves the open update alone");
    }
    if (failures == 0) printf("ota begin: ok\n");
    return failures == 0 ? 0 : 1;
}
