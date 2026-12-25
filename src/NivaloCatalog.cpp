#include "NivaloCatalog.h"

#include <new>
#include <string.h>

#include "NivaloSha256.h"

#include "NivaloJournal.h"

namespace
{
// One upsert at its largest: a 64-byte name and a function definition whose displayName (128
// bytes), description (256) and argumentExample (256) all double under JSON escaping, plus the
// fixed members, is about 1550 bytes.
const size_t OpCapacity = 2048U;
const size_t MaxOpsPerPacket = 8U;

const char *kindName(uint8_t kind)
{
    return kind == NIVALO_KIND_FUNCTION ? "function" : kind == NIVALO_KIND_SETTING ? "setting" : "variable";
}

bool settingLive(const NivaloCatalogSettings &settings, const char *name)
{
    for (size_t i = 0U; i < settings.liveCount; i++)
    {
        if (strcmp(settings.live[i].name, name) == 0)
        {
            return true;
        }
    }
    return false;
}

bool liveCaseTwin(const NivaloCatalogSettings &settings, const char *name)
{
    for (size_t i = 0U; i < settings.liveCount; i++)
    {
        if (nivaloAsciiCaseEqual(name, settings.live[i].name))
        {
            return true;
        }
    }
    return false;
}

// Section 12.4's room for retired names, one rule for both records (variables and functions; settings): room names at
// most. Given the historical names still retired, oldest first, and how many the present change retires, it says which
// historical ones go so that all fit: the oldest first of those that aren't a live name's case twin of their kind, then
// the oldest of the rest. Their removes went out with every refresh since they were retired, and the server keeps the
// tombstones (section 12.2). A name the present change retires never goes: false when those alone don't fit. keep[h]
// is true on entry for each historical name and cleared for each that goes; twin[h] says whether it is a live name's
// case twin.
bool makeRoomForRetired(bool *keep, const bool *twin, size_t historical, size_t present, size_t room)
{
    if (present > room)
    {
        return false;
    }
    size_t excess = historical + present > room ? historical + present - room : 0U;
    for (int pass = 0; pass < 2 && excess > 0U; pass++)
    {
        for (size_t h = 0U; h < historical && excess > 0U; h++)
        {
            if (keep[h] && (pass == 1 || !twin[h]))
            {
                keep[h] = false;
                excess--;
            }
        }
    }
    return true;
}

// Within the settings' own room, which makeRoomForRetired() has made.
bool appendRetiredSetting(NivaloCatalogSettings &settings, const char *name)
{
    if (settings.retiredCount == NivaloCatalogMaxRetiredSettings)
    {
        return false;
    }
    memcpy(settings.retired[settings.retiredCount++].name, name, strlen(name) + 1U);
    return true;
}

bool ambiguousSettingRename(const NivaloCatalogSettings &settings)
{
    for (size_t i = 0U; i < settings.liveCount; i++)
    {
        unsigned twins = 0U;
        for (size_t r = 0U; r < settings.retiredCount; r++)
        {
            twins += nivaloAsciiCaseEqual(settings.retired[r].name, settings.live[i].name) ? 1U : 0U;
        }
        if (twins > 1U)
        {
            return true;
        }
    }
    return false;
}

bool sameName(const NivaloCatalogName &entry, uint8_t kind, const char *name)
{
    return entry.kind == kind && strcmp(entry.name, name) == 0;
}

bool isLive(const NivaloCatalogState &state, uint8_t kind, const char *name)
{
    for (size_t i = 0U; i < state.liveCount; i++)
    {
        if (sameName(state.live[i], kind, name))
        {
            return true;
        }
    }
    return false;
}

bool liveCaseTwinOfKind(const NivaloCatalogState &state, const NivaloCatalogName &entry)
{
    for (size_t i = 0U; i < state.liveCount; i++)
    {
        if (state.live[i].kind == entry.kind && nivaloAsciiCaseEqual(state.live[i].name, entry.name))
        {
            return true;
        }
    }
    return false;
}

// Within the room, which makeRoomForRetired() has made.
bool appendRetired(NivaloCatalogState &state, const NivaloCatalogName &entry)
{
    if (state.retiredCount == NivaloCatalogMaxRetired)
    {
        return false;
    }
    state.retired[state.retiredCount++] = entry;
    return true;
}

// The refresh pairs a live name with its retired case twin in one packet (section 12.4). With two
// retired twins the pairing is ambiguous and the server can reject the packet (name-collision).
bool ambiguousCaseRename(const NivaloCatalogState &state)
{
    for (size_t i = 0U; i < state.liveCount; i++)
    {
        unsigned twins = 0U;
        for (size_t r = 0U; r < state.retiredCount; r++)
        {
            if (state.retired[r].kind == state.live[i].kind &&
                nivaloAsciiCaseEqual(state.retired[r].name, state.live[i].name))
            {
                twins++;
            }
        }
        if (twins > 1U)
        {
            return true;
        }
    }
    return false;
}

bool writeUpsert(const NivaloCatalogSource &source, size_t index, char *output, size_t capacity, size_t *length)
{
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("op");
    writer.string("upsert");
    writer.key("kind");
    writer.string(kindName((uint8_t)source.capabilityKind(index)));
    writer.key("name");
    writer.string(source.capabilityName(index));
    writer.key("definition");
    source.writeDefinition(index, writer);
    writer.endObject();
    *length = writer.length();
    return !writer.failed();
}

bool writeRemove(uint8_t kind, const char *name, char *output, size_t capacity, size_t *length)
{
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("op");
    writer.string("remove");
    writer.key("kind");
    writer.string(kindName(kind));
    writer.key("name");
    writer.string(name);
    writer.endObject();
    *length = writer.length();
    return !writer.failed();
}

class Packer
{
public:
    Packer(char *buffer, size_t capacity, uint32_t revision, NivaloCatalogSink &sink)
        : _buffer(buffer), _capacity(capacity), _revision(revision), _sink(sink)
    {
        start();
    }

