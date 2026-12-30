#include "layout.h"

#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string.h>

static uint8_t entries[SETUP_PARTS * 128], sector[SETUP_BLOCK], check[SETUP_BLOCK];

static uint8_t expected_boot[512], expected_header[2][92];

// A device that aliases later writes can pass immediate sector readback.
int setup_check_layout(int fd, const struct setup_disk* disk)
{
    if (!setup_read(fd, check, 512, 0))
    {
        return READ_FAILED;
    }
    if (memcmp(check, expected_boot, 512))
    {
        return VERIFY_FAILED;
    }
    for (unsigned copy = 0; copy < 2; copy++)
    {
        const uint8_t* header = expected_header[copy];
        if (!header[0])
        {
            continue;
        }
        uint64_t offset = disk_le64(header + 24) * disk->logical;
        if (!setup_read(fd, check, disk->logical, offset))
        {
            return READ_FAILED;
        }
        if (memcmp(check, header, 92))
        {
            return VERIFY_FAILED;
        }
        unsigned bytes = disk_le32(header + 80) * 128;
        offset = disk_le64(header + 72) * disk->logical;
        for (unsigned i = 0; i < bytes; i += disk->logical)
        {
            unsigned size = bytes - i < disk->logical ? bytes - i : disk->logical;
            if (!setup_read(fd, check, size, offset + i))
            {
                return READ_FAILED;
            }
            if (memcmp(check, entries + i, size))
            {
                return VERIFY_FAILED;
            }
        }
    }
    return 0;
}

static int read_sector(void* context, uint64_t number, uint8_t* data)
{
    return setup_read(*(int*)context, data, 512, number * 512);
}

int setup_capacity(int fd, const struct setup_disk* disk)
{
    struct stat info;
    if (disk->mounted || !disk->writable || (disk->logical != 512 && disk->logical != 4096)
        || disk->sectors > (uint64_t)__LONG_MAX__ / 512 || !disk->sectors || disk->sectors % (disk->logical / 512)
        || fstat(fd, &info) || info.st_size != (off_t)(disk->sectors * 512))
    {
        return 0;
    }
    return setup_read(fd, check, disk->logical, disk->sectors * 512 - disk->logical)
           && pread(fd, check, 512, info.st_size) == 0;
}

static void free_space(struct setup_disk* disk)
{
    unsigned total = disk_le32(disk->gpt + 80);
    unsigned slot = 1;
    for (unsigned i = 0; i < disk->count; i++)
    {
        if (disk->parts[i].number == slot)
        {
            ++slot;
        }
    }
    if (slot > total)
    {
        return;
    }
    uint64_t scale = disk->logical / 512;
    uint64_t start = disk_le64(disk->gpt + 40) * scale;
    uint64_t end = (disk_le64(disk->gpt + 48) + 1) * scale;
    // Entry order need not be physical order.
    while (start < end)
    {
        uint64_t next = end, after = end;
        for (unsigned i = 0; i < disk->count; ++i)
        {
            struct setup_extent e = disk->parts[i];
            if (e.first >= start && e.first < next)
            {
                next = e.first;
                after = e.first + e.sectors;
            }
        }
        uint64_t first = (start + SETUP_ALIGN - 1) / SETUP_ALIGN * SETUP_ALIGN;
        uint64_t limit = next / SETUP_ALIGN * SETUP_ALIGN;
        if (limit >= first + SETUP_MIN_SECTORS && limit - first > disk->gap.sectors)
        {
            disk->gap = (struct setup_extent){first, limit - first, slot, 1};
        }
        start = after;
    }
}

int setup_scan(int fd, struct setup_disk* disk)
{
    if (!setup_capacity(fd, disk) || !setup_read(fd, disk->boot, 512, 0))
    {
        return 0;
    }
    disk->gap = (struct setup_extent){0};
    memset(disk->parts, 0, sizeof(disk->parts));
    memset(entries, 0, sizeof(entries));
    unsigned scale = disk->logical / 512;
    struct table_reader t = {
        .context = &fd,
        .read = read_sector,
        .scale = scale,
        .capacity = disk->sectors / scale,
        .parts = disk->parts,
        .entries = entries
    };
    int result = table_read(&t, disk->boot);
    if (result < 0)
    {
        return 0;
    }
    disk->invalid = !result;
    disk->count = result ? t.count : 0;
    memcpy(disk->gpt, t.header, sizeof(t.header));
    if (result && t.header[0])
    {
        free_space(disk);
    }
    disk->order = 0;
    for (unsigned i = 0; i < disk->count; ++i)
    {
        struct setup_extent e = disk->parts[i];
        if (!e.usable || e.sectors < 4)
        {
            continue;
        }
        if (!setup_read(fd, check, 1024, e.first * 512))
        {
            return 0;
        }
        if (!memcmp(check, SETUP_SYSTEM, sizeof(SETUP_SYSTEM)) && !memcmp(check + 512, SETUP_ORDER, 8))
        {
            uint64_t order = disk_le64(check + 520);
            if (order > disk->order)
            {
                disk->order = order;
            }
        }
    }
    return 1;
}

struct setup_extent setup_extent_at(const struct setup_disk* disk, unsigned index)
{
    if (index)
    {
        return index > disk->count ? disk->gap : disk->parts[index - 1];
    }
    uint64_t reserved = sizeof(entries) / 512 + disk->logical / 512;
    uint64_t end = disk->sectors > reserved ? (disk->sectors - reserved) / SETUP_ALIGN * SETUP_ALIGN : 0;
    return (struct setup_extent){SETUP_ALIGN, end > SETUP_ALIGN ? end - SETUP_ALIGN : 0, 1, 1};
}

