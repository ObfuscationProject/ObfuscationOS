#pragma once
#include "../../apps/setupd/media.h"

/* The boot probe and setupd normalize native LBAs to 512-byte sectors here. */
struct table_reader
{
    void* context;
    int (*read)(void*, uint64_t, uint8_t*);
    struct setup_extent* parts;
    uint64_t capacity;
    uint32_t scale, count, partitioned;
    uint8_t header[92];
    uint8_t* entries;
    uint8_t* readonly;
};

static const uint8_t linux_partition[16] =
    {0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4};

static inline uint32_t disk_le16(const uint8_t* p)
{
    return p[0] | (uint32_t)p[1] << 8;
}

static inline uint32_t disk_le32(const uint8_t* p)
{
    return disk_le16(p) | disk_le16(p + 2) << 16;
}

static inline uint64_t disk_le64(const uint8_t* p)
{
    return disk_le32(p) | (uint64_t)disk_le32(p + 4) << 32;
}

static inline uint32_t gpt_crc(uint32_t value, const uint8_t* bytes, uint32_t length)
{
    while (length--)
    {
        value ^= *bytes++;
        for (unsigned i = 0; i < 8; ++i)
        {
            value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0);
        }
    }
    return value;
}

static inline int table_append(struct table_reader* t, uint64_t start, uint64_t length, uint32_t number, uint32_t data)
{
    if (!start || !length || start >= t->capacity || length > t->capacity - start || t->count == SETUP_PARTS)
    {
        return 0;
    }
    start *= t->scale;
    length *= t->scale;
    for (uint32_t i = 0; i < t->count; ++i)
    {
        const struct setup_extent* e = &t->parts[i];
        if (start < e->first + e->sectors && e->first < start + length)
        {
            return 0;
        }
    }
    struct setup_extent part = {start, length, number, data};
    t->parts[t->count++] = part;
    return 1;
}

/* An unreadable sector must never be treated as unallocated space. */
static inline int table_gpt(struct table_reader* t, int backup)
{
    uint8_t buffer[512];
    uint64_t location = backup ? t->capacity - 1 : 1;
    if (t->capacity < 6 || !t->read(t->context, location * t->scale, buffer))
    {
        return -1;
    }
    uint32_t checksum = disk_le32(buffer + 16);
    __builtin_memcpy(t->header, buffer, 92);
    __builtin_memset(buffer + 16, 0, 4);
    uint64_t first = disk_le64(buffer + 40), last = disk_le64(buffer + 48), table = disk_le64(buffer + 72);
    uint32_t total = disk_le32(buffer + 80), expected = disk_le32(buffer + 88);
    uint32_t blocks = (total + 4 * t->scale - 1) / (4 * t->scale);
    if (__builtin_memcmp(buffer, "EFI PART", 8) || disk_le32(buffer + 8) != 0x10000 || disk_le32(buffer + 12) != 92
        || ~gpt_crc(~0u, buffer, 92) != checksum || disk_le64(buffer + 24) != location
        || disk_le64(buffer + 32) != (backup ? 1 : t->capacity - 1) || first > last || last >= t->capacity - 1 || !total
        || total > SETUP_PARTS || disk_le32(buffer + 84) != 128 || first < 2 + blocks || t->capacity - 2 - last < blocks
        || (backup ? table <= last || table > location - blocks : table < 2 || table > first - blocks))
    {
        return 0;
    }
    static const uint8_t empty[16] = {0};
    uint32_t sum = ~0u;
    for (uint32_t i = 0; i < total; ++i)
    {
        if (!(i % 4) && !t->read(t->context, table * t->scale + i / 4, buffer))
        {
            return -1;
        }
        const uint8_t* e = buffer + (i % 4) * 128;
        sum = gpt_crc(sum, e, 128);
        if (t->entries)
        {
            __builtin_memcpy(t->entries + i * 128, e, 128);
        }
        if (!__builtin_memcmp(e, empty, 16))
        {
            continue;
        }
        uint64_t start = disk_le64(e + 32), end = disk_le64(e + 40);
        if (start < first || end > last || start > end
            || !table_append(
                t,
                start,
                end - start + 1,
                i + 1,
                !__builtin_memcmp(e, linux_partition, 16) && !(disk_le64(e + 48) & ((uint64_t)1 << 60))
            ))
        {
            return 0;
        }
        if (t->readonly)
        {
            t->readonly[t->count - 1] = (disk_le64(e + 48) >> 60) & 1;
        }
    }
    return ~sum == expected;
}

/*
 * A volume without a table: Windows formats sticks like this, and its boot code
 * covers the place where the entries would be.
 */
static inline int table_volume(struct table_reader* t, const uint8_t* boot)
{
    uint64_t sectors = t->capacity * t->scale, used = 0;
    if (!__builtin_memcmp(
            boot,
            "\xeb\x76\x90"
            "EXFAT   ",
            11
        ))
    {
        for (unsigned i = 11; i < 64; ++i)
        {
            if (boot[i])
            {
                return 0;
            }
        }
        unsigned shift = boot[108];
        used = disk_le64(boot + 72);
        if (shift < 9 || shift > 12 || used > sectors >> (shift - 9))
        {
            return 0;
        }
    }
    else if ((boot[0] == 0xeb || boot[0] == 0xe9) && !__builtin_memcmp(boot + 82, "FAT32   ", 8))
    {
        uint32_t bytes = disk_le16(boot + 11), cluster = boot[13];
        used = disk_le32(boot + 32);
        if (bytes < 512 || bytes > 4096 || (bytes & (bytes - 1)) || !cluster || (cluster & (cluster - 1))
            || !disk_le16(boot + 14) || !boot[16] || boot[16] > 2 || disk_le16(boot + 17) || disk_le16(boot + 19)
            || (boot[21] != 0xf0 && boot[21] < 0xf8) || disk_le16(boot + 22) || !disk_le32(boot + 36)
            || used > sectors / (bytes / 512))
        {
            return 0;
        }
    }
    if (!used)
    {
        return 0;
    }
    t->count = t->partitioned = 0;
    return 1;
}

static inline int table_read(struct table_reader* t, const uint8_t* boot)
{
    t->count = 0;
    t->partitioned = 0;
    __builtin_memset(t->header, 0, sizeof(t->header));
    if (boot[510] != 0x55 || boot[511] != 0xaa)
    {
        return 1;
    }
    for (uint32_t i = 0; i < 4; ++i)
    {
        const uint8_t* entry = boot + 446 + 16 * i;
        uint8_t type = entry[4];
        if (!type)
        {
            continue;
        }
        t->partitioned = 1;
        if (type == 0xee)
        {
            if (i || boot[466] || boot[482] || boot[498])
            {
                return table_volume(t, boot);
            }
            int result = table_gpt(t, 0);
            if (result)
            {
                return result;
            }
            t->count = 0;
            return table_gpt(t, 1);
        }
        if ((entry[0] && entry[0] != 0x80)
            || !table_append(t, disk_le32(entry + 8), disk_le32(entry + 12), i + 1, type == 0x83))
        {
            return table_volume(t, boot);
        }
    }
    return 1;
}