    // Adds a group of operations that must share one packet.
    bool group(char *const *ops, const size_t *lengths, size_t count)
    {
        size_t bytes = 0U;
        for (size_t i = 0U; i < count; i++)
        {
            bytes += lengths[i] + 1U;
        }
        if (_ops > 0U && (_ops + count > MaxOpsPerPacket || _length + bytes + 2U >= _capacity))
        {
            if (!flush())
            {
                return false;
            }
        }
        if (count > MaxOpsPerPacket || _length + bytes + 2U >= _capacity)
        {
            return false;
        }
        for (size_t i = 0U; i < count; i++)
        {
            if (_ops > 0U)
            {
                _buffer[_length++] = ',';
            }
            memcpy(_buffer + _length, ops[i], lengths[i]);
            _length += lengths[i];
            _ops++;
        }
        return true;
    }

    bool flush()
    {
        if (_ops == 0U)
        {
            return true;
        }
        _buffer[_length++] = ']';
        _buffer[_length++] = '}';
        _buffer[_length] = '\0';
        const bool emitted = _sink.emitPacket(_buffer, _length);
        start();
        return emitted;
    }

private:
    void start()
    {
        NivaloJsonWriter writer(_buffer, _capacity);
        writer.beginObject();
        writer.key("source");
        writer.string("esp32");
        writer.key("revision");
        writer.uint(_revision);
        writer.key("ops");
        _length = writer.length();
        _buffer[_length++] = '[';
        _buffer[_length] = '\0';
        _ops = 0U;
    }

    char *_buffer;
    size_t _capacity;
    uint32_t _revision;
    NivaloCatalogSink &_sink;
    size_t _length = 0U;
    size_t _ops = 0U;
};
} // namespace

