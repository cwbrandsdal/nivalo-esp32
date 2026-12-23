#ifndef NIVALO_CATALOG_H
#define NIVALO_CATALOG_H

// Capability catalog of specs/cloud-mqtt-v1.1.md section 12, owned by the firmware: the catalog
// revision advances whenever a definition changes, a name is renamed or removed, and stays when
// the same entries are reported again. Removed names are kept as tombstones and re-sent as
// removes with every refresh. The revision, a digest of the live definitions and the names are
// persisted (one blob), so the decision survives reboots and firmware updates. The record belongs to
// the device identity it names (section 15); one from before v1.2 names none and counts as the present
// identity's, until the first start names it.

#include <stddef.h>
#include <stdint.h>

#include "NivaloWire.h"

#include <type_traits>

enum NivaloCapabilityKind
{
    NIVALO_KIND_VARIABLE = 0,
    NIVALO_KIND_FUNCTION = 1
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

static const size_t NivaloCatalogMaxLive = 20U;
static const size_t NivaloCatalogMaxRetired = 16U;
static const size_t NivaloCatalogBlobBytes = 2560U;
static const uint32_t NivaloCatalogMaxRevision = 2147483647UL;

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

enum NivaloCatalogDecision
{
    // Same live definitions as stored: reuse the stored revision.
    NIVALO_CATALOG_UNCHANGED = 0,
    // A new revision: persist next before publishing anything.
    NIVALO_CATALOG_CHANGED = 1,
    // Too many entries, or the revision cannot advance.
    NIVALO_CATALOG_INVALID = 2,
    // The transition cannot be represented: the retired names would exceed the tombstone budget,
    // or a live name would have more than one retired case twin of its kind (an ambiguous
    // case-rename chain). Nothing is stored; the stored history stays as it is.
    NIVALO_CATALOG_REFUSED = 3,
    // No memory for the planner's buffer: nothing was decided or stored; try again.
    NIVALO_CATALOG_NO_MEMORY = 4
};

// Decides the revision for the current registrations. stored is NULL when nothing was persisted
// (first enrollment); a catalog that could not be read must not be passed as NULL. next is built in
// place and must not be stored, so stored and next must be two objects; next holds a catalog only for
// UNCHANGED and CHANGED. A state is 2.4 KB: keep it off a task's stack (a member, or the heap).
NivaloCatalogDecision nivaloPlanCatalog(const NivaloCatalogSource &source, const NivaloCatalogState *stored,
                                        NivaloCatalogState *next);

// Version 2 names the state's identity (owner); version 1, the format from before v1.2, names none, and is what
// an image on trial writes (NivaloDeviceStore::keepEarlierFormats()).
size_t nivaloEncodeCatalog(const NivaloCatalogState &state, uint8_t *output, size_t capacity, uint8_t version = 2U);
// Decodes in place: on false, *state holds no catalog.
bool nivaloDecodeCatalog(const uint8_t *data, size_t length, NivaloCatalogState *state);

// Receives one capability-operations payload ({"source":"esp32","revision":..,"ops":[..]}).
class NivaloCatalogSink
{
public:
    virtual ~NivaloCatalogSink() {}
    virtual bool emitPacket(const char *payload, size_t length) = 0;
};

// The whole catalog at state.revision: an upsert for every live entry and a remove for every
// tombstone, at most 8 operations and maxPayloadBytes per packet. A case-only rename (a removed
// name and a live case twin of one kind) always shares one packet. Returns false when a packet
// could not be built or emitted.
bool nivaloRefreshCatalog(const NivaloCatalogSource &source, const NivaloCatalogState &state,
                          size_t maxPayloadBytes, NivaloCatalogSink &sink);

#endif
