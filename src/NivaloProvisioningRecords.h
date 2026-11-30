#ifndef NIVALO_PROVISIONING_RECORDS_H
#define NIVALO_PROVISIONING_RECORDS_H

// The provisioning store's records in NVS namespace "nivalo-prov": the A/B credential slots
// ("slotA", "slotB") with their selector ("active", "A" or "B"), the pending claim and the USB
// provisioning stage. They are read through one native NVS handle opened once by begin() and
// closed with the object (writes other than a credential commit stay with Preferences; both use
// the same keys and types).
//
// A read that fails is never taken for an absent record, and an absent selector is not proof of a
// never-claimed unit: NVS erases an entry whose CRC check fails, which then reads as not found. So
// the saved identity is:
// - with a selector: the slot it names, which must be there (it is written only after that slot);
// - without one: the only slot that holds an identity; neither slot is a never-claimed unit (the
//   only MISSING); both, or one that is damaged or cannot be read, cannot be decided.
// Any other outcome is a failure (CORRUPT or UNREADABLE), and a commit then writes nothing.

#include <stddef.h>

#include "NivaloNvsText.h"

// Whether a slot's text is a complete saved identity.
typedef bool (*NivaloCredentialCheck)(const char *text, size_t length);

enum NivaloSlotCommit
{
    NIVALO_SLOT_COMMITTED = 0,
    // Which slot is in use could not be decided (selector unreadable or damaged; no selector and
    // the slots do not tell): nothing was written.
    NIVALO_SLOT_STORAGE_UNAVAILABLE,
    // Writing or reading back the inactive slot, or then the selector, failed. The slot in use was
    // not written; the selector may have switched (when only its read-back failed), so what is
    // saved now is unknown until it is read again.
    NIVALO_SLOT_WRITE_FAILED
};

class NivaloProvisioningRecords
{
public:
    NivaloProvisioningRecords() {}
    ~NivaloProvisioningRecords();
    NivaloProvisioningRecords(const NivaloProvisioningRecords &) = delete;
    NivaloProvisioningRecords &operator=(const NivaloProvisioningRecords &) = delete;

    // Opens the namespace read-write (Preferences has created it); true when the handle is open.
    // valid decides whether a slot holds an identity.
    bool open(const char *space, NivaloCredentialCheck valid);
    bool opened() const { return _opened; }

    // The selector into *slot ('A' when it is not OK): OK; MISSING (not found); CORRUPT (a value
    // other than "A" or "B"); UNREADABLE. A fixed two-byte read: no allocation.
    NivaloStoreRead readSelector(char *slot) const;
    // The slot that holds the saved identity into *slot (see above): OK, MISSING (never claimed),
    // CORRUPT or UNREADABLE. *selector (optional) is how the selector read.
    NivaloStoreRead resolveActive(char *slot, NivaloStoreRead *selector = NULL) const;
    // That slot's record through parse; *selector and *slot (optional) say how it was decided.
    NivaloStoreRead loadActive(NivaloNvsRecordParser parse, void *context, NivaloStoreRead *selector = NULL,
                               char *slot = NULL) const;
    // encoded goes into the slot not in use and is read back; then the selector switches to it and
    // is read back. The slot in use is never written; nothing is written when it cannot be decided.
    NivaloSlotCommit commit(const char *encoded);
    // Another record of the namespace (nivaloLoadNvsRecord on this handle).
    NivaloStoreRead loadRecord(const char *key, const char *tombstone, NivaloNvsRecordParser parse,
                               void *context) const;

private:
    NivaloStoreRead checkSlot(char slot) const;
    // No selector: the only slot that holds an identity, MISSING when neither does.
    NivaloStoreRead resolveUnselected(char *slot) const;
    bool writeVerified(const char *key, const char *value);

    nvs_handle_t _handle = 0;
    bool _opened = false;
    NivaloCredentialCheck _valid = NULL;
};

#endif