NivaloCatalogDecision nivaloPlanCatalog(const NivaloCatalogSource &source, const NivaloCatalogState *stored,
                                        NivaloCatalogState *next, const NivaloCatalogSettings *storedSettings,
                                        NivaloCatalogSettings *nextSettings)
{
    if (next == NULL)
    {
        return NIVALO_CATALOG_INVALID;
    }
    // A first enrollment starts with nothing retired (section 15).
    storedSettings = stored == NULL ? NULL : storedSettings;
    const size_t count = source.capabilityCount();
    size_t settings = 0U;
    for (size_t i = 0U; i < count; i++)
    {
        settings += source.capabilityKind(i) == NIVALO_KIND_SETTING ? 1U : 0U;
    }
    const bool namedSettings =
        storedSettings != NULL && (storedSettings->liveCount > 0U || storedSettings->retiredCount > 0U);
    if (count - settings > NivaloCatalogMaxLive || settings > NivaloCatalogMaxSettings ||
        ((settings > 0U || namedSettings) && nextSettings == NULL))
    {
        return NIVALO_CATALOG_INVALID;
    }
    // The settings' names beside the record: the live ones, and every one retired so far (as below).
    if (nextSettings != NULL)
    {
        memset(static_cast<void *>(nextSettings), 0, sizeof(*nextSettings));
        for (size_t i = 0U; i < count; i++)
        {
            if (source.capabilityKind(i) != NIVALO_KIND_SETTING)
            {
                continue;
            }
            if (!nivaloIsSettingName(source.capabilityName(i)))
            {
                return NIVALO_CATALOG_INVALID;
            }
            memcpy(nextSettings->live[nextSettings->liveCount++].name, source.capabilityName(i),
                   strlen(source.capabilityName(i)) + 1U);
        }
        // The historical names still retired, oldest first, then the ones this change retires, within the room
        // (makeRoomForRetired()). At most 16 settings are live, so the present change always fits.
        const NivaloCatalogSettingName *historical[NivaloCatalogMaxRetiredSettings] = {};
        bool keep[NivaloCatalogMaxRetiredSettings] = {};
        bool twin[NivaloCatalogMaxRetiredSettings] = {};
        size_t historicalCount = 0U;
        size_t present = 0U;
        for (size_t i = 0U; storedSettings != NULL && i < storedSettings->retiredCount && i < NivaloCatalogMaxRetiredSettings;
             i++)
        {
            if (!settingLive(*nextSettings, storedSettings->retired[i].name))
            {
                historical[historicalCount] = &storedSettings->retired[i];
                keep[historicalCount] = true;
                twin[historicalCount++] = liveCaseTwin(*nextSettings, storedSettings->retired[i].name);
            }
        }
        for (size_t i = 0U; storedSettings != NULL && i < storedSettings->liveCount; i++)
        {
            present += settingLive(*nextSettings, storedSettings->live[i].name) ? 0U : 1U;
        }
        if (!makeRoomForRetired(keep, twin, historicalCount, present, NivaloCatalogMaxRetiredSettings))
        {
            return NIVALO_CATALOG_REFUSED;
        }
        for (size_t h = 0U; h < historicalCount; h++)
        {
            if (keep[h] && !appendRetiredSetting(*nextSettings, historical[h]->name))
            {
                return NIVALO_CATALOG_REFUSED;
            }
        }
        for (size_t i = 0U; storedSettings != NULL && i < storedSettings->liveCount; i++)
        {
            if (!settingLive(*nextSettings, storedSettings->live[i].name) &&
                !appendRetiredSetting(*nextSettings, storedSettings->live[i].name))
            {
                return NIVALO_CATALOG_REFUSED;
            }
        }
        if (ambiguousSettingRename(*nextSettings))
        {
            return NIVALO_CATALOG_REFUSED;
        }
    }
    // Digest over the live entries ordered by kind, then name.
    size_t order[NivaloCatalogMaxLive + NivaloCatalogMaxSettings];
    for (size_t i = 0U; i < count; i++)
    {
        size_t position = i;
        while (position > 0U)
        {
            const size_t previous = order[position - 1U];
            const int byKind = (int)source.capabilityKind(previous) - (int)source.capabilityKind(i);
            if (byKind < 0 || (byKind == 0 && strcmp(source.capabilityName(previous), source.capabilityName(i)) < 0))
            {
                break;
            }
            order[position] = previous;
            position--;
        }
        order[position] = i;
    }
    char *definition = new (std::nothrow) char[OpCapacity];
    if (definition == NULL)
    {
        return NIVALO_CATALOG_NO_MEMORY;
    }
    NivaloSha256 sha;
    bool ok = true;
    for (size_t k = 0U; ok && k < count; k++)
    {
        const size_t i = order[k];
        const uint8_t kind = (uint8_t)source.capabilityKind(i);
        const char *name = source.capabilityName(i);
        NivaloJsonWriter writer(definition, OpCapacity);
        source.writeDefinition(i, writer);
        const uint8_t zero = 0U;
        ok = !writer.failed() && nivaloIsName(name) && sha.update(&kind, 1U) && sha.update(name, strlen(name)) && sha.update(&zero, 1U) &&
             sha.update(writer.c_str(), writer.length()) && sha.update(&zero, 1U);
    }
    uint8_t digest[32];
    ok = ok && sha.finish(digest);
    delete[] definition;
    if (!ok)
    {
        return NIVALO_CATALOG_INVALID;
    }

    if (stored != NULL && memcmp(stored->digest, digest, sizeof(digest)) == 0)
    {
        *next = *stored;
        return NIVALO_CATALOG_UNCHANGED;
    }
    if (stored != NULL && stored->revision >= NivaloCatalogMaxRevision)
    {
        return NIVALO_CATALOG_INVALID;
    }
    // Built in place: next is the only copy (it is never stored; NivaloCatalog.h).
    NivaloCatalogState &state = *next;
    // Every member's default is zero; a temporary would put a second state on the stack.
    memset(static_cast<void *>(&state), 0, sizeof(state));
    state.revision = stored == NULL ? 1U : stored->revision + 1U;
    memcpy(state.digest, digest, sizeof(digest));
    // Variables and functions; the settings' names are beside it (nextSettings).
    for (size_t i = 0U; i < count; i++)
    {
        if (source.capabilityKind(i) == NIVALO_KIND_SETTING)
        {
            continue;
        }
        state.live[state.liveCount].kind = (uint8_t)source.capabilityKind(i);
        memcpy(state.live[state.liveCount].name, source.capabilityName(i), strlen(source.capabilityName(i)) + 1U);
        state.liveCount++;
    }
    if (stored != NULL)
    {
        // The historical names still retired, oldest first, then the ones this change retires, within the room
        // (makeRoomForRetired()). Up to 20 are live and there is room for 20, so the present change always fits.
        const NivaloCatalogName *historical[NivaloCatalogMaxRetired] = {};
        bool keep[NivaloCatalogMaxRetired] = {};
        bool twin[NivaloCatalogMaxRetired] = {};
        size_t historicalCount = 0U;
        size_t present = 0U;
        for (size_t i = 0U; i < stored->retiredCount && i < NivaloCatalogMaxRetired; i++)
        {
            if (!isLive(state, stored->retired[i].kind, stored->retired[i].name))
            {
                historical[historicalCount] = &stored->retired[i];
                keep[historicalCount] = true;
                twin[historicalCount++] = liveCaseTwinOfKind(state, stored->retired[i]);
            }
        }
        for (size_t i = 0U; i < stored->liveCount; i++)
        {
            present += isLive(state, stored->live[i].kind, stored->live[i].name) ? 0U : 1U;
        }
        if (!makeRoomForRetired(keep, twin, historicalCount, present, NivaloCatalogMaxRetired))
        {
            return NIVALO_CATALOG_REFUSED;
        }
        for (size_t h = 0U; h < historicalCount; h++)
        {
            if (keep[h] && !appendRetired(state, *historical[h]))
            {
                return NIVALO_CATALOG_REFUSED;
            }
        }
        for (size_t i = 0U; i < stored->liveCount; i++)
        {
            if (!isLive(state, stored->live[i].kind, stored->live[i].name) && !appendRetired(state, stored->live[i]))
            {
                return NIVALO_CATALOG_REFUSED;
            }
        }
    }
    if (ambiguousCaseRename(state))
    {
        return NIVALO_CATALOG_REFUSED;
    }
    return NIVALO_CATALOG_CHANGED;
}

