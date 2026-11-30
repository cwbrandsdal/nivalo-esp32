#include "NivaloProvisioningRecords.h"

#include <string.h>

namespace
{
const char SelectorKey[] = "active";

const char *slotKey(char slot) { return slot == 'B' ? "slotB" : "slotA"; }
char otherSlot(char slot) { return slot == 'A' ? 'B' : 'A'; }

struct Expected
{
    const char *value;
    bool equal;
};

bool sameText(const char *text, size_t length, void *context)
{
    Expected &expected = *static_cast<Expected *>(context);
    expected.equal = length == strlen(expected.value) && memcmp(text, expected.value, length) == 0;
    return true;
}

bool checkText(const char *text, size_t length, void *context)
{
    return (*static_cast<NivaloCredentialCheck *>(context))(text, length);
}
} // namespace

NivaloProvisioningRecords::~NivaloProvisioningRecords()
{
    if (_opened)
    {
        nvs_close(_handle);
    }
}

bool NivaloProvisioningRecords::open(const char *space, NivaloCredentialCheck valid)
{
    _valid = valid;
    if (!_opened && valid != NULL)
    {
        _opened = nvs_open(space, NVS_READWRITE, &_handle) == ESP_OK;
    }
    return _opened;
}

NivaloStoreRead NivaloProvisioningRecords::readSelector(char *slot) const
{
    *slot = 'A';
    if (!_opened)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    char value[2] = {0};
    size_t length = sizeof(value);
    const esp_err_t result = nvs_get_str(_handle, SelectorKey, value, &length);
    if (result == ESP_ERR_NVS_NOT_FOUND)
    {
        return NIVALO_STORE_MISSING;
    }
    if (result == ESP_ERR_NVS_INVALID_LENGTH)
    {
        // Longer than one character: not a selector this firmware wrote.
        return NIVALO_STORE_CORRUPT;
    }
    if (result != ESP_OK)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    if (length != sizeof(value) || value[1] != '\0' || (value[0] != 'A' && value[0] != 'B'))
    {
        return NIVALO_STORE_CORRUPT;
    }
    *slot = value[0];
    return NIVALO_STORE_OK;
}

NivaloStoreRead NivaloProvisioningRecords::checkSlot(char slot) const
{
    NivaloCredentialCheck valid = _valid;
    return nivaloLoadNvsRecord(_handle, slotKey(slot), NULL, checkText, &valid);
}

NivaloStoreRead NivaloProvisioningRecords::resolveUnselected(char *slot) const
{
    const NivaloStoreRead a = checkSlot('A');
    const NivaloStoreRead b = checkSlot('B');
    if (a == NIVALO_STORE_UNREADABLE || b == NIVALO_STORE_UNREADABLE)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    if (a == NIVALO_STORE_MISSING && b == NIVALO_STORE_MISSING)
    {
        return NIVALO_STORE_MISSING;
    }
    if (a == NIVALO_STORE_OK && b == NIVALO_STORE_MISSING)
    {
        *slot = 'A';
        return NIVALO_STORE_OK;
    }
    if (b == NIVALO_STORE_OK && a == NIVALO_STORE_MISSING)
    {
        *slot = 'B';
        return NIVALO_STORE_OK;
    }
    // Two identities (which is newer cannot be told) or a damaged slot.
    return NIVALO_STORE_CORRUPT;
}

NivaloStoreRead NivaloProvisioningRecords::resolveActive(char *slot, NivaloStoreRead *selector) const
{
    const NivaloStoreRead selectorRead = readSelector(slot);
    if (selector != NULL)
    {
        *selector = selectorRead;
    }
    if (selectorRead == NIVALO_STORE_OK)
    {
        // A selector is written only after the slot it names: that slot missing is damage.
        const NivaloStoreRead named = checkSlot(*slot);
        return named == NIVALO_STORE_MISSING ? NIVALO_STORE_CORRUPT : named;
    }
    if (selectorRead != NIVALO_STORE_MISSING)
    {
        return selectorRead;
    }
    return resolveUnselected(slot);
}

NivaloStoreRead NivaloProvisioningRecords::loadActive(NivaloNvsRecordParser parse, void *context,
                                                      NivaloStoreRead *selector, char *slot) const
{
    char active = 'A';
    const NivaloStoreRead resolved = resolveActive(&active, selector);
    if (slot != NULL)
    {
        *slot = active;
    }
    if (resolved != NIVALO_STORE_OK)
    {
        return resolved;
    }
    const NivaloStoreRead read = nivaloLoadNvsRecord(_handle, slotKey(active), NULL, parse, context);
    // It was there a moment ago: anything else now is a failure, never absence.
    return read == NIVALO_STORE_MISSING ? NIVALO_STORE_CORRUPT : read;
}

bool NivaloProvisioningRecords::writeVerified(const char *key, const char *value)
{
    // As Preferences::putString(): the same key and string type, committed at once.
    if (nvs_set_str(_handle, key, value) != ESP_OK || nvs_commit(_handle) != ESP_OK)
    {
        return false;
    }
    Expected expected = {value, false};
    return nivaloReadNvsText(_handle, key, sameText, &expected) == NIVALO_STORE_OK && expected.equal;
}

NivaloSlotCommit NivaloProvisioningRecords::commit(const char *encoded)
{
    char current = 'A';
    const NivaloStoreRead selector = readSelector(&current);
    char next = 'B';
    if (selector == NIVALO_STORE_OK)
    {
        // The slot it names is the one in use, readable or not: the other one is written.
        next = otherSlot(current);
    }
    else if (selector == NIVALO_STORE_MISSING)
    {
        char held = 'A';
        const NivaloStoreRead resolved = resolveUnselected(&held);
        if (resolved == NIVALO_STORE_OK)
        {
            next = otherSlot(held);
        }
        else if (resolved != NIVALO_STORE_MISSING)
        {
            return NIVALO_SLOT_STORAGE_UNAVAILABLE;
        }
        // Neither slot holds an identity: the first commit, to slot B as always.
    }
    else
    {
        return NIVALO_SLOT_STORAGE_UNAVAILABLE;
    }
    if (!writeVerified(slotKey(next), encoded))
    {
        return NIVALO_SLOT_WRITE_FAILED;
    }
    const char selectorValue[2] = {next, '\0'};
    char written = 0;
    if (nvs_set_str(_handle, SelectorKey, selectorValue) != ESP_OK || nvs_commit(_handle) != ESP_OK ||
        readSelector(&written) != NIVALO_STORE_OK || written != next)
    {
        return NIVALO_SLOT_WRITE_FAILED;
    }
    return NIVALO_SLOT_COMMITTED;
}

NivaloStoreRead NivaloProvisioningRecords::loadRecord(const char *key, const char *tombstone,
                                                      NivaloNvsRecordParser parse, void *context) const
{
    if (!_opened)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    return nivaloLoadNvsRecord(_handle, key, tombstone, parse, context);
}
