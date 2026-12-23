#ifndef NIVALO_SETTINGS_H
#define NIVALO_SETTINGS_H

// Settings (specs/cloud-mqtt-v1.1.md section 20, v1.2): variables of the sketch, each with a default, whose values
// the server works out and sends as one set. Without Arduino but for String, so the host tests run it, also on
// two real threads.
//
// - The sketch's task, before begin(): the declarations, at most 16 (declare()), then one block for all of them
//   (prepare()). Nothing is allocated for settings after that, and a String setting's buffer is reserved for 64
//   bytes, so a new value never allocates either.
// - The device's task (NivaloDevice, the service's in the starter API): the newest complete generation of this
//   identity at the start (the starter API's service reads it before any network); a new catalog revision keeps
//   each value its new declaration still accepts; a set is checked whole, written into the older generation, read
//   back, and only then offered to the sketch.
// - The sketch's task, after begin(): apply() copies the offered values into the sketch's variables, all of them
//   at once, from Nivalo.loop() (and once in begin()). The two tasks hand the values over under a lock the sketch's
//   task only tries, so it never waits: a set that comes while it copies is copied on its next pass.
// - A set is the present one, the one polls report, once the sketch has copied it (taken()). A newer set can
//   replace one the sketch hasn't copied yet, so the sketch may skip a set: a setting is a state, not an event.
// - Never an action (section 20.4 step 6): nothing here calls the sketch's functions. A sketch may be told that
//   values changed (Nivalo.onSettings()), to configure itself.
//
// A number is kept exactly, in millionths (nivaloParseMicro()): a float holds the nearest value it can, and the
// device reports the one it was sent, so 0.1 stays 0.1.

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include "NivaloCatalog.h"
#include "NivaloDownlink.h"
#include "NivaloUplink.h"

class NivaloDeviceStore;

// The sketch's variable a setting is (Nivalo.h's setting() overloads).
enum NivaloSettingVariable : uint8_t
{
    NIVALO_SETTING_IS_BOOL = 0,
    NIVALO_SETTING_IS_INT,
    NIVALO_SETTING_IS_LONG,
    NIVALO_SETTING_IS_FLOAT,
    NIVALO_SETTING_IS_DOUBLE,
    NIVALO_SETTING_IS_STRING
};

// Why a declaration was refused; the sketch goes on without it (section 20.1).
enum NivaloSettingRefusal : uint8_t
{
    NIVALO_SETTING_DECLARED = 0,
    // Declarations are frozen once begin() has run.
    NIVALO_SETTING_TOO_LATE,
    // Not 1-24 bytes of letters, digits and _.- starting with a letter, or a setting of that name (in any letter
    // case) is declared already.
    NIVALO_SETTING_BAD_NAME,
    // min above max, a bound or the default outside +-4294967295.999999 (for an int or long: outside what it
    // holds), the default outside min and max, or a range on a bool or String.
    NIVALO_SETTING_BAD_RANGE,
    // A unit (32 bytes) or label (48 bytes) that isn't text, or a String's default that isn't 0-64 bytes of text.
    NIVALO_SETTING_BAD_TEXT,
    // A 17th.
    NIVALO_SETTING_TOO_MANY,
    // The defaults would take more than 1,024 bytes.
    NIVALO_SETTING_TOO_LARGE,
    // No memory for the declaration, or for a String's 64 bytes.
    NIVALO_SETTING_NO_MEMORY,
    // The variable is another setting's already.
    NIVALO_SETTING_SAME_VARIABLE
};

// What the device does with a set (section 20.4 step 2).
enum NivaloSettingsOutcome : uint8_t
{
    // A late repeat, or no set now (none of this start's catalog yet, or one is being written): no answer.
    NIVALO_SETTINGS_IGNORED = 0,
    // Another catalog's, or the revision the device holds: answered with a poll, never written.
    NIVALO_SETTINGS_POLL,
    // Refused whole; the next poll says why.
    NIVALO_SETTINGS_REFUSED,
    // Checked: write() writes it on the device's next pass.
    NIVALO_SETTINGS_WRITE,
    // Written and read back: offered to the sketch, which copies it on its next pass; taken() then says so.
    NIVALO_SETTINGS_WRITTEN
};