size_t nivaloEncodeCatalog(const NivaloCatalogState &state, uint8_t *output, size_t capacity)
{
    if (output == NULL || state.liveCount > NivaloCatalogMaxLive || state.retiredCount > NivaloCatalogMaxRetired)
    {
        return 0U;
    }
    size_t length = 0U;
    bool failed = false;
    auto put = [&](uint8_t value) {
        if (length >= capacity)
        {
            failed = true;
            return;
        }
        output[length++] = value;
    };
    auto putName = [&](const NivaloCatalogName &entry) {
        const size_t nameLength = strnlen(entry.name, 64U);
        put(entry.kind);
        put((uint8_t)nameLength);
        for (size_t i = 0U; i < nameLength; i++)
        {
            put((uint8_t)entry.name[i]);
        }
    };
    // Version 2 names its identity after the header (36 zero bytes when it has none); version 1 didn't.
    put('N');
    put('C');
    put(2U);
    const size_t ownerLength = strnlen(state.owner, 36U);
    for (size_t i = 0U; i < 36U; i++)
    {
        put(i < ownerLength ? (uint8_t)state.owner[i] : 0U);
    }
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(state.revision >> (8 * i)));
    }
    for (size_t i = 0U; i < sizeof(state.digest); i++)
    {
        put(state.digest[i]);
    }
    put(state.liveCount);
    for (size_t i = 0U; i < state.liveCount; i++)
    {
        putName(state.live[i]);
    }
    // The newest retired names: the ones before them are beside the record (nivaloEncodeCatalogOlder()).
    const size_t older = state.retiredCount > NivaloCatalogRecordRetired ? state.retiredCount - NivaloCatalogRecordRetired : 0U;
    put((uint8_t)(state.retiredCount - older));
    for (size_t i = older; i < state.retiredCount; i++)
    {
        putName(state.retired[i]);
    }
    const uint32_t crc = nivaloCrc32(output, failed ? 0U : length);
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(crc >> (8 * i)));
    }
    return failed ? 0U : length;
}

