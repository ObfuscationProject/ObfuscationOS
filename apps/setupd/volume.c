#include "layout.h"

#include <unistd.h>

#include <netproto/netproto.h>
#include <string.h>

/* mkext4's single-group desktop supplies the UUID and all file and directory
 * metadata. Move only the maps, inode table and journal to make room for the
 * durable driver's eight descriptor blocks. File extents stay in place. */
enum
{
    GROUP_BLOCKS = 32768,
    GROUP_LIMIT = 1024,
    DESCRIPTOR = 32,
    INODE = 256,
    OLD_TABLE = 4,
    JOURNAL_INODE = 7 * INODE,
    OLD_LOG = 1024
};

static struct
{
    uint8_t first[SETUP_BLOCK], descriptors[GROUP_LIMIT * DESCRIPTOR];
    uint8_t bitmap[SETUP_BLOCK], last_map[SETUP_BLOCK], inodes[SETUP_BLOCK], journal[SETUP_BLOCK];
    uint16_t source[SETUP_BLOCKS];
    uint8_t digest[32];
    uint32_t seed, blocks, groups, span, tables, log, old_log, new_log, directory, data;
} volume;

static uint8_t buffer[SETUP_BLOCK], actual[SETUP_BLOCK];

static uint32_t crc32c(uint32_t value, const uint8_t* data, unsigned n)
{
    while (n--)
    {
        value ^= *data++;
        for (unsigned bit = 0; bit < 8; bit++)
        {
            value = (value >> 1) ^ ((value & 1) ? 0x82f63b78u : 0);
        }
    }
    return value;
}

static int source_block(int image, unsigned number, uint8_t* data)
{
    unsigned physical = volume.source[number];
    if (!physical)
    {
        memset(data, 0, SETUP_BLOCK);
        return 1;
    }
    return setup_read(image, data, SETUP_BLOCK, physical * SETUP_BLOCK);
}

static int seed_image(int image, setup_progress progress)
{
    struct np_sha256 sha;
    np_sha256_init(&sha);
    if (!setup_read(image, buffer, SETUP_BLOCK, 0))
    {
        return 0;
    }
    memcpy(volume.digest, buffer, 32);
    unsigned cursor = 1;
    for (unsigned i = 0; i < SETUP_BLOCKS; ++i)
    {
        volume.source[i] = buffer[32 + i / 8] & (1u << (i % 8)) ? cursor++ : 0;
    }
    unsigned last = 101;
    for (unsigned i = 0; i < SETUP_BLOCKS; ++i)
    {
        unsigned percent = i * 100 / SETUP_BLOCKS;
        if (percent != last)
        {
            progress(CHECKING, last = percent);
        }
        if (!source_block(image, i, buffer))
        {
            return 0;
        }
        // Derive the layout from the exact bytes covered by this hash.
        if (i == 0)
        {
            memcpy(volume.first, buffer, SETUP_BLOCK);
        }
        if (i == 1)
        {
            memcpy(volume.descriptors, buffer, DESCRIPTOR);
        }
        if (i == 2)
        {
            memcpy(volume.bitmap, buffer, SETUP_BLOCK);
        }
        if (i == OLD_TABLE)
        {
            memcpy(volume.inodes, buffer, SETUP_BLOCK);
            volume.old_log = disk_le32(buffer + JOURNAL_INODE + 60);
        }
        if (i > OLD_TABLE && i == volume.old_log)
        {
            memcpy(volume.journal, buffer, SETUP_BLOCK);
        }
        np_sha256_update(&sha, buffer, SETUP_BLOCK);
    }
    np_sha256_final(&sha, buffer);
    return !memcmp(buffer, volume.digest, 32);
}

static int has_backup(unsigned group)
{
    if (group <= 1)
    {
        return 1;
    }
    for (unsigned base = 3; base <= 7; base += 2)
    {
        unsigned n = group;
        while (!(n % base))
        {
            n /= base;
        }
        if (n == 1)
        {
            return 1;
        }
    }
    return 0;
}

