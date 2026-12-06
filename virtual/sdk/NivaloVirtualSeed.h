// The store seed a virtual device's attempt starts with (README, "Virtual board"; Cloud MQTT v1.1 sections 8.4,
// 10.6 and 12.5; nivalo-platform#487). Nothing in the sandbox survives a run, so the platform allocates each
// attempt's ranges and passes their floors in the identity file, and the device starts from them:
//   "seed": { "bootBase": B, "catalogBase": C,
//             "floor": { "sequence": F, "operationId": "<the operation's ID>", "class": "command" | "ota" } }
// - bootBase B (0 to 4294966271): the boot counter starts at B, so this attempt's boots are B + 1 to B + 1024.
// - catalogBase C (0 to 2147482623): with C above 0 the catalog revision starts at C, so the first published one
//   is C + 1; with 0 there is no catalog record, as on a fresh board, and the first is 1.
// - floor (absent or null: none): the highest operation sequence the platform allocated before this attempt, and
//   that operation's ID (whose last eight hex digits are F) and class. The journal starts at highWater F with a
//   done record for it: its ID and class, a fingerprint of zeros (no payload hashes to it) and the result
//   indeterminate / execution_unknown. So a redelivery of F is answered id_conflict and anything below
//   replay_suppressed (section 10.4): nothing at or below the floor executes.
// A missing seed is all zeros (a local run). Anything else in it refuses the identity.
#ifndef NIVALO_VIRTUAL_SEED_H
#define NIVALO_VIRTUAL_SEED_H

#include <ArduinoJson.h>
#include <stdint.h>

#include "NivaloDeviceStore.h"
#include "NivaloJournal.h"

struct NivaloVirtualSeed
{
    uint32_t bootBase = 0U;
    uint32_t catalogBase = 0U;
    uint32_t floorSequence = 0U;
    char floorOperationId[37] = {0};
    uint8_t floorClass = NIVALO_OPERATION_COMMAND;
};

// identity["seed"]; false for a malformed one (out of range, an ID that doesn't name its sequence, an unknown
// member).
bool nivaloVirtualParseSeed(JsonVariantConst seed, NivaloVirtualSeed *out);

// The journal an attempt starts with.
NivaloJournal nivaloVirtualSeedJournal(const char *deviceId, const NivaloVirtualSeed &seed);

// Writes the seed into a store that admitted first enrolment: the catalog record, then the journal, and the boot
// counter last. Admission needs both the journal and the boot counter, so a start that dies midway leaves a store
// the next start refuses (state lost), never a partial seed it would accept.
bool nivaloVirtualSeedStore(NivaloDeviceStore &store, const char *deviceId, const NivaloVirtualSeed &seed);

// Whether a store that admission keeps still fits the attempt: a readable boot counter from B to B + 1023, a readable
// journal at or above F, and a catalog record from C to C + 1023 (none only when C is 0). Each counter's next value
// then stays in the attempt's range of 1024. A store that lost, rolled back or ran past any of them would publish an
// epoch, a catalog revision or an operation outside the attempt's ranges, so the run ends as state lost instead
// (and the store, claims included, stays as it is).
bool nivaloVirtualSeedHolds(NivaloDeviceStore &store, const NivaloVirtualSeed &seed);

#endif
