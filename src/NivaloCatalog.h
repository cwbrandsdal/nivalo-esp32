#ifndef NIVALO_CATALOG_H
#define NIVALO_CATALOG_H

// Capability catalog of specs/cloud-mqtt-v1.1.md section 12, owned by the firmware: the catalog
// revision advances whenever a definition changes, a name is renamed or removed, and stays when
// the same entries are reported again. Removed names are kept as tombstones and re-sent as
// removes with every refresh. The revision, a digest of the live definitions and the names are
// persisted (one blob, and one beside it for the oldest of more than 16 retired names), so the decision survives
// reboots and firmware updates. The record belongs to
// the device identity it names (section 15); one from before v1.2 names none and counts as the present
// identity's, until the first start names it.
//
// v1.2's settings are a third kind. Their names are kept beside the record, in a record of their own
// (NivaloCatalogSettings), so that the record itself stays what a version without settings reads: a version that
// runs again after an update went back, or one installed over USB. Such a version leaves the settings' record
// alone and never retires their names; on the server they stay in the catalog, where a setting counts only while
// a poll names it (section 20.5 step 2).

#include <stddef.h>
#include <stdint.h>

#include "NivaloWire.h"

#include <type_traits>

enum NivaloCapabilityKind
{
    NIVALO_KIND_VARIABLE = 0,
    NIVALO_KIND_FUNCTION = 1,
    NIVALO_KIND_SETTING = 2
};

// The registered capabilities, as the catalog sees them.
class NivaloCatalogSource
{
public:
    virtual ~NivaloCatalogSource() {}
    virtual size_t capabilityCount() const = 0;
    virtual NivaloCapabilityKind capabilityKind(size_t index) const = 0;
    virtual const char *capabilityName(size_t index) const = 0;
    // The normalized definition object (defaults written explicitly).
    virtual void writeDefinition(size_t index, NivaloJsonWriter &writer) const = 0;
};

// Variables and functions; settings have their own budget below. Room for as many retired names as a sketch can have
// live (section 12.4), so a change to a wholly different sketch always fits.
//
// The record holds the newest 16 retired names, as many as a version before 2.0.1 had room for and reads: a board
// that goes back to one, by an ordinary update or over USB, reads its record and reports its own catalog. More than
// 16 retired names, the oldest of them go into a record beside it (nivaloEncodeCatalogOlder()). That record belongs
// only to the record it was written with: it names the record's identity, revision and CRC, and has one key for odd
// revisions and one for even ones, so the record a new revision replaces keeps its own until the new record is
// stored. One that doesn't belong, or can't be decoded, counts as none: the oldest retired names go, as section 12.4
// lets them. A record with 16 or fewer retired names has none beside it, and an earlier version's reads as it is.
static const size_t NivaloCatalogMaxLive = 20U;
static const size_t NivaloCatalogMaxRetired = NivaloCatalogMaxLive;
static const size_t NivaloCatalogRecordRetired = 16U;
static const size_t NivaloCatalogBlobBytes = 2560U;
// Header, owner, revision, the record's CRC, the count, the names at their longest (kind, length, 64 characters), CRC.
static const size_t NivaloCatalogOlderBlobBytes =
    3U + 36U + 4U + 4U + 1U + (NivaloCatalogMaxRetired - NivaloCatalogRecordRetired) * (2U + 64U) + 4U;
static_assert(3U + 36U + 4U + 32U + 2U + (NivaloCatalogMaxLive + NivaloCatalogRecordRetired) * (2U + 64U) + 4U <=
                  NivaloCatalogBlobBytes,
              "the largest record fits the size an earlier version reads");
static const uint32_t NivaloCatalogMaxRevision = 2147483647UL;
static const size_t NivaloCatalogMaxSettings = 16U;
static const size_t NivaloCatalogMaxRetiredSettings = 16U;
static const size_t NivaloCatalogSettingsBlobBytes = 3U + 36U + 2U + 32U * 25U + 4U;

struct NivaloCatalogName
{
    uint8_t kind = NIVALO_KIND_VARIABLE;
    char name[65] = {0};
};

// Every member defaults to zero (the planner and the decoder clear one with memset).
struct NivaloCatalogState
{
    // The device ID of the identity the record belongs to; empty in a record from before v1.2.
    char owner[37] = {0};
    uint32_t revision = 0U;
    uint8_t digest[32] = {0};
    uint8_t liveCount = 0U;
    NivaloCatalogName live[NivaloCatalogMaxLive];
    uint8_t retiredCount = 0U;
    NivaloCatalogName retired[NivaloCatalogMaxRetired];
};
static_assert(std::is_trivially_copyable<NivaloCatalogState>::value, "a catalog state is cleared with memset");