static void set_bits(uint8_t* map, unsigned from, unsigned end, int used)
{
    for (unsigned i = from; i < end; i++)
    {
        if (used)
        {
            map[i / 8] |= 1u << (i % 8);
        }
        else
        {
            map[i / 8] &= ~(1u << (i % 8));
        }
    }
}

static int allocated(unsigned i)
{
    return volume.bitmap[i / 8] & (1u << (i % 8));
}

static void journal_inode(uint8_t* super)
{
    uint8_t* inode = volume.inodes + JOURNAL_INODE;
    store32(inode + 4, volume.log * SETUP_BLOCK);
    store32(inode + 28, volume.log * 8);
    store16(inode + 56, volume.log);
    store32(inode + 60, volume.new_log);
    store16(inode + 124, 0);
    store16(inode + 130, 0);
    uint8_t number[4] = {8};
    uint32_t crc = crc32c(volume.seed, number, 4);
    crc = crc32c(crc, inode + 100, 4);
    crc = crc32c(crc, inode, INODE);
    store16(inode + 124, crc);
    store16(inode + 130, crc >> 16);
    memcpy(super + 268, inode + 40, 60);
    store32(super + 332, volume.log * SETUP_BLOCK);
    // JBD2 fields are big endian. The seed has an empty, featureless log.
    volume.journal[16] = 0;
    volume.journal[17] = 0;
    volume.journal[18] = volume.log >> 8;
    volume.journal[19] = volume.log;
}

static void super_checksum(uint8_t* super)
{
    store32(super + 1020, crc32c(~0u, super, 1020));
}

static void group_layout(uint8_t* super)
{
    unsigned inodes = disk_le32(super + 40);
    unsigned free_blocks = 0;
    for (unsigned g = 0; g < volume.groups; ++g)
    {
        uint8_t* d = volume.descriptors + g * DESCRIPTOR;
        unsigned start = g * volume.span;
        unsigned length = g + 1 == volume.groups ? volume.blocks - start : volume.span;
        unsigned prefix = has_backup(g) ? 1 + volume.directory : 0;
        unsigned maps = g ? start + prefix : SETUP_BLOCKS;
        store32(d, maps);
        store32(d + 4, maps + 1);
        store32(d + 8, maps + 2);
        if (!g)
        {
            store16(d + 12, length - prefix - 2 - volume.tables - volume.log - volume.data);
            store16(d + 24, crc32c(volume.seed, volume.bitmap, volume.span / 8));
        }
        else
        {
            unsigned reserved = prefix + 2 + volume.tables;
            store16(d + 12, length - reserved);
            store16(d + 14, inodes);
            store16(d + 28, inodes);
            // Unused groups are lazily initialized by the durable writer.
            // The last block bitmap must describe the end of the device.
            store16(d + 18, g + 1 == volume.groups ? 1 : 3);
            if (g + 1 == volume.groups)
            {
                set_bits(volume.last_map, 0, reserved, 1);
                set_bits(volume.last_map, length, GROUP_BLOCKS, 1);
                store16(d + 24, crc32c(volume.seed, volume.last_map, volume.span / 8));
            }
        }
        free_blocks += disk_le16(d + 12);
        store16(d + 30, 0);
        uint8_t number[4];
        store32(number, g);
        uint32_t crc = crc32c(volume.seed, number, 4);
        store16(d + 30, crc32c(crc, d, DESCRIPTOR));
    }
    store32(super, volume.groups * inodes);
    store32(super + 4, volume.blocks);
    store32(super + 12, free_blocks);
    store32(super + 16, disk_le32(super + 16) + (volume.groups - 1) * inodes);
    store32(super + 32, volume.span);
    store32(super + 36, volume.span);
    super_checksum(super);
}

