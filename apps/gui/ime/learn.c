/* The user's words (learn.h). */
#include "learn.h"

#include "gui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT_LIMIT 1000000u

int ime_learn_init(ime_learn* learn)
{
    memset(learn, 0, sizeof(*learn));
    learn->entries = calloc(IME_LEARNED, sizeof(*learn->entries));
    return learn->entries ? 0 : -1;
}

void ime_learn_free(ime_learn* learn)
{
    free(learn->entries);
    memset(learn, 0, sizeof(*learn));
}

static unsigned dictionary_cost(const ime_dict* dict, const ime_learned* entry)
{
    uint32_t low = 0, high = dict->groups[entry->length].count;
    for (int position = 0; position < entry->length; ++position)
    {
        low = ime_dict_lower(dict, entry->length, low, high, position, entry->syllables[position]);
        high = ime_dict_lower(dict, entry->length, low, high, position, entry->syllables[position] + 1u);
    }
    for (; low < high; ++low)
    {
        int position = 0;
        while (position < entry->length
               && ime_dict_code_at(dict, entry->length, low, position) == entry->codes[position])
        {
            ++position;
        }
        if (position == entry->length)
        {
            return ime_dict_cost(dict, entry->length, low);
        }
    }
    return IME_UNKNOWN_COST;
}

static ime_learned* find(ime_learn* learn, const ime_learned* key)
{
    for (int index = 0; index < learn->count; ++index)
    {
        ime_learned* entry = &learn->entries[index];
        if (entry->length == key->length && !memcmp(entry->codes, key->codes, sizeof(key->codes))
            && !memcmp(entry->syllables, key->syllables, sizeof(key->syllables)))
        {
            return entry;
        }
    }
    return NULL;
}

void ime_learn_clear(ime_learn* learn)
{
    if (learn->scratch)
    {
        learn->entries = learn->scratch;
        learn->scratch = NULL;
    }
    memset(learn->entries, 0, (size_t)learn->count * sizeof(*learn->entries));
    learn->count = 0;
    learn->clock = 0;
    learn->changed = 1;
}

void ime_learn_use(ime_learn* learn, const ime_dict* dict, const uint16_t* syllables, const uint16_t* codes, int length)
{
    if (length < 1 || length > IME_WORD)
    {
        return;
    }
    if (learn->scratch)
    {
        memcpy(learn->scratch, learn->entries, (size_t)learn->count * sizeof(*learn->entries));
        learn->entries = learn->scratch;
        learn->scratch = NULL;
    }
    ime_learned key;
    memset(&key, 0, sizeof(key));
    key.length = (uint8_t)length;
    memcpy(key.syllables, syllables, (size_t)length * sizeof(*syllables));
    memcpy(key.codes, codes, (size_t)length * sizeof(*codes));
    ime_learned* entry = find(learn, &key);
    if (!entry)
    {
        if (learn->count < IME_LEARNED)
        {
            entry = &learn->entries[learn->count++];
        }
        else
        {
            entry = &learn->entries[0];
            for (int index = 1; index < learn->count; ++index)
            {
                if (learn->entries[index].used < entry->used)
                {
                    entry = &learn->entries[index];
                }
            }
        }
        key.cost = (uint8_t)dictionary_cost(dict, &key);
        *entry = key;
    }
    if (entry->count < COUNT_LIMIT)
    {
        ++entry->count;
    }
    entry->used = ++learn->clock;
    learn->changed = 1;
}

unsigned ime_learn_cost(const ime_learned* entry)
{
    unsigned cost = entry->cost < IME_UNKNOWN_COST ? entry->cost : IME_UNKNOWN_COST;
    for (uint32_t count = entry->count; count && cost > 8; count >>= 1)
    {
        cost = cost > 32 ? cost - 24 : 8;
    }
    return cost;
}

static uint32_t crc32(const char* data, size_t size)
{
    uint32_t crc = 0xffffffffu;
    for (size_t at = 0; at < size; ++at)
    {
        crc ^= (uint8_t)data[at];
        for (int bit = 0; bit < 8; ++bit)
        {
            crc = crc >> 1 ^ (crc & 1u ? 0xedb88320u : 0);
        }
    }
    return ~crc;
}

/* The next field of a line: up to a blank or the line's end. */
static size_t field(const char** at, const char* end, const char** start)
{
    while (*at < end && **at == ' ')
    {
        ++*at;
    }
    *start = *at;
    while (*at < end && **at != ' ')
    {
        ++*at;
    }
    return (size_t)(*at - *start);
}

static int number(const char** at, const char* end, uint32_t* value)
{
    const char* start;
    size_t length = field(at, end, &start);
    uint64_t read = 0;
    for (size_t index = 0; index < length; ++index)
    {
        if (start[index] < '0' || start[index] > '9')
        {
            return -1;
        }
        read = read * 10 + (uint64_t)(start[index] - '0');
        if (read > UINT32_MAX)
        {
            return -1;
        }
    }
    *value = (uint32_t)read;
    return length ? 0 : -1;
}

