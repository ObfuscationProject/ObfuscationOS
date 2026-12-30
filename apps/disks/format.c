#include "../setupd/layout.h"
#include "service.h"

#include <errno.h>
#include <sys/random.h>
#include <unistd.h>

#include <string.h>

struct writer
{
    int fd, error;
    uint64_t base, size;
    int legacy;
    uint8_t id[32];
};

static void put(struct writer* w, uint64_t at, const void* data, size_t size)
{
    uint8_t verify[4096];
    if (w->error)
    {
        return;
    }
    if (size > sizeof(verify) || at > w->size || size > w->size - at)
    {
        w->error = DISK_RANGE;
        return;
    }
    off_t offset = (off_t)(w->base + at);
    ssize_t n = pwrite(w->fd, data, size, offset);
    if (n < 0)
    {
        w->error = disk_error(errno);
    }
    else if (n != (ssize_t)size || pread(w->fd, verify, size, offset) != n || memcmp(verify, data, size))
    {
        w->error = DISK_IO;
    }
}

static void zero(struct writer* w, uint64_t at, uint64_t bytes)
{
    static const uint8_t blank[4096];
    while (bytes && !w->error)
    {
        unsigned n = bytes > sizeof(blank) ? sizeof(blank) : (unsigned)bytes;
        put(w, at, blank, n);
        at += n;
        bytes -= n;
    }
}

static void flush(struct writer* w)
{
    if (!w->error && fsync(w->fd))
    {
        w->error = disk_error(errno);
    }
}

static void table(struct writer* w, unsigned sector)
{
    /* Basic data keeps an empty removable ext4 volume out of boot root selection. */
    static const uint8_t basic[16] =
        {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};
    static uint8_t entries[128 * 128];
    uint8_t page[4096] = {0};
    uint64_t last = w->size / sector - 1, pages = sizeof(entries) / sector;
    uint64_t first = 1048576 / sector, end = (last - pages) / first * first;
    memcpy(entries, basic, 16);
    memcpy(entries + 16, w->id + 16, 16);
    store64(entries + 32, first);
    store64(entries + 40, end - 1);
    memcpy(page, "EFI PART", 8);
    store32(page + 8, 0x10000);
    store32(page + 12, 92);
    store64(page + 40, 2 + pages);
    store64(page + 48, last - pages - 1);
    memcpy(page + 56, w->id, 16);
    store32(page + 80, 128);
    store32(page + 84, 128);
    store32(page + 88, ~gpt_crc(~0u, entries, sizeof(entries)));
    for (int backup = 1; backup >= 0; --backup)
    {
        uint64_t base = backup ? last - pages : 2;
        for (unsigned i = 0; i < sizeof(entries); i += 4096)
        {
            put(w, base * sector + i, entries + i, 4096);
        }
        store64(page + 24, backup ? last : 1);
        store64(page + 32, backup ? 1 : last);
        store64(page + 72, base);
        store32(page + 16, 0);
        store32(page + 16, ~gpt_crc(~0u, page, 92));
        put(w, (backup ? last : 1) * sector, page, sector);
        flush(w);
    }
    zero(w, first * sector, 4096);
    memset(page, 0, sizeof(page));
    page[450] = 0xee;
    page[447] = page[451] = 0xfe;
    page[448] = page[449] = page[452] = page[453] = 0xff;
    store32(page + 454, 1);
    store32(page + 458, last > UINT32_MAX ? UINT32_MAX : (uint32_t)last);
    store16(page + 510, 0xaa55);
    flush(w);
    put(w, 0, page, sector);
}