bool nivaloDecodeCatalog(const uint8_t *data, size_t length, NivaloCatalogState *state)
{
    if (data == NULL || state == NULL || length < 3U + 4U + 32U + 2U + 4U || data[0] != 'N' || data[1] != 'C' ||
        (data[2] != 1U && data[2] != 2U) || (data[2] == 2U && length < 3U + 36U + 4U + 32U + 2U + 4U))
    {
        return false;
    }
    const uint32_t stored = (uint32_t)data[length - 4U] | ((uint32_t)data[length - 3U] << 8U) |
                            ((uint32_t)data[length - 2U] << 16U) | ((uint32_t)data[length - 1U] << 24U);
    if (stored != nivaloCrc32(data, length - 4U))
    {
        return false;
    }
    const size_t end = length - 4U;
    size_t position = 3U;
    // Decoded in place, so the caller's object is the only copy; on false it holds no catalog.
    NivaloCatalogState &decoded = *state;
    memset(static_cast<void *>(&decoded), 0, sizeof(decoded));
    if (data[2] == 2U)
    {
        memcpy(decoded.owner, data + position, 36U);
        decoded.owner[36] = '\0';
        position += 36U;
        if (decoded.owner[0] != '\0' && !nivaloIsUuid(decoded.owner))
        {
            return false;
        }
    }
    for (int i = 0; i < 4; i++)
    {
        decoded.revision |= (uint32_t)data[position++] << (8 * i);
    }
    memcpy(decoded.digest, data + position, sizeof(decoded.digest));
    position += sizeof(decoded.digest);
    auto readNames = [&](NivaloCatalogName *names, uint8_t *count, size_t maximum) -> bool {
        if (position >= end)
        {
            return false;
        }
        *count = data[position++];
        if (*count > maximum)
        {
            return false;
        }
        for (size_t i = 0U; i < *count; i++)
        {
            if (end - position < 2U)
            {
                return false;
            }
            names[i].kind = data[position++];
            const size_t nameLength = data[position++];
            if (names[i].kind > NIVALO_KIND_FUNCTION || nameLength == 0U || nameLength > 64U || end - position < nameLength)
            {
                return false;
            }
            memcpy(names[i].name, data + position, nameLength);
            names[i].name[nameLength] = '\0';
            position += nameLength;
            if (!nivaloIsName(names[i].name))
            {
                return false;
            }
        }
        return true;
    };
    if (!readNames(decoded.live, &decoded.liveCount, NivaloCatalogMaxLive) ||
        !readNames(decoded.retired, &decoded.retiredCount, NivaloCatalogRecordRetired) || position != end ||
        decoded.revision == 0U || decoded.revision > NivaloCatalogMaxRevision)
    {
        return false;
    }
    return true;
}