int setup_replace(int fd, const uint8_t* bytes, size_t length, uint64_t offset)
{
    if (length > sizeof(check) || pwrite(fd, bytes, length, (off_t)offset) != (ssize_t)length || fsync(fd))
    {
        return WRITE_FAILED;
    }
    if (!setup_read(fd, check, length, offset))
    {
        return READ_FAILED;
    }
    return memcmp(check, bytes, length) ? VERIFY_FAILED : 0;
}

static int guid(uint8_t* out)
{
    if (getrandom(out, 16, 0) != 16)
    {
        return 0;
    }
    out[7] = (out[7] & 15) | 0x40;
    out[8] = (out[8] & 63) | 0x80;
    return 1;
}

static int write_copy(int fd, unsigned logical, uint64_t last, uint8_t* header, int backup, uint64_t primary)
{
    unsigned bytes = disk_le32(header + 80) * 128;
    unsigned pages = (bytes + logical - 1) / logical;
    uint64_t table = backup ? last - pages : primary;
    for (unsigned i = 0; i < pages; i++)
    {
        int error = setup_replace(fd, entries + i * logical, logical, (table + i) * logical);
        if (error)
        {
            return error;
        }
    }
    store64(header + 24, backup ? last : 1);
    store64(header + 32, backup ? 1 : last);
    store64(header + 72, table);
    store32(header + 88, ~gpt_crc(~0u, entries, bytes));
    store32(header + 16, 0);
    store32(header + 16, ~gpt_crc(~0u, header, 92));
    memset(sector, 0, logical);
    memcpy(sector, header, 92);
    memcpy(expected_header[backup], header, 92);
    return setup_replace(fd, sector, logical, (backup ? last : 1) * logical);
}

int setup_begin(int fd, const struct setup_disk* disk, unsigned index)
{
    unsigned logical = disk->logical, scale = logical / 512;
    uint64_t last = disk->sectors / scale - 1;
    struct setup_extent e = setup_extent_at(disk, index);
    uint8_t header[92] = {0};
    uint64_t primary = 2;
    int recovered = !disk->invalid && disk_le64(disk->gpt + 24) == last;
    memset(expected_header, 0, sizeof(expected_header));
    memcpy(expected_boot, disk->boot, 512);
    if (index && disk->gpt[0])
    {
        memcpy(expected_header[recovered], disk->gpt, 92);
    }
    if (!index || index > disk->count)
    {
        if (!index)
        {
            memset(entries, 0, sizeof(entries));
            memcpy(header, "EFI PART", 8);
            store32(header + 8, 0x10000);
            store32(header + 12, 92);
            store64(header + 40, 2 + sizeof(entries) / logical);
            store64(header + 48, last - 1 - sizeof(entries) / logical);
            store32(header + 80, SETUP_PARTS);
            store32(header + 84, 128);
            if (!guid(header + 56))
            {
                return WRITE_FAILED;
            }
        }
        else
        {
            memcpy(header, disk->gpt, 92);
            if (!recovered)
            {
                primary = disk_le64(header + 72);
            }
        }
        uint8_t* part = entries + (e.number - 1) * 128;
        memset(part, 0, 128);
        memcpy(part, linux_partition, 16);
        if (!guid(part + 16))
        {
            return WRITE_FAILED;
        }
        store64(part + 32, e.first / scale);
        store64(part + 40, (e.first + e.sectors) / scale - 1);
    }
    int error;
    if (!index)
    {
        // Retain a readable old partition table until its replacement is durable.
        memset(sector, 0, logical);
        memcpy(sector, SETUP_PENDING, sizeof(SETUP_PENDING));
        if (disk->boot[510] == 0x55 && disk->boot[511] == 0xaa)
        {
            memcpy(sector + 446, disk->boot + 446, 66);
        }
        error = setup_replace(fd, sector, logical, 0);
        if (error)
        {
            return error;
        }
    }
    if (index)
    {
        memset(sector, 0, logical);
        memcpy(sector, SETUP_PENDING, sizeof(SETUP_PENDING));
        error = setup_replace(fd, sector, logical, e.first * 512);
        if (error)
        {
            return error;
        }
    }
    if (index && index <= disk->count)
    {
        if (!recovered)
        {
            return 0;
        }
        // A cut during the primary update may have left only the new backup.
        memcpy(header, disk->gpt, 92);
        return write_copy(fd, logical, last, header, 0, primary);
    }

    // Never overwrite the only valid copy first, including on a retry.
    error = write_copy(fd, logical, last, header, !recovered, primary);
    if (error)
    {
        return error;
    }
    error = write_copy(fd, logical, last, header, recovered, primary);
    if (error || index)
    {
        return error;
    }
    memset(sector, 0, logical);
    memcpy(sector, SETUP_PENDING, sizeof(SETUP_PENDING));
    error = setup_replace(fd, sector, logical, e.first * 512);
    if (error)
    {
        return error;
    }
    memset(sector, 0, logical);
    sector[510] = 0x55;
    sector[511] = 0xaa;
    sector[447] = sector[451] = 0xfe;
    sector[448] = sector[449] = sector[452] = sector[453] = 0xff;
    sector[450] = 0xee;
    store32(sector + 454, 1);
    store32(sector + 458, last > 0xffffffffu ? 0xffffffffu : last);
    memcpy(expected_boot, sector, 512);
    return setup_replace(fd, sector, logical, 0);
}
