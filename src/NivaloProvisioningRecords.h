#ifndef NIVALO_PROVISIONING_RECORDS_H
#define NIVALO_PROVISIONING_RECORDS_H

// The provisioning store's records in NVS namespace "nivalo-prov": the A/B credential slots
// ("slotA", "slotB") with their selector ("active", "A" or "B"), the pending claim and the USB
// provisioning stage. They are read through one native NVS handle opened once by begin() (writes
// other than a credential commit stay with Preferences; both use the same keys and types).
//
// A read that fails is never taken for an absent record. The saved identity reads MISSING only
// when no selector was ever written and slot A is absent (a never-claimed unit); a selector that
// cannot be read, a value other than "A" or "B", a slot it names that is absent, and a slot that
// cannot be read or parsed are all failures, and a commit is refused, before anything is written,
// when the selector does not read.

#include <stddef.h>

#include "NivaloNvsText.h"

enum NivaloSlotCommit
{
    NIVALO_SLOT_COMMITTED = 0,
    // The selector could not be read (or holds neither "A" nor "B"): nothing was written.
    NIVALO_SLOT_SELECTOR_UNREADABLE,
    // Writing or reading back the inactive slot, or then the selector, failed. The active slot was
    // not written; the selector names the previous slot unless only its read-back failed.
    NIVALO_SLOT_WRITE_FAILED
};

class NivaloProvisioningRecords
{
public:
    // Opens the namespace read-write (Preferences has created it); true when the handle is open.
    bool open(const char *space);
    bool opened() const { return _opened; }

    // The active slot, 'A' or 'B', into *slot: OK; MISSING (never committed, so slot A); CORRUPT
    // (a value other than "A" or "B"); UNREADABLE. A fixed two-byte read: no allocation.
    NivaloStoreRead readSelector(char *slot) const;
    // The active slot's record through parse. *selector and *slot (optional) say which read decided.
    NivaloStoreRead loadActive(NivaloNvsRecordParser parse, void *context, NivaloStoreRead *selector = NULL,
                               char *slot = NULL) const;
    // The inactive slot gets encoded and is read back; then the selector switches to it and is read
    // back. Nothing is written when the selector does not read OK or MISSING.
    NivaloSlotCommit commit(const char *encoded);
    // Another record of the namespace (nivaloLoadNvsRecord on this handle).
    NivaloStoreRead loadRecord(const char *key, const char *tombstone, NivaloNvsRecordParser parse,
                               void *context) const;

private:
    bool writeVerified(const char *key, const char *value);

    nvs_handle_t _handle = 0;
    bool _opened = false;
};

#endif