static int fat32(struct writer* w, unsigned sector, int check)
{
    uint64_t total = w->size / sector;
    if (total < 65525 || total > UINT32_MAX || w->base / sector > UINT32_MAX)
    {
        return DISK_RANGE;
    }
    unsigned cluster = 1;
    while (total / cluster > 262144 && cluster * sector < 32768)
    {
        cluster *= 2;
    }
    unsigned fat = (unsigned)(((total / cluster + 2) * 4 + sector - 1) / sector);
    unsigned heap = 32 + 2 * fat, count = (unsigned)(total - heap) / cluster;
    if (count < 65525 || count > 0xfffffed || (w->legacy && count > 262144))
    {
        return DISK_RANGE;
    }
    if (check)
    {
        return DISK_OK;
    }
    uint8_t page[4096] = {0};
    zero(w, 0, (uint64_t)(heap + cluster) * sector);
    store32(page, 0x0ffffff8);
    store32(page + 4, 0x0fffffff);
    store32(page + 8, 0x0fffffff);
    put(w, 32 * sector, page, sector);
    put(w, (uint64_t)(32 + fat) * sector, page, sector);
    memset(page, 0, sector);
    store32(page, 0x41615252);
    store32(page + 484, 0x61417272);
    store32(page + 488, count - 1);
    store32(page + 492, 3);
    store32(page + 508, 0xaa550000);
    put(w, sector, page, sector);
    put(w, 7 * sector, page, sector);
    memset(page, 0, sector);
    memcpy(
        page,
        "\xeb\x58\x90"
        "OKDISKS ",
        11
    );
    store16(page + 11, sector);
    page[13] = cluster;
    store16(page + 14, 32);
    page[16] = 2;
    page[21] = 0xf8;
    store16(page + 24, 63);
    store16(page + 26, 255);
    store32(page + 28, w->base / sector);
    store32(page + 32, total);
    store32(page + 36, fat);
    store32(page + 44, 2);
    store16(page + 48, 1);
    store16(page + 50, 6);
    page[64] = 0x80;
    page[66] = 0x29;
    memcpy(page + 67, w->id, 4);
    memcpy(page + 71, "NO NAME    FAT32   ", 19);
    store16(page + 510, 0xaa55);
    put(w, 6 * sector, page, sector);
    flush(w);
    put(w, 0, page, sector);
    return w->error;
}

static uint32_t rotate_sum(uint32_t sum, uint8_t byte)
{
    return ((sum >> 1) | (sum << 31)) + byte;
}

static void bitmap(uint8_t* page, unsigned used, unsigned total)
{
    memset(page, 0, 4096);
    for (unsigned i = 0; i < used; i++)
    {
        page[i / 8] |= 1u << (i % 8);
    }
    for (unsigned i = total; i < 32768; i++)
    {
        page[i / 8] |= 1u << (i % 8);
    }
}

