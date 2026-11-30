#ifndef NIVALO_NVS_PROBE_H
#define NIVALO_NVS_PROBE_H

// Quiet reads of optional NVS keys. Preferences::getString() logs an error for every key it does not
// find, and an erased or an ordinarily claimed board lacks several (the slot selector, the slots,
// the USB provisioning stage, the setup code). The probe asks NVS the question Preferences asks
// first, the string length (nvs_get_str with no buffer), and reports a key as absent only when NVS
// answers ESP_ERR_NVS_NOT_FOUND, the answer for which Preferences returns its fallback. Every other
// key is still read by Preferences itself, so what a read returns is unchanged; only the error log
// for an absent key goes away. The probe never writes.

#include <nvs.h>

class NivaloNvsProbe
{
public:
    NivaloNvsProbe() {}
    ~NivaloNvsProbe();
    NivaloNvsProbe(const NivaloNvsProbe &) = delete;
    NivaloNvsProbe &operator=(const NivaloNvsProbe &) = delete;

    // A read-only handle on space. When it cannot be opened, absent() is always false (so every
    // read goes to Preferences, as before).
    bool open(const char *space);
    bool absent(const char *key) const;
    // The opposite answer, for reporting: NVS answers anything but ESP_ERR_NVS_NOT_FOUND (the key
    // is there, possibly unreadable). False when the handle is not open.
    bool present(const char *key) const;

private:
    nvs_handle_t _handle = 0;
    bool _opened = false;
};

// The same for one read in a namespace that may not exist yet: true when NVS answers
// ESP_ERR_NVS_NOT_FOUND for the namespace (read-only open) or for the key.
bool nivaloNvsAbsent(const char *space, const char *key);

#endif