/* 1 read, 0 left out (not the dictionary's any more), -1 damaged. */
static int read_entry(const ime_dict* dict, const char* at, const char* end, ime_learned* entry)
{
    memset(entry, 0, sizeof(*entry));
    if (number(&at, end, &entry->count) || number(&at, end, &entry->used) || !entry->count
        || entry->count > COUNT_LIMIT)
    {
        return -1;
    }
    int syllables = 0, known = 1;
    const char* start;
    size_t length;
    while ((length = field(&at, end, &start)) && *start >= 'a' && *start <= 'z')
    {
        if (syllables == IME_WORD || length > IME_SYLLABLE)
        {
            return -1;
        }
        int found = ime_dict_syllable(dict, start, length);
        known &= found >= 0;
        entry->syllables[syllables++] = (uint16_t)(found < 0 ? 0 : found);
    }
    for (size_t used = 0; used < length;)
    {
        uint32_t code;
        used += gui_utf8_next(start + used, length - used, &code);
        if (entry->length == IME_WORD || code > 0xffffu)
        {
            return -1;
        }
        known &= ime_dict_has(dict, (uint16_t)code);
        entry->codes[entry->length++] = (uint16_t)code;
    }
    if (!entry->length || entry->length != syllables || at != end)
    {
        return -1;
    }
    if (known)
    {
        entry->cost = (uint8_t)dictionary_cost(dict, entry);
    }
    return known;
}

int ime_learn_parse(ime_learn* learn, const ime_dict* dict, const char* data, size_t size)
{
    static const char header[] = "OKPY1 entries=";
    learn->count = 0;
    learn->clock = 0;
    learn->changed = 0;
    if (size < sizeof(header) || size > IME_LEARNED_FILE || data[size - 1] != '\n' || memchr(data, 0, size)
        || memcmp(data, header, sizeof(header) - 1))
    {
        return -1;
    }
    /* The last line is the checksum of the rest. */
    size_t body = size - 1;
    while (body && data[body - 1] != '\n')
    {
        --body;
    }
    char expected[16];
    if (size - body != 13)
    {
        return -1;
    }
    snprintf(expected, sizeof(expected), "crc=%08lx", (unsigned long)crc32(data, body));
    if (memcmp(expected, data + body, 12))
    {
        return -1;
    }
    const char *at = data + sizeof(header) - 1, *end = data + body, *line = memchr(data, '\n', body);
    uint32_t entries;
    if (!line || number(&at, line, &entries) || at != line || entries > IME_LEARNED)
    {
        return -1;
    }
    uint32_t seen = 0;
    for (at = line + 1; at < end; at = line + 1, ++seen)
    {
        line = memchr(at, '\n', (size_t)(end - at));
        ime_learned entry;
        int known = line && seen < entries ? read_entry(dict, at, line, &entry) : -1;
        if (known < 0)
        {
            learn->count = 0;
            learn->clock = 0;
            return -1;
        }
        if (known)
        {
            learn->entries[learn->count++] = entry;
            if (entry.used > learn->clock)
            {
                learn->clock = entry.used;
            }
        }
    }
    if (seen != entries || learn->clock > UINT32_MAX - (1u << 24))
    {
        learn->count = 0;
        learn->clock = 0;
        return -1;
    }
    return 0;
}

static int older(const void* a, const void* b)
{
    const ime_learned *first = a, *second = b;
    return first->used < second->used ? -1 : first->used > second->used;
}

char* ime_learn_format(ime_learn* learn, const ime_dict* dict, size_t* size)
{
    /* COUNT and USED take ten digits at most. */
    size_t capacity = 64 + (size_t)learn->count * (24 + IME_WORD * (IME_SYLLABLE + 1 + 3)), used;
    char* data = malloc(capacity);
    if (!data)
    {
        return NULL;
    }
    /* Renumbered in the order of use, so that the clock never runs out. */
    qsort(learn->entries, (size_t)learn->count, sizeof(*learn->entries), older);
    used = (size_t)snprintf(data, capacity, "OKPY1 entries=%d\n", learn->count);
    for (int index = 0; index < learn->count; ++index)
    {
        ime_learned* entry = &learn->entries[index];
        entry->used = (uint32_t)index + 1;
        used += (size_t)
            snprintf(data + used, capacity - used, "%lu %lu", (unsigned long)entry->count, (unsigned long)entry->used);
        for (int position = 0; position < entry->length; ++position)
        {
            data[used++] = ' ';
            used += ime_dict_name(dict, entry->syllables[position], data + used);
        }
        data[used++] = ' ';
        for (int position = 0; position < entry->length; ++position)
        {
            used += (size_t)gui_utf8_encode(entry->codes[position], data + used);
        }
        data[used++] = '\n';
    }
    learn->clock = (uint32_t)learn->count;
    used += (size_t)snprintf(data + used, capacity - used, "crc=%08lx\n", (unsigned long)crc32(data, used));
    learn->changed = 0;
    *size = used;
    return data;
}