uint32_t nivaloCatalogRecordCrc(const uint8_t *record, size_t length)
{
    return record == NULL || length < 4U ? 0U
                                         : (uint32_t)record[length - 4U] | ((uint32_t)record[length - 3U] << 8U) |
                                               ((uint32_t)record[length - 2U] << 16U) | ((uint32_t)record[length - 1U] << 24U);
}

size_t nivaloEncodeCatalogOlder(const NivaloCatalogState &state, uint32_t recordCrc, uint8_t *output, size_t capacity)
{
    if (output == NULL || !nivaloIsUuid(state.owner) || state.retiredCount <= NivaloCatalogRecordRetired ||
        state.retiredCount > NivaloCatalogMaxRetired)
    {
        return 0U;
    }
    size_t length = 0U;
    bool failed = false;
    auto put = [&](uint8_t value) {
        if (length >= capacity)
        {
            failed = true;
            return;
        }
        output[length++] = value;
    };
    put('N');
    put('O');
    put(1U);
    for (size_t i = 0U; i < 36U; i++)
    {
        put((uint8_t)state.owner[i]);
    }
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(state.revision >> (8 * i)));
    }
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(recordCrc >> (8 * i)));
    }
    // The oldest, the ones the record leaves out, oldest first.
    const size_t count = state.retiredCount - NivaloCatalogRecordRetired;
    put((uint8_t)count);
    for (size_t i = 0U; i < count; i++)
    {
        const size_t nameLength = strnlen(state.retired[i].name, 64U);
        put(state.retired[i].kind);
        put((uint8_t)nameLength);
        for (size_t c = 0U; c < nameLength; c++)
        {
            put((uint8_t)state.retired[i].name[c]);
        }
    }
    const uint32_t crc = nivaloCrc32(output, failed ? 0U : length);
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(crc >> (8 * i)));
    }
    return failed ? 0U : length;
}

bool nivaloAddOlderRetired(const uint8_t *data, size_t length, uint32_t recordCrc, NivaloCatalogState *state)
{
    const size_t fixed = 3U + 36U + 4U + 4U + 1U;
    if (data == NULL || state == NULL || length < fixed + 4U || data[0] != 'N' || data[1] != 'O' || data[2] != 1U ||
        nivaloCatalogRecordCrc(data, length) != nivaloCrc32(data, length - 4U))
    {
        return false;
    }
    // Only beside the record it was written with: a full one of the same identity, revision and CRC.
    char owner[37] = {0};
    memcpy(owner, data + 3U, 36U);
    uint32_t revision = 0U;
    uint32_t crc = 0U;
    for (int i = 0; i < 4; i++)
    {
        revision |= (uint32_t)data[3U + 36U + i] << (8 * i);
        crc |= (uint32_t)data[3U + 36U + 4U + i] << (8 * i);
    }
    const size_t count = data[fixed - 1U];
    if (!nivaloIsUuid(owner) || strcmp(owner, state->owner) != 0 || revision != state->revision || crc != recordCrc ||
        state->retiredCount != NivaloCatalogRecordRetired || count == 0U ||
        count > NivaloCatalogMaxRetired - NivaloCatalogRecordRetired)
    {
        return false;
    }
    // Every name is checked before *state changes, then they go in front, into the state itself: one name at a time on
    // the stack of the task that reads the catalog.
    const size_t end = length - 4U;
    size_t position = fixed;
    char name[65];
    for (size_t i = 0U; i < count; i++)
    {
        if (end - position < 2U)
        {
            return false;
        }
        const uint8_t kind = data[position++];
        const size_t nameLength = data[position++];
        if (kind > NIVALO_KIND_FUNCTION || nameLength == 0U || nameLength > 64U || end - position < nameLength)
        {
            return false;
        }
        memcpy(name, data + position, nameLength);
        name[nameLength] = '\0';
        position += nameLength;
        if (!nivaloIsName(name))
        {
            return false;
        }
    }
    if (position != end)
    {
        return false;
    }
    memmove(static_cast<void *>(state->retired + count), state->retired, state->retiredCount * sizeof(state->retired[0]));
    position = fixed;
    for (size_t i = 0U; i < count; i++)
    {
        NivaloCatalogName &entry = state->retired[i];
        memset(static_cast<void *>(&entry), 0, sizeof(entry));
        entry.kind = data[position++];
        const size_t nameLength = data[position++];
        memcpy(entry.name, data + position, nameLength);
        position += nameLength;
    }
    state->retiredCount = (uint8_t)(state->retiredCount + count);
    return true;
}