int setup_prepare(int image, uint64_t sectors, setup_progress progress)
{
    memset(&volume, 0, sizeof(volume));
    if (sectors < SETUP_MIN_SECTORS || !seed_image(image, progress))
    {
        return BAD_IMAGE;
    }
    uint8_t* s = volume.first + 1024;
    uint8_t* d = volume.descriptors;
    uint8_t* inode = volume.inodes + JOURNAL_INODE;
    uint32_t inodes = disk_le32(s + 40);
    if (memcmp(volume.first, SETUP_SYSTEM, sizeof(SETUP_SYSTEM)) || disk_le16(s + 56) != 0xef53
        || disk_le32(s + 4) != SETUP_BLOCKS || disk_le32(s + 24) != 2 || disk_le32(s + 32) != GROUP_BLOCKS
        || disk_le16(s + 88) != INODE || !inodes || inodes > GROUP_BLOCKS || inodes % 16 || disk_le32(s) != inodes
        || disk_le32(s + 92) != 0x24 || disk_le32(s + 96) != 0x42 || disk_le32(s + 100) != 0x403
        || disk_le32(s + 224) != 8 || disk_le32(d) != 2 || disk_le32(d + 4) != 3 || disk_le32(d + 8) != OLD_TABLE
        || disk_le32(inode + 40) != 0x0001f30a || disk_le16(inode + 46) || disk_le32(inode + 52)
        || disk_le32(inode + 56) != OLD_LOG || disk_le16(inode + 128) < 4)
    {
        return BAD_IMAGE;
    }
    volume.tables = inodes / 16;
    if (volume.old_log < OLD_TABLE + volume.tables || volume.old_log > SETUP_BLOCKS - OLD_LOG
        || memcmp(volume.journal, "\xc0\x3b\x39\x98\0\0\0\4", 8) || disk_le32(volume.journal + 28)
        || disk_le32(volume.journal + 36) || disk_le32(volume.journal + 40) || disk_le32(volume.journal + 44))
    {
        return BAD_IMAGE;
    }
    volume.seed = crc32c(~0u, s + 104, 16);
    volume.blocks = (sectors > SETUP_MAX_SECTORS ? SETUP_MAX_SECTORS : sectors) / 8;
    volume.groups = (volume.blocks + GROUP_BLOCKS - 1) / GROUP_BLOCKS;
    volume.directory = (volume.groups + 127) / 128;
    volume.span = GROUP_BLOCKS;
    unsigned tail = volume.blocks - (volume.groups - 1) * GROUP_BLOCKS;
    unsigned minimum = volume.tables + volume.directory + 4;
    if (tail < minimum)
    {
        // Share a short final group across the preceding groups.
        unsigned delta = (minimum - tail + volume.groups - 2) / (volume.groups - 1);
        volume.span -= (delta + 7) & ~7u;
    }
    volume.log = volume.blocks >= 2097152  ? 8192
                 : volume.blocks >= 524288 ? 4096
                 : volume.blocks >= 131072 ? 2048
                                           : OLD_LOG;
    volume.new_log = SETUP_BLOCKS + 2 + volume.tables;
    if (volume.new_log + volume.log > volume.span)
    {
        return BAD_IMAGE;
    }
    set_bits(volume.bitmap, 0, OLD_TABLE + volume.tables, 0);
    set_bits(volume.bitmap, volume.old_log, volume.old_log + OLD_LOG, 0);
    for (unsigned i = 0; i < SETUP_BLOCKS; ++i)
    {
        volume.data += !!allocated(i);
    }
    set_bits(volume.bitmap, 0, 1 + volume.directory, 1);
    set_bits(volume.bitmap, SETUP_BLOCKS, volume.new_log + volume.log, 1);
    set_bits(volume.bitmap, volume.new_log + volume.log, volume.span, 0);
    journal_inode(s);
    group_layout(s);
    memset(volume.first, 0, 512);
    memcpy(volume.first, SETUP_PENDING, sizeof(SETUP_PENDING));
    return 0;
}

struct transfer
{
    int target;
    uint64_t base;
    unsigned stage, done, total, last;
    setup_progress progress;
};

static int transfer(struct transfer* t, unsigned number, const uint8_t* bytes)
{
    uint64_t offset = t->base + (uint64_t)number * SETUP_BLOCK;
    unsigned percent = t->done++ * 100 / t->total;
    if (percent != t->last)
    {
        t->progress(t->stage, t->last = percent);
    }
    if (t->stage == WRITING)
    {
        return pwrite(t->target, bytes, SETUP_BLOCK, (off_t)offset) == SETUP_BLOCK ? 0 : WRITE_FAILED;
    }
    if (!setup_read(t->target, actual, SETUP_BLOCK, offset))
    {
        return READ_FAILED;
    }
    return memcmp(actual, bytes, SETUP_BLOCK) ? VERIFY_FAILED : 0;
}

