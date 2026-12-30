#include "../../modules/boot/partition_table.h"
#include "service.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static int sector(void* context, uint64_t number, uint8_t* bytes)
{
    return pread(*(int*)context, bytes, 512, (off_t)(number * 512)) == 512;
}

/* PercentInUse is rounded. Only report a count from a bounded bitmap walk. */
static uint64_t exfat_free(int fd, const struct disk_row* r, const uint8_t* boot)
{
    uint8_t page[512];
    unsigned shift = boot[108], bits = shift + boot[109];
    if (shift < 9 || shift > 12 || bits > 25 || boot[110] != 1)
    {
        return DISK_UNKNOWN;
    }
    uint64_t heap = (uint64_t)disk_le32(boot + 88) << shift;
    uint64_t fat = (uint64_t)disk_le32(boot + 80) << shift;
    uint64_t length = (uint64_t)disk_le32(boot + 84) << shift;
    uint32_t count = disk_le32(boot + 92), root = disk_le32(boot + 96);
    if (!count || count > 8388608 || root < 2 || root - 2 >= count || heap > r->length
        || count > ((r->length - heap) >> bits) || fat > heap || length > heap - fat || length < (count + 2) * 4)
    {
        return DISK_UNKNOWN;
    }
    uint64_t base = r->start + heap;
    if (!sector(&fd, (base + ((uint64_t)(root - 2) << bits)) / 512, page))
    {
        return DISK_UNKNOWN;
    }
    unsigned i = 0;
    while (i < 512 && page[i] && page[i] != 0x81)
    {
        i += 32;
    }
    if (i == 512 || page[i] != 0x81 || page[i + 1] || disk_le64(page + i + 24) != (count + 7) / 8)
    {
        return DISK_UNKNOWN;
    }
    uint32_t cluster = disk_le32(page + i + 20), remaining = count, free = 0;
    while (remaining)
    {
        if (cluster < 2 || cluster - 2 >= count)
        {
            return DISK_UNKNOWN;
        }
        uint64_t at = base + ((uint64_t)(cluster - 2) << bits);
        for (unsigned n = 0; n < (1u << bits) && remaining; n += 512)
        {
            if (!sector(&fd, (at + n) / 512, page))
            {
                return DISK_UNKNOWN;
            }
            for (unsigned bit = 0; bit < 4096 && remaining; bit++, remaining--)
            {
                free += !(page[bit / 8] & (1u << (bit % 8)));
            }
        }
        if (!sector(&fd, (r->start + fat + cluster * 4) / 512, page))
        {
            return DISK_UNKNOWN;
        }
        cluster = disk_le32(page + cluster % 128 * 4);
    }
    return cluster >= 0xfffffff8u ? (uint64_t)free << bits : DISK_UNKNOWN;
}

static int volume(int fd, struct disk_row* r)
{
    uint8_t boot[512], info[512];
    uint64_t start = r->start / 512;
    r->fs = FS_UNKNOWN;
    r->free_bytes = DISK_UNKNOWN;
    if (!sector(&fd, start, boot))
    {
        return DISK_IO;
    }
    uint64_t free = DISK_UNKNOWN;
    if (disk_le16(boot + 510) == 0xaa55 && !memcmp(boot + 3, "EXFAT   ", 8))
    {
        r->fs = FS_EXFAT;
        free = exfat_free(fd, r, boot);
    }
    else if (disk_le16(boot + 510) == 0xaa55 && !memcmp(boot + 82, "FAT32   ", 8))
    {
        r->fs = FS_FAT32;
        unsigned bytes = disk_le16(boot + 11), page = disk_le16(boot + 48);
        uint64_t at = (uint64_t)page * bytes;
        if ((bytes == 512 || bytes == 4096) && page && page < disk_le16(boot + 14) && at + 512 <= r->length
            && sector(&fd, start + at / 512, info) && disk_le32(info) == 0x41615252
            && disk_le32(info + 484) == 0x61417272 && disk_le32(info + 488) != UINT32_MAX)
        {
            free = (uint64_t)disk_le32(info + 488) * bytes * boot[13];
        }
    }
    else if (r->length >= 1536)
    {
        if (!sector(&fd, start + 2, info))
        {
            return DISK_IO;
        }
        if (disk_le16(info + 56) == 0xef53 && disk_le32(info + 24) <= 6)
        {
            r->fs = FS_EXT4;
            uint64_t blocks = disk_le32(info + 12);
            if (disk_le32(info + 96) & 128)
            {
                blocks |= (uint64_t)disk_le32(info + 344) << 32;
            }
            unsigned shift = 10 + disk_le32(info + 24);
            if (blocks <= r->length >> shift)
            {
                free = blocks << shift;
            }
        }
        else if (r->length >= 65 * 512 && sector(&fd, start + 64, info) && !memcmp(info + 1, "CD001", 5))
        {
            r->fs = FS_ISO;
            r->flags |= DISK_READONLY;
        }
    }
    if (free <= r->length)
    {
        r->free_bytes = free;
    }
    return DISK_OK;
}

/* The caller supplies geometry, generation and policy from the device owner. */
int disk_probe(int fd, struct disk* d)
{
    struct disk_row* disk = d->rows;
    uint8_t boot[512];
    uint8_t readonly[PART_MAX] = {0};
    struct setup_extent parts[PART_MAX];
    struct stat st;
    if (fstat(fd, &st) || (disk->logical != 512 && disk->logical != 4096) || !disk->bytes || disk->bytes > INT64_MAX
        || disk->bytes % disk->logical || (S_ISREG(st.st_mode) && (uint64_t)st.st_size != disk->bytes))
    {
        return DISK_CHANGED;
    }
    if (!sector(&fd, 0, boot))
    {
        return DISK_IO;
    }
    struct table_reader t = {
        .context = &fd,
        .read = sector,
        .parts = parts,
        .capacity = disk->bytes / disk->logical,
        .scale = disk->logical / 512,
        .readonly = readonly
    };
    int result = table_read(&t, boot);
    d->count = 1;
    disk->start = 0;
    disk->length = disk->bytes;
    disk->fs = FS_UNKNOWN;
    disk->free_bytes = DISK_UNKNOWN;
    disk->flags &= ~DISK_BAD_TABLE;
    if (result < 0)
    {
        return DISK_IO;
    }
    if (!result)
    {
        disk->flags |= DISK_BAD_TABLE;
        return DISK_OK;
    }
    if (!t.count)
    {
        return volume(fd, disk);
    }
    int damaged = 0;
    for (unsigned i = 0; i < t.count; ++i)
    {
        const struct setup_extent* e = parts + i;
        struct disk_row* r = &d->rows[d->count++];
        *r = *disk;
        r->part = e->number;
        r->start = e->first * 512;
        r->length = e->sectors * 512;
        if (t.header[0])
        {
            if (readonly[i])
            {
                r->flags |= DISK_READONLY;
            }
        }
        else
        {
            unsigned type = boot[450 + 16 * (e->number - 1)];
            if (type == 5 || type == 0x0f || type == 0x85)
            {
                r->flags |= DISK_BAD_TABLE;
            }
        }
        int error = volume(fd, r);
        if (error && error != DISK_IO)
        {
            return error;
        }
        damaged |= error;
    }
    /* A bad sector in one partition leaves the others usable. A disk that is gone answers no more. */
    return damaged && !sector(&fd, 0, boot) ? DISK_IO : DISK_OK;
}
