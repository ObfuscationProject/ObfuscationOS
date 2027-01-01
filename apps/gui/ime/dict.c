/* The pinyin dictionary (dict.h). */
#include "dict.h"

#include <string.h>

#define HEADER 88u
#define NAME 6u

static uint32_t u32(const uint8_t* at)
{
    return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static uint16_t u16(const uint8_t* at)
{
    return (uint16_t)(at[0] | at[1] << 8);
}

static uint32_t pair(const ime_dict* dict, int length, uint32_t index, int position)
{
    const uint8_t* at = dict->groups[length].records + (size_t)index * (size_t)(3 * length + 1) + 3 * position;
    return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16;
}

unsigned ime_dict_syllable_at(const ime_dict* dict, int length, uint32_t index, int position)
{
    return pair(dict, length, index, position) >> 13;
}

uint16_t ime_dict_code_at(const ime_dict* dict, int length, uint32_t index, int position)
{
    return u16(dict->codes + 2 * (size_t)(pair(dict, length, index, position) & 0x1fffu));
}

unsigned ime_dict_cost(const ime_dict* dict, int length, uint32_t index)
{
    return dict->groups[length].records[(size_t)index * (size_t)(3 * length + 1) + 3 * (size_t)length];
}

/* The order of records: by syllables; within the same ones by cost. */
static int ordered(const ime_dict* dict, int length, uint32_t index)
{
    for (int position = 0; position < length; ++position)
    {
        unsigned a = ime_dict_syllable_at(dict, length, index - 1, position);
        unsigned b = ime_dict_syllable_at(dict, length, index, position);
        if (a != b)
        {
            return a < b;
        }
    }
    return ime_dict_cost(dict, length, index - 1) <= ime_dict_cost(dict, length, index);
}

int ime_dict_open(ime_dict* dict, const void* data, size_t size)
{
    const uint8_t* bytes = data;
    memset(dict, 0, sizeof(*dict));
    if (size < HEADER || size > UINT32_MAX || (memcmp(bytes, "OKPY0001", 8) && memcmp(bytes, "OKPY0002", 8))
        || u32(bytes + 8) != size)
    {
        return -1;
    }
    uint32_t checksum = 0x811c9dc5u;
    for (size_t at = 16; at < size; ++at)
    {
        checksum = (checksum ^ bytes[at]) * 0x01000193u;
    }
    if (checksum != u32(bytes + 12))
    {
        return -1;
    }
    dict->data = bytes;
    dict->syllables = u32(bytes + 16);
    dict->characters = u32(bytes + 20);
    if (!dict->syllables || dict->syllables > IME_SYLLABLES || !dict->characters || dict->characters > 8192
        || HEADER + NAME * (size_t)dict->syllables + 2 * (size_t)dict->characters > size)
    {
        return -1;
    }
    dict->names = bytes + HEADER;
    dict->codes = dict->names + NAME * (size_t)dict->syllables;
    for (uint32_t index = 1; index < dict->syllables; ++index)
    {
        if (memcmp(dict->names + NAME * (index - 1), dict->names + NAME * index, NAME) >= 0)
        {
            return -1;
        }
    }
    for (uint32_t index = 0; index < dict->characters; ++index)
    {
        if (u16(dict->codes + 2 * index) < 0x3400u
            || (index && u16(dict->codes + 2 * index - 2) >= u16(dict->codes + 2 * index)))
        {
            return -1;
        }
    }
    size_t next = (size_t)(dict->codes - bytes) + 2 * dict->characters;
    for (int length = 1; length <= IME_WORD; ++length)
    {
        uint32_t count = u32(bytes + 24 + 8 * (length - 1)), offset = u32(bytes + 28 + 8 * (length - 1));
        if (offset != next || offset > size || count > (size - offset) / (size_t)(3 * length + 1))
        {
            return -1;
        }
        next += count * (size_t)(3 * length + 1);
        dict->groups[length].count = count;
        dict->groups[length].records = bytes + offset;
        for (uint32_t index = 0; index < count; ++index)
        {
            for (int position = 0; position < length; ++position)
            {
                uint32_t value = pair(dict, length, index, position);
                if (value >> 13 >= dict->syllables || (value & 0x1fffu) >= dict->characters)
                {
                    return -1;
                }
            }
            if (index && !ordered(dict, length, index))
            {
                return -1;
            }
        }
    }
    if (bytes[7] == '2')
    {
        for (int length = 1; length <= IME_WORD; ++length)
        {
            uint32_t count = dict->groups[length].count;
            if (count > size - next)
            {
                return -1;
            }
            dict->tags[length] = bytes + next;
            for (uint32_t i = 0; i < count; ++i)
            {
                if (bytes[next++] >= IME_CLASSES)
                {
                    return -1;
                }
            }
        }
        if (size - next != IME_CLASSES * IME_CLASSES)
        {
            return -1;
        }
        dict->matrix = bytes + next;
        next += IME_CLASSES * IME_CLASSES;
    }
    return next == size ? 0 : -1;
}

/* Letters against a stored name: <0, 0 (the name starts with them), >0. */
static int compare(const ime_dict* dict, uint32_t index, const char* letters, size_t length)
{
    return strncmp((const char*)dict->names + NAME * index, letters, length);
}

int ime_dict_prefix(const ime_dict* dict, const char* letters, size_t length, uint16_t* low, uint16_t* high)
{
    if (!length || length > IME_SYLLABLE)
    {
        return 0;
    }
    uint32_t from = 0, to = dict->syllables;
    while (from < to)
    {
        uint32_t middle = (from + to) / 2;
        if (compare(dict, middle, letters, length) < 0)
        {
            from = middle + 1;
        }
        else
        {
            to = middle;
        }
    }
    uint32_t end = from;
    while (end < dict->syllables && compare(dict, end, letters, length) == 0)
    {
        ++end;
    }
    *low = (uint16_t)from;
    *high = (uint16_t)end;
    return end > from;
}

int ime_dict_match(const ime_dict* dict, const char* letters, size_t length, uint16_t* low, uint16_t* high)
{
    if (length == 3 && (letters[0] == 'l' || letters[0] == 'n') && letters[1] == 'u' && letters[2] == 'e')
    {
        letters = letters[0] == 'l' ? "lve" : "nve";
    }
    if (!ime_dict_prefix(dict, letters, length, low, high))
    {
        return 0;
    }
    /* The shortest of them sorts first. */
    return length == IME_SYLLABLE || dict->names[NAME * *low + length] == 0 ? IME_EXACT : IME_PREFIX;
}

int ime_dict_syllable(const ime_dict* dict, const char* letters, size_t length)
{
    uint16_t low, high;
    return ime_dict_match(dict, letters, length, &low, &high) == IME_EXACT ? low : -1;
}

size_t ime_dict_name(const ime_dict* dict, unsigned syllable, char out[IME_SYLLABLE + 1])
{
    memcpy(out, dict->names + NAME * syllable, NAME);
    out[NAME] = 0;
    return strlen(out);
}

int ime_dict_has(const ime_dict* dict, uint16_t code)
{
    uint32_t from = 0, to = dict->characters;
    while (from < to)
    {
        uint32_t middle = (from + to) / 2;
        if (u16(dict->codes + 2 * middle) < code)
        {
            from = middle + 1;
        }
        else
        {
            to = middle;
        }
    }
    return from < dict->characters && u16(dict->codes + 2 * from) == code;
}

uint32_t ime_dict_lower(const ime_dict* dict, int length, uint32_t low, uint32_t high, int position, unsigned syllable)
{
    while (low < high)
    {
        uint32_t middle = low + (high - low) / 2;
        if (ime_dict_syllable_at(dict, length, middle, position) < syllable)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return low;
}