static int exfat(struct writer* w, unsigned sector, int check)
{
    unsigned shift = sector == 512 ? 9 : 12;
    unsigned cluster = 4096;
    while (w->size / cluster > 262144 && cluster < (w->legacy ? 32768u : 131072u))
    {
        cluster *= 2;
    }
    uint64_t total = w->size / sector, upper = w->size / cluster;
    if (upper < 64 || upper > 0xfffffff0u || (w->legacy && upper > 262144))
    {
        return DISK_RANGE;
    }
    unsigned fat = (unsigned)(((upper + 2) * 4 + sector - 1) / sector);
    unsigned heap = (24 + fat + cluster / sector - 1) / (cluster / sector) * (cluster / sector);
    unsigned count = (unsigned)((total - heap) / (cluster / sector)), bytes = (count + 7) / 8;
    unsigned maps = (bytes + cluster - 1) / cluster, used = maps + 2;
    if (check)
    {
        return DISK_OK;
    }
    uint8_t page[4096] = {0};
    uint64_t data = (uint64_t)heap * sector;
    zero(w, 0, data + (uint64_t)used * cluster);
    /* Root at 2, allocation bitmap at 3 and compressed up-case table last. */
    for (unsigned i = 0; i < used + 2; i++)
    {
        if (i && !(i % 1024))
        {
            put(w, 24 * sector + (uint64_t)(i - 1024) * 4, page, 4096);
            memset(page, 0, 4096);
        }
        store32(page + (i % 1024) * 4, i == 0 ? 0xfffffff8u : i >= 3 && i < 2 + maps ? i + 1 : UINT32_MAX);
    }
    unsigned offset = ((used + 1) / 1024) * 4096;
    uint64_t remaining = (uint64_t)fat * sector - offset;
    put(w, 24 * sector + offset, page, remaining < 4096 ? remaining : 4096);
    for (unsigned at = 0; at < used; at += 32768)
    {
        bitmap(page, used - at > 32768 ? 32768 : used - at, 32768);
        put(w, data + cluster + at / 8, page, 4096);
    }
    memset(page, 0, sizeof(page));
    store16(page, 0xffff);
    store16(page + 2, 97);
    for (unsigned i = 0; i < 26; i++)
    {
        store16(page + 4 + 2 * i, 65 + i);
    }
    store16(page + 56, 0xffff);
    store16(page + 58, 65536 - 123);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 60; i++)
    {
        sum = rotate_sum(sum, page[i]);
    }
    put(w, data + (uint64_t)(maps + 1) * cluster, page, sector);
    memset(page, 0, sizeof(page));
    page[0] = 0x81;
    store32(page + 20, 3);
    store64(page + 24, bytes);
    page[32] = 0x82;
    store32(page + 36, sum);
    store32(page + 52, 3 + maps);
    store64(page + 56, 60);
    put(w, data, page, sector);
    uint8_t boot[4096] = {0};
    memcpy(
        boot,
        "\xeb\x76\x90"
        "EXFAT   ",
        11
    );
    store64(boot + 64, w->base / sector);
    store64(boot + 72, total);
    store32(boot + 80, 24);
    store32(boot + 84, fat);
    store32(boot + 88, heap);
    store32(boot + 92, count);
    store32(boot + 96, 2);
    memcpy(boot + 100, w->id, 4);
    store16(boot + 104, 0x100);
    boot[108] = shift;
    while ((sector << boot[109]) < cluster)
    {
        boot[109]++;
    }
    boot[110] = 1;
    boot[111] = 0x80;
    boot[112] = (uint64_t)used * 100 / count;
    store16(boot + 510, 0xaa55);
    sum = 0;
    for (unsigned i = 0; i < 12; i++)
    {
        memset(page, 0, sector);
        if (!i)
        {
            memcpy(page, boot, sector);
        }
        else if (i <= 8)
        {
            store32(page + sector - 4, 0xaa550000);
        }
        if (i == 11)
        {
            for (unsigned j = 0; j < sector; j += 4)
            {
                store32(page + j, sum);
            }
        }
        else
        {
            for (unsigned j = 0; j < sector; j++)
            {
                if (i || (j != 106 && j != 107 && j != 112))
                {
                    sum = rotate_sum(sum, page[j]);
                }
            }
        }
        put(w, (12 + i) * sector, page, sector);
        if (i)
        {
            put(w, i * sector, page, sector);
        }
    }
    flush(w);
    put(w, 0, boot, sector);
    return w->error;
}