static int stream(int image, struct transfer* t)
{
    t->last = 101;
    t->done = 0;
    t->total = volume.data + 2 + volume.tables + volume.log + (volume.groups > 1);
    for (unsigned g = 0; g < volume.groups; g++)
    {
        if (has_backup(g))
        {
            t->total += 1 + volume.directory;
        }
    }
    for (unsigned g = 0; g < volume.groups; g++)
    {
        if (!has_backup(g))
        {
            continue;
        }
        unsigned start = g * volume.span;
        if (g)
        {
            memset(buffer, 0, SETUP_BLOCK);
            memcpy(buffer, volume.first + 1024, 1024);
            store16(buffer + 58, 0);
            store16(buffer + 90, g);
            super_checksum(buffer);
        }
        int error = transfer(t, start, g ? buffer : volume.first);
        if (error)
        {
            return error;
        }
        for (unsigned i = 0; i < volume.directory; i++)
        {
            error = transfer(t, start + 1 + i, volume.descriptors + i * SETUP_BLOCK);
            if (error)
            {
                return error;
            }
        }
    }
    if (volume.groups > 1)
    {
        int error = transfer(t, disk_le32(volume.descriptors + (volume.groups - 1) * DESCRIPTOR), volume.last_map);
        if (error)
        {
            return error;
        }
    }
    int error = transfer(t, SETUP_BLOCKS, volume.bitmap);
    if (error)
    {
        return error;
    }
    struct np_sha256 sha;
    np_sha256_init(&sha);
    for (unsigned i = 0; i < SETUP_BLOCKS; i++)
    {
        if (!source_block(image, i, buffer))
        {
            return BAD_IMAGE;
        }
        if (t->stage == VERIFYING)
        {
            np_sha256_update(&sha, buffer, SETUP_BLOCK);
        }
        if (i >= 1 + volume.directory && i >= OLD_TABLE + volume.tables && allocated(i))
        {
            error = transfer(t, i, buffer);
        }
        else if (i >= 3 && i < OLD_TABLE + volume.tables)
        {
            error = transfer(t, SETUP_BLOCKS + i - 2, i == OLD_TABLE ? volume.inodes : buffer);
        }
        if (error)
        {
            return error;
        }
    }
    if (t->stage == VERIFYING)
    {
        np_sha256_final(&sha, buffer);
        if (memcmp(buffer, volume.digest, 32))
        {
            return BAD_IMAGE;
        }
    }
    memset(buffer, 0, SETUP_BLOCK);
    for (unsigned i = 0; i < volume.log; ++i)
    {
        error = transfer(t, volume.new_log + i, i ? buffer : volume.journal);
        if (error)
        {
            return error;
        }
    }
    t->progress(t->stage, 100);
    return 0;
}

int setup_volume(
    int image,
    int target,
    uint64_t base,
    const struct setup_disk* disk,
    uint64_t order,
    setup_progress progress
)
{
    // The reserved second sector selects the newest installation on this disk.
    memcpy(volume.first + 512, SETUP_ORDER, 8);
    store64(volume.first + 520, order);
    struct transfer t = {.target = target, .base = base, .stage = WRITING, .progress = progress};
    int error = stream(image, &t);
    if (error)
    {
        return error;
    }
    if (fsync(target))
    {
        return WRITE_FAILED;
    }
    t.stage = VERIFYING;
    error = stream(image, &t);
    if (error)
    {
        return error;
    }
    memset(volume.first, 0, 512);
    memcpy(volume.first, SETUP_SYSTEM, sizeof(SETUP_SYSTEM));
    if (!setup_capacity(target, disk))
    {
        return CHANGED;
    }
    if (base)
    {
        error = setup_check_layout(target, disk);
        if (error)
        {
            return error;
        }
    }
    return setup_replace(target, volume.first, disk->logical, base);
}
