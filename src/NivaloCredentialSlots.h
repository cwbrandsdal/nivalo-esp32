#ifndef NIVALO_CREDENTIAL_SLOTS_H
#define NIVALO_CREDENTIAL_SLOTS_H

// The A/B credential slots of NivaloProvisioningStore ("slotA", "slotB" and the selector "active"
// in NVS namespace "nivalo-prov"): which slot is read and how a commit writes, unchanged from
// nivalo-esp32 main at 15a7fbd. They are written against any Preferences-like store, so the host
// tests run this code against a copy of that version on every boot state.
//
// Store::Text is the string type (Arduino String on the device). Store::getString(key, fallback)
// returns fallback for any key it cannot read, as Preferences::getString() does.

#include <stddef.h>

#include "NivaloNvsProbe.h"

namespace NivaloCredentialSlots
{
// The active slot's text into *value, and its key into *key (optional). false when it is empty:
// absent, unreadable, or (for a selector that cannot be read) slot A's.
template <typename Store>
bool load(Store &store, typename Store::Text *value, const char **key = 0)
{
    const typename Store::Text active = store.getString("active", "A");
    const char *slot = active == "B" ? "slotB" : "slotA";
    if (key != 0) *key = slot;
    *value = store.getString(slot, "");
    return value->length() > 0U;
}

// encoded into the slot the selector does not name, read back; then the selector switched to it
// and read back.
template <typename Store>
bool commit(Store &store, const typename Store::Text &encoded)
{
    const typename Store::Text current = store.getString("active", "A");
    const char *next = current == "A" ? "B" : "A";
    const char *key = next[0] == 'B' ? "slotB" : "slotA";
    if (store.putString(key, encoded) != encoded.length() || store.getString(key, "") != encoded) return false;
    if (store.putString("active", next) != 1U || store.getString("active", "") != next) return false;
    return true;
}
} // namespace NivaloCredentialSlots

// A Preferences-like store whose getString() answers an absent key with the fallback without asking
// Preferences (which would log an error for it), and asks Preferences for everything else; writes
// go to Preferences. What every read returns is what Preferences::getString() returns.
template <typename Preferences, typename TextType>
struct NivaloQuietPreferences
{
    typedef TextType Text;
    Preferences &preferences;
    const NivaloNvsProbe &probe;

    Text getString(const char *key, const char *fallback) const
    {
        return probe.absent(key) ? Text(fallback) : preferences.getString(key, fallback);
    }
    size_t putString(const char *key, const Text &value) const { return preferences.putString(key, value); }
    size_t putString(const char *key, const char *value) const { return preferences.putString(key, value); }
};

#endif