// What the device asks of the sketch's settings, on its own task. They are the catalog's setting entries too.
class NivaloDeviceSettings : public NivaloCatalogSource, public NivaloPollSettings
{
public:
    // At the device's start, before anything is sent: the values of this identity's newest complete generation
    // that the declarations accept, the defaults for the rest, offered to the sketch. Only reads; may run more than
    // once (the starter API's service reads before any network, and the device's start again).
    virtual void start(NivaloDeviceStore &store, const char *deviceId) = 0;
    // This start's catalog revision, once it is stored (section 12.1). A record of another revision, or one the
    // declarations don't take whole, becomes revision 0 for this one, written before it is reported (20.4 step 5).
    virtual void catalog(uint32_t revision) = 0;
    // A new connection: a refusal is reported only in the connection that refused (section 20.3).
    virtual void connected() = 0;
    // While an update runs on trial (section 11.5 step 4): no set is taken and nothing is written, so the version
    // the board may go back to finds the generations as it left them. Released once the image is kept.
    virtual void hold(bool held) = 0;
    // Where a set on x/down is parsed into (nivaloParseXDown()), so it takes no room on the MQTT callback's stack.
    virtual NivaloSettingsSet *receiving() = 0;
    // A set of a welcomed connection with settings agreed, inside the MQTT callback (its names and texts live
    // only that long): checked whole, nothing written yet.
    virtual NivaloSettingsOutcome check(const NivaloSettingsSet &set) = 0;
    // The device's next pass after a WRITE: WRITTEN, or REFUSED (storage) when the write or its read-back failed.
    // IGNORED when nothing waits.
    virtual NivaloSettingsOutcome write() = 0;
    // The device's pass, while no poll is open: true once the sketch has copied the newest set written, which is the
    // present one from now on, reported by every poll (section 20.4 step 3). Then the device polls.
    virtual bool taken() = 0;
    // This start's catalog revision is known and the sketch has this start's values: polls report settings.
    virtual bool reportable() const = 0;
    // A set is on its way to the sketch: checked and not written yet, or written and not taken yet (taken()). A sleep
    // poll waits for it, and the poll after taken() reports it (section 8.5 with 20.4).
    virtual bool settling() const = 0;
    // For the console: the latest refusal ("revision 5: interval range, extra unknown"), or the present set.
    virtual void describe(char *line, size_t capacity) const = 0;
};

// What the starter API (Nivalo.cpp) asks of the sketch's settings on the sketch's task. Through it and
// NivaloDeviceSettings, a sketch without settings links none of NivaloSettings.
class NivaloSketchSettings
{
public:
    virtual ~NivaloSketchSettings() {}
    // The declarations taken.
    virtual size_t declared() const = 0;
    // Before begin(): the block a set needs; false when it doesn't fit. Declarations are frozen from here on.
    virtual bool prepare() = 0;
    // Between two rounds of loop(): the offered values into the sketch's variables, all at once. True when a
    // variable changed. Never waits: while the device's task holds the values, the next call copies them.
    virtual bool apply() = 0;
    // The console's line for the declarations refused (the first, and how many); false when none was.
    virtual bool describeRefused(char *line, size_t capacity) const = 0;
    virtual NivaloDeviceSettings *device() = 0;
};

class NivaloSettings : public NivaloDeviceSettings, public NivaloSketchSettings
{
public:
    NivaloSettings() {}
    ~NivaloSettings() override;
    NivaloSettings(const NivaloSettings &) = delete;
    NivaloSettings &operator=(const NivaloSettings &) = delete;

    // --- The sketch's task, before begin() ------------------------------------------------------
    // reference is the sketch's variable, of type variable, with static lifetime: its value now is the default.
    // min and max are NaN when not given; unit and label NULL. Anything refused is left out, and noted for
    // describeRefused().
    NivaloSettingRefusal declare(const char *name, NivaloSettingVariable variable, void *reference, double min,
                                 double max, const char *unit, const char *label);
    bool prepare() override;
    size_t count() const { return _count; }
    size_t declared() const override { return _count; }
    bool describeRefused(char *line, size_t capacity) const override;
    NivaloDeviceSettings *device() override { return this; }

    // --- The sketch's task, after begin() -------------------------------------------------------
    bool apply() override;

    // --- NivaloCatalogSource (the setting entries) ------------------------------------------------
    size_t capabilityCount() const override { return _count; }
    NivaloCapabilityKind capabilityKind(size_t) const override { return NIVALO_KIND_SETTING; }
    const char *capabilityName(size_t index) const override;
    void writeDefinition(size_t index, NivaloJsonWriter &writer) const override;

    // --- NivaloDeviceSettings ---------------------------------------------------------------------
    void start(NivaloDeviceStore &store, const char *deviceId) override;
    void catalog(uint32_t revision) override;
    void connected() override { _refused = false; }
    void hold(bool held) override { _held = held; }
    NivaloSettingsSet *receiving() override { return &_received; }
    NivaloSettingsOutcome check(const NivaloSettingsSet &set) override;
    NivaloSettingsOutcome write() override;
    bool taken() override;
    bool reportable() const override;
    bool settling() const override { return _pending || _generation.load(std::memory_order_acquire) != _reported; }
    void describe(char *line, size_t capacity) const override;
    bool writePollSettings(NivaloJsonWriter &writer) const override;

    // The device's present set (the one polls report): its catalog revision (0 before this start's) and revision.
    uint32_t presentCatalog() const { return _cat; }
    uint32_t presentRevision() const { return _rev; }

