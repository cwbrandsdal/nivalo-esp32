#include "NivaloProvisioningRecords.h"

#include <string.h>

namespace
{
const char SelectorKey[] = "active";

const char *slotKey(char slot) { return slot == 'B' ? "slotB" : "slotA"; }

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
} // namespace

bool NivaloProvisioningRecords::open(const char *space)
{
    if (!_opened)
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

NivaloStoreRead NivaloProvisioningRecords::loadActive(NivaloNvsRecordParser parse, void *context,
                                                      NivaloStoreRead *selector, char *slot) const
{
    char active = 'A';
    const NivaloStoreRead selectorRead = readSelector(&active);
    if (selector != NULL)
    {
        *selector = selectorRead;
    }
    if (slot != NULL)
    {
        *slot = active;
    }
    if (selectorRead != NIVALO_STORE_OK && selectorRead != NIVALO_STORE_MISSING)
    {
        // Which slot is active is unknown: neither may be read as the saved identity.
        return selectorRead;
    }
    const NivaloStoreRead read = nivaloLoadNvsRecord(_handle, slotKey(active), NULL, parse, context);
    // A selector is written only after the slot it names: that slot missing is damage, never a
    // unit that was not claimed.
    if (selectorRead == NIVALO_STORE_OK && read == NIVALO_STORE_MISSING)
    {
        return NIVALO_STORE_CORRUPT;
    }
    return read;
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
    if (selector != NIVALO_STORE_OK && selector != NIVALO_STORE_MISSING)
    {
        return NIVALO_SLOT_SELECTOR_UNREADABLE;
    }
    const char next = current == 'A' ? 'B' : 'A';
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