// The settings' names of a catalog record (v1.2): live and retired, beside the record. It names its identity; one
// of another identity counts as none. The retired ones oldest first, 16 at most, as in the record (section 12.4: when
// the room is full the oldest go, never one the present change retires). Every member defaults to zero.
struct NivaloCatalogSettingName
{
    char name[25] = {0};
};
struct NivaloCatalogSettings
{
    char owner[37] = {0};
    uint8_t liveCount = 0U;
    NivaloCatalogSettingName live[NivaloCatalogMaxSettings];
    uint8_t retiredCount = 0U;
    NivaloCatalogSettingName retired[NivaloCatalogMaxRetiredSettings];
};
static_assert(std::is_trivially_copyable<NivaloCatalogSettings>::value, "settings' names are cleared with memset");

enum NivaloCatalogDecision
{
    // Same live definitions as stored: reuse the stored revision.
    NIVALO_CATALOG_UNCHANGED = 0,
    // A new revision: persist next before publishing anything.
    NIVALO_CATALOG_CHANGED = 1,
    // Too many entries, or the revision cannot advance.
    NIVALO_CATALOG_INVALID = 2,
    // The transition cannot be represented: a live name would have more than one retired case twin of its
    // kind (an ambiguous case-rename chain, section 12.1). Nothing is stored; the stored history stays as it
    // is. A version on trial that gets it goes back (section 11.5). There is room for every name a change
    // retires (the oldest retired names go to make room, never one the change retires; section 12.4).
    NIVALO_CATALOG_REFUSED = 3,
    // No memory for the planner's buffer: nothing was decided or stored; try again.
    NIVALO_CATALOG_NO_MEMORY = 4,
    // An image on trial (NivaloDeviceStore::holdCatalog()): the catalog would have to be stored, so nothing is
    // stored or published until the image is confirmed.
    NIVALO_CATALOG_HELD = 5
};

// Decides the revision for the current registrations. stored is NULL when nothing was persisted
// (first enrollment); a catalog that could not be read must not be passed as NULL. next is built in
// place and must not be stored, so stored and next must be two objects; next holds a catalog only for
// UNCHANGED and CHANGED. A state is 2.7 KB: keep it off a task's stack (a member, or the heap).
// v1.2: storedSettings are the settings' names stored beside stored (NULL: none, and always none without stored);
// nextSettings, which must be given when the source has a setting or storedSettings names one, gets the names
// beside next. Settings have budgets of their own: 16 live and 16 retired.
NivaloCatalogDecision nivaloPlanCatalog(const NivaloCatalogSource &source, const NivaloCatalogState *stored,
                                        NivaloCatalogState *next, const NivaloCatalogSettings *storedSettings = NULL,
                                        NivaloCatalogSettings *nextSettings = NULL);

// The record: the live names and the newest NivaloCatalogRecordRetired retired ones.
size_t nivaloEncodeCatalog(const NivaloCatalogState &state, uint8_t *output, size_t capacity);
// Decodes in place: on false, *state holds no catalog.
bool nivaloDecodeCatalog(const uint8_t *data, size_t length, NivaloCatalogState *state);
// The CRC a record ends with (the last four bytes of what nivaloEncodeCatalog() wrote); 0 for fewer than four.
uint32_t nivaloCatalogRecordCrc(const uint8_t *record, size_t length);
// The record beside it, for a state with more than NivaloCatalogRecordRetired retired names and an owner: the oldest of
// them, the ones the record leaves out, with recordCrc, the CRC of state's record. 0 when there are none, or on failure.
// Its key: nivaloCatalogOlderSlot(state.revision).
size_t nivaloEncodeCatalogOlder(const NivaloCatalogState &state, uint32_t recordCrc, uint8_t *output, size_t capacity);
inline uint8_t nivaloCatalogOlderSlot(uint32_t revision) { return (uint8_t)(revision & 1U); }
// Puts the names of the record beside in front of *state's retired ones, a state just decoded from the record whose CRC
// is recordCrc. False, with *state as it was, when it doesn't decode or doesn't belong to that record: another
// identity, revision or CRC, or a record with room left.
bool nivaloAddOlderRetired(const uint8_t *data, size_t length, uint32_t recordCrc, NivaloCatalogState *state);
// The settings' names beside it. A record without an owner doesn't decode: there is none from before v1.2.
size_t nivaloEncodeCatalogSettings(const NivaloCatalogSettings &settings, uint8_t *output, size_t capacity);
bool nivaloDecodeCatalogSettings(const uint8_t *data, size_t length, NivaloCatalogSettings *settings);

// Receives one capability-operations payload ({"source":"esp32","revision":..,"ops":[..]}).
class NivaloCatalogSink
{
public:
    virtual ~NivaloCatalogSink() {}
    virtual bool emitPacket(const char *payload, size_t length) = 0;
};

// The whole catalog at state.revision: an upsert for every live entry and a remove for every
// tombstone, at most 8 operations and maxPayloadBytes per packet. A case-only rename (a removed
// name and a live case twin of one kind) always shares one packet. The removes that aren't part of
// a rename come last, ordered by kind and name. settings are the settings' names beside state (NULL:
// none). Returns false when a packet could not be built or emitted.
bool nivaloRefreshCatalog(const NivaloCatalogSource &source, const NivaloCatalogState &state,
                          size_t maxPayloadBytes, NivaloCatalogSink &sink, const NivaloCatalogSettings *settings = NULL);

#endif