    // A whole generation at its largest: 16 settings with 24-byte names and 64-byte texts.
    static const size_t RecordBytes = 3U + 36U + 12U + 1U + NivaloSettingsMax * (1U + 24U + 1U + 1U + 64U) + 4U;

private:
    struct Value
    {
        // A number in millionths, or a bool as 1 or 0.
        int64_t number;
        uint8_t textLength;
        char text[65];
    };
    struct Slot
    {
        char name[25];
        char unit[33];
        char label[49];
        uint8_t type;     // NivaloSettingType
        uint8_t variable; // NivaloSettingVariable
        bool hasMin;
        bool hasMax;
        int64_t min;
        int64_t max;
        void *reference;
        Value defaultValue;
        // The present value, the one polls report: what the sketch has copied. The device's task only.
        Value value;
        // The newest value, for the sketch: written on the device's task under the lock, copied on the sketch's
        // under it.
        Value offered;
    };
    struct Why
    {
        char name[25];
        uint8_t reason;
    };

    // The value's problem against slot's declaration (section 20.4 step 2), 0 for none.
    uint8_t problem(const Slot &slot, uint8_t type, int64_t number, const char *text, size_t textLength) const;
    size_t find(const char *name) const;
    struct Header
    {
        uint32_t write;
        uint32_t cat;
        uint32_t rev;
        uint8_t count;
    };
    // A complete generation of this identity in _record (length bytes): its header.
    bool readHeader(size_t length, Header *header) const;
    // The values of the generation in _record into the offered ones: each setting the record's value where its
    // declaration takes it (same type, accepted), the default otherwise. True when it took every one, and the
    // record names no other. Call it with the values locked.
    bool takeValues(size_t length);
    // The device's task, around writing the present values.
    void lockValues();
    void unlockValues() { _lock.store(0U, std::memory_order_release); }
    // _record (length bytes) into the older generation (or one that isn't this identity's), read back.
    bool writeRecord(size_t length);
    // The offered values as a generation in _record; its length.
    size_t encodeOffered(uint32_t write, uint32_t cat, uint32_t rev) const;
    void refuseAll(uint32_t rev, uint8_t reason);
    NivaloSettingRefusal declareOne(const char *name, NivaloSettingVariable variable, void *reference, double min,
                                    double max, const char *unit, const char *label);

    Slot *_slots = nullptr;
    size_t _count = 0U;
    bool _prepared = false;
    // The declarations refused: how many, the first one's name and why (and the setting whose variable it is).
    unsigned _refusedDeclarations = 0U;
    char _firstRefusedName[25] = {0};
    char _firstRefusedOwner[25] = {0};
    NivaloSettingRefusal _firstRefusal = NIVALO_SETTING_DECLARED;
    // A set as nivaloParseXDown() reads it, inside the MQTT callback.
    NivaloSettingsSet _received;
    // The present set's catalog revision and revision; _catalogKnown once this start's catalog is stored. The
    // offered set's revision, the newest written (_rev while the sketch has it).
    uint32_t _cat = 0U;
    uint32_t _rev = 0U;
    uint32_t _offeredRev = 0U;
    bool _catalogKnown = false;
    // The start read a generation of this identity whose names, types and values the declarations take whole, at
    // _recordCat: then it holds for that catalog as it is.
    bool _exactFit = false;
    uint32_t _recordCat = 0U;
    uint32_t _recordRev = 0U;
    // The newest complete generation of this identity (-1: none) and its write number.
    int _newest = -1;
    uint32_t _newestWrite = 0U;
    // A generation could not be read at the start: nothing is written in this start, as the newest is unknown.
    bool _storageUnknown = false;
    // An update on trial (hold()).
    bool _held = false;
    NivaloDeviceStore *_store = nullptr;
    char _owner[37] = {0};
    // The refusal of this connection (section 20.3): the set's revision and every problem by name, in ordinal
    // order, at most 16.
    bool _refused = false;
    uint32_t _refusedRev = 0U;
    uint8_t _whyCount = 0U;
    Why *_why = nullptr;
    // A set check() took, encoded in _record, until write().
    bool _pending = false;
    uint32_t _pendingRev = 0U;
    size_t _pendingLength = 0U;
    // One generation's bytes: read at the start, built and written for a set or a new catalog.
    uint8_t *_record = nullptr;
    // The sketch's task's handover: the device's task bumps _generation with each set it offers, under _lock; the
    // sketch's task copies when it differs from _seen, the one it copied last. _reported (the device's task) is the
    // offer whose values are the present ones.
    std::atomic<uint32_t> _generation{0U};
    std::atomic<uint32_t> _seen{0U};
    std::atomic<uint8_t> _lock{0U};
    uint32_t _reported = 0U;
};

#endif
