// Opening an OTA update of a slot (esp_ota_begin()), so that a failed attempt leaves nothing behind. ESP-IDF 6.1.1
// hands out the update's handle and lists it as in progress before it erases the slot; an erase that fails returns an
// error with the update still listed, and every later esp_ota_begin() of that slot is refused until a restart, unless
// the update is aborted. Arduino-free; the host tests drive it with a model of ESP-IDF's begin.
#ifndef NIVALO_OTA_BEGIN_H
#define NIVALO_OTA_BEGIN_H

// begin(&handle): true when the update is open. abort(handle) ends one. handle is 0 after a failure.
template <typename Handle, typename Begin, typename Abort> bool nivaloOtaBegin(Handle *handle, Begin begin, Abort abort)
{
    *handle = 0;
    if (begin(handle)) return true;
    if (*handle != 0) (void)abort(*handle);
    *handle = 0;
    return false;
}

#endif