size_t nivaloEncodeCatalogSettings(const NivaloCatalogSettings &settings, uint8_t *output, size_t capacity)
{
    if (output == NULL || !nivaloIsUuid(settings.owner) || settings.liveCount > NivaloCatalogMaxSettings ||
        settings.retiredCount > NivaloCatalogMaxRetiredSettings)
    {
        return 0U;
    }
    size_t length = 0U;
    bool failed = false;
    auto put = [&](uint8_t value) {
        if (length >= capacity)
        {
            failed = true;
            return;
        }
        output[length++] = value;
    };
    auto putNames = [&](const NivaloCatalogSettingName *names, uint8_t count) {
        put(count);
        for (size_t i = 0U; i < count; i++)
        {
            const size_t nameLength = strnlen(names[i].name, 24U);
            put((uint8_t)nameLength);
            for (size_t c = 0U; c < nameLength; c++)
            {
                put((uint8_t)names[i].name[c]);
            }
        }
    };
    put('N');
    put('S');
    put(1U);
    for (size_t i = 0U; i < 36U; i++)
    {
        put((uint8_t)settings.owner[i]);
    }
    putNames(settings.live, settings.liveCount);
    putNames(settings.retired, settings.retiredCount);
    const uint32_t crc = nivaloCrc32(output, failed ? 0U : length);
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(crc >> (8 * i)));
    }
    return failed ? 0U : length;
}

bool nivaloDecodeCatalogSettings(const uint8_t *data, size_t length, NivaloCatalogSettings *settings)
{
    if (data == NULL || settings == NULL || length < 3U + 36U + 2U + 4U || data[0] != 'N' || data[1] != 'S' ||
        data[2] != 1U)
    {
        return false;
    }
    const uint32_t stored = (uint32_t)data[length - 4U] | ((uint32_t)data[length - 3U] << 8U) |
                            ((uint32_t)data[length - 2U] << 16U) | ((uint32_t)data[length - 1U] << 24U);
    if (stored != nivaloCrc32(data, length - 4U))
    {
        return false;
    }
    NivaloCatalogSettings &decoded = *settings;
    memset(static_cast<void *>(&decoded), 0, sizeof(decoded));
    memcpy(decoded.owner, data + 3U, 36U);
    const size_t end = length - 4U;
    size_t position = 3U + 36U;
    auto readNames = [&](NivaloCatalogSettingName *names, uint8_t *count, size_t maximum) -> bool {
        if (position >= end)
        {
            return false;
        }
        *count = data[position++];
        if (*count > maximum)
        {
            return false;
        }
        for (size_t i = 0U; i < *count; i++)
        {
            const size_t nameLength = position < end ? data[position++] : 0U;
            if (nameLength == 0U || nameLength > 24U || end - position < nameLength)
            {
                return false;
            }
            memcpy(names[i].name, data + position, nameLength);
            names[i].name[nameLength] = '\0';
            position += nameLength;
            if (!nivaloIsSettingName(names[i].name))
            {
                return false;
            }
        }
        return true;
    };
    return nivaloIsUuid(decoded.owner) && readNames(decoded.live, &decoded.liveCount, NivaloCatalogMaxSettings) &&
           readNames(decoded.retired, &decoded.retiredCount, NivaloCatalogMaxRetiredSettings) && position == end;
}