/* The legacy writer accepts 32 groups and a single descriptor block. */
static void ext4(struct writer* w, unsigned uid)
{
    enum
    {
        block = 4096,
        inodes = 1024,
        tables = inodes / 16,
        metadata = 4 + tables
    };

    unsigned blocks = w->size / block, groups = (blocks + 32767) / 32768;
    unsigned span = (blocks + groups * 8 - 1) / (groups * 8) * 8, root = metadata;
    uint8_t super[4096] = {0}, desc[4096] = {0}, page[4096];
    store32(super, inodes * groups);
    store32(super + 4, blocks);
    store32(super + 12, blocks - metadata * groups - 1);
    store32(super + 16, inodes * groups - 10);
    store32(super + 24, 2);
    store32(super + 28, 2);
    store32(super + 32, span);
    store32(super + 36, span);
    store32(super + 40, inodes);
    store16(super + 54, 0xffff);
    store16(super + 56, 0xef53);
    store16(super + 58, 1);
    store16(super + 60, 1);
    store32(super + 76, 1);
    store32(super + 84, 11);
    store16(super + 88, 256);
    store32(super + 96, 0x42);
    store32(super + 100, 2);
    memcpy(super + 104, w->id, 16);
    zero(w, 0, block);
    for (unsigned i = 0; i < groups; i++)
    {
        unsigned base = i * span, count = i + 1 == groups ? blocks - base : span, used = metadata + !i;
        uint8_t* d = desc + 32 * i;
        store32(d, base + 2);
        store32(d + 4, base + 3);
        store32(d + 8, base + 4);
        store16(d + 12, count - used);
        store16(d + 14, inodes - (i ? 0 : 10));
        store16(d + 16, !i);
        bitmap(page, used, count);
        put(w, (uint64_t)(base + 2) * block, page, block);
        bitmap(page, i ? 0 : 10, inodes);
        put(w, (uint64_t)(base + 3) * block, page, block);
        zero(w, (uint64_t)(base + 4) * block, tables * block);
    }
    memset(page, 0, block);
    uint8_t* inode = page + 256;
    store16(inode, 040700);
    store16(inode + 2, uid);
    store32(inode + 4, block);
    store16(inode + 24, uid);
    store16(inode + 26, 2);
    store32(inode + 28, 8);
    store32(inode + 32, 0x80000);
    store16(inode + 40, 0xf30a);
    store16(inode + 42, 1);
    store16(inode + 44, 4);
    store16(inode + 56, 1);
    store32(inode + 60, root);
    store16(inode + 120, uid >> 16);
    store16(inode + 122, uid >> 16);
    put(w, 4 * block, page, block);
    memset(page, 0, block);
    for (unsigned i = 0; i <= 1; i++)
    {
        uint8_t* entry = page + 12 * i;
        store32(entry, 2);
        store16(entry + 4, i ? block - 12 : 12);
        entry[6] = 1 + i;
        entry[7] = 2;
        memcpy(entry + 8, "..", 1 + i);
    }
    put(w, root * block, page, block);
    for (unsigned i = groups; i--;)
    {
        uint64_t base = (uint64_t)i * span * block;
        put(w, base + block, desc, block);
        store16(super + 90, i);
        if (i)
        {
            put(w, base, super, block);
        }
    }
    flush(w);
    memset(page, 0, block);
    memcpy(page + 1024, super, 1024);
    put(w, 0, page, block);
}

int disk_format(int fd, const struct disk_row* row, unsigned action, unsigned uid, int check)
{
    unsigned sector = row->logical;
    if ((sector != 512 && sector != 4096) || row->bytes > INT64_MAX || row->start > row->bytes
        || row->length > row->bytes - row->start || row->start % sector || row->length % sector
        || row->length < 4 * 1048576 || (action == DISK_EXT4 && row->length > UINT64_C(4294967296)))
    {
        return DISK_RANGE;
    }
    struct writer w = {.fd = fd, .base = row->start, .size = row->length, .legacy = row->flags & DISK_LEGACY};
    /* The original provider sees the translated 512-byte partition. */
    if (w.legacy && (action == DISK_FAT32 || action == DISK_EXFAT))
    {
        sector = 512;
    }
    if (!check)
    {
        if (getrandom(w.id, sizeof(w.id), 0) != sizeof(w.id))
        {
            return DISK_IO;
        }
        for (unsigned i = 0; i < 32; i += 16)
        {
            w.id[i + 7] = (w.id[i + 7] & 15) | 64;
            w.id[i + 8] = (w.id[i + 8] & 63) | 128;
        }
    }
    switch (action)
    {
        case DISK_TABLE:
            if (!check)
            {
                table(&w, sector);
            }
            break;
        case DISK_EXT4:
            if (!check)
            {
                ext4(&w, uid);
            }
            break;
        case DISK_FAT32:
            return fat32(&w, sector, check);
        case DISK_EXFAT:
            return exfat(&w, sector, check);
        default:
            return DISK_INVALID;
    }
    return w.error;
}
