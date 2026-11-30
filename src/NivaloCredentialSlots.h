#ifndef NIVALO_CREDENTIAL_SLOTS_H
#define NIVALO_CREDENTIAL_SLOTS_H

// The A/B credential slots of NivaloProvisioningStore ("slotA", "slotB" and the selector "active"
// in NVS namespace "nivalo-prov"): which slot is read and how a commit writes, the code of
// nivalo-esp32 main at 15a7fbd unchanged. On the device Store is Preferences itself and Text is
// String, so every read and write is the same call, once, in the same order; the host tests run
// this code against a copy of that version on every boot state.

namespace NivaloCredentialSlots
{
// The active slot's text into *value, and its key into *key (optional). false when it is empty.
template <typename Store, typename Text>
bool load(Store &store, Text *value, const char **key = 0)
{
    const Text active = store.getString("active", "A");
    const char *slot = active == "B" ? "slotB" : "slotA";
    if (key != 0) *key = slot;
    *value = store.getString(slot, "");
    return value->length() > 0U;
}

// encoded into the slot the selector does not name, read back; then the selector switched to it
// and read back.
template <typename Store, typename Text>
bool commit(Store &store, const Text &encoded)
{
    const Text current = store.getString("active", "A");
    const char *next = current == "A" ? "B" : "A";
    const char *key = next[0] == 'B' ? "slotB" : "slotA";
    if (store.putString(key, encoded) != encoded.length() || store.getString(key, "") != encoded) return false;
    if (store.putString("active", next) != 1U || store.getString("active", "") != next) return false;
    return true;
}
} // namespace NivaloCredentialSlots

#endif