bool nivaloRefreshCatalog(const NivaloCatalogSource &source, const NivaloCatalogState &state,
                          size_t maxPayloadBytes, NivaloCatalogSink &sink, const NivaloCatalogSettings *settings)
{
    const size_t count = source.capabilityCount();
    if (count > NivaloCatalogMaxLive + NivaloCatalogMaxSettings || state.revision == 0U || maxPayloadBytes < 64U)
    {
        return false;
    }
    char *packet = new (std::nothrow) char[maxPayloadBytes + 1U];
    char *opBuffers = new (std::nothrow) char[OpCapacity * 2U];
    if (packet == NULL || opBuffers == NULL)
    {
        delete[] packet;
        delete[] opBuffers;
        return false;
    }
    Packer packer(packet, maxPayloadBytes + 1U, state.revision, sink);
    // Every retired name, of either record, and whether a rename has sent it.
    struct Retired
    {
        uint8_t kind;
        const char *name;
        bool used;
    } retired[NivaloCatalogMaxRetired + NivaloCatalogMaxRetiredSettings];
    size_t retiredCount = 0U;
    for (size_t r = 0U; r < state.retiredCount; r++)
    {
        retired[retiredCount++] = Retired{state.retired[r].kind, state.retired[r].name, false};
    }
    for (size_t r = 0U; settings != NULL && r < settings->retiredCount; r++)
    {
        retired[retiredCount++] = Retired{(uint8_t)NIVALO_KIND_SETTING, settings->retired[r].name, false};
    }
    bool ok = true;
    char *ops[2] = {opBuffers, opBuffers + OpCapacity};
    size_t lengths[2] = {0U, 0U};
    for (size_t i = 0U; ok && i < count; i++)
    {
        // A live entry and the tombstone of its case twin form a case-only rename: one packet, the
        // upsert first.
        size_t groupSize = 1U;
        const uint8_t kind = (uint8_t)source.capabilityKind(i);
        ok = writeUpsert(source, i, ops[0], OpCapacity, &lengths[0]);
        for (size_t r = 0U; ok && groupSize == 1U && r < retiredCount; r++)
        {
            if (!retired[r].used && retired[r].kind == kind && nivaloAsciiCaseEqual(retired[r].name, source.capabilityName(i)))
            {
                ok = writeRemove(kind, retired[r].name, ops[1], OpCapacity, &lengths[1]);
                retired[r].used = true;
                groupSize = 2U;
            }
        }
        ok = ok && packer.group(ops, lengths, groupSize);
    }
    // The other removes, by kind name, then name: one order, whichever record a name is kept in.
    for (size_t i = 1U; i < retiredCount; i++)
    {
        for (size_t j = i; j > 0U; j--)
        {
            const int byKind = strcmp(kindName(retired[j - 1U].kind), kindName(retired[j].kind));
            if (byKind < 0 || (byKind == 0 && strcmp(retired[j - 1U].name, retired[j].name) <= 0))
            {
                break;
            }
            const Retired swap = retired[j - 1U];
            retired[j - 1U] = retired[j];
            retired[j] = swap;
        }
    }
    for (size_t r = 0U; ok && r < retiredCount; r++)
    {
        if (retired[r].used)
        {
            continue;
        }
        ops[0] = opBuffers;
        ok = writeRemove(retired[r].kind, retired[r].name, ops[0], OpCapacity, &lengths[0]) &&
             packer.group(ops, lengths, 1U);
    }
    ok = ok && packer.flush();
    delete[] packet;
    delete[] opBuffers;
    return ok;
}
