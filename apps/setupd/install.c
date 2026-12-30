#include "../seat/seat_text.h"
#include "layout.h"

#include <errno.h>
#include <unistd.h>

#include <string.h>

static uint8_t block[SETUP_BLOCK];

int setup_read(int fd, void* data, size_t bytes, uint64_t offset)
{
    size_t done = 0;
    while (done < bytes)
    {
        ssize_t n = pread(fd, (uint8_t*)data + done, bytes - done, (off_t)(offset + done));
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            return 0;
        }
        done += n;
    }
    return 1;
}

static int zeroes(int fd, uint64_t offset, uint64_t length)
{
    static const uint8_t empty[SETUP_BLOCK];
    while (length)
    {
        size_t size = length < sizeof(block) ? (size_t)length : sizeof(block);
        if (!setup_read(fd, block, size, offset))
        {
            return -1;
        }
        if (memcmp(block, empty, size))
        {
            return 0;
        }
        offset += size;
        length -= size;
    }
    return 1;
}

static int classify(const uint8_t* data)
{
    static const uint8_t pending[512] = SETUP_PENDING;
    if (!memcmp(data, pending, sizeof(pending)))
    {
        return CONTENT_PENDING;
    }
    if (!memcmp(data, SETUP_SYSTEM, sizeof(SETUP_SYSTEM)))
    {
        return CONTENT_SYSTEM;
    }
    if (!memcmp(data, SETUP_LIVE, sizeof(SETUP_LIVE)))
    {
        return CONTENT_LIVE;
    }
    if (data[1080] == 0x53 && data[1081] == 0xef)
    {
        return CONTENT_EXT4;
    }
    if (!memcmp(data + 3, "NTFS    ", 8))
    {
        return CONTENT_NTFS;
    }
    if (!memcmp(data + 3, "EXFAT   ", 8) || !memcmp(data + 82, "FAT", 3) || !memcmp(data + 54, "FAT", 3))
    {
        return CONTENT_FAT;
    }
    return CONTENT_UNKNOWN;
}

int setup_inspect(int fd, const struct setup_disk* disk, unsigned index, struct setup_reply* row)
{
    if (index > disk->count + !!disk->gap.sectors || disk->count > SETUP_PARTS)
    {
        return 0;
    }
    const struct setup_extent dest = setup_extent_at(disk, index);
    const struct setup_extent e = index ? dest : (struct setup_extent){.sectors = disk->sectors, .usable = 1};
    if (e.first > disk->sectors || e.sectors > disk->sectors - e.first || (index && (!e.first || !e.number)))
    {
        return 0;
    }
    *row = (struct setup_reply){.event = TARGET, .sectors = e.sectors, .part = e.number, .logical = disk->logical};
    struct text_line name = {0};
    text_add(&name, disk->name);
    if (index)
    {
        text_u64(text_add(&name, "-"), e.number);
    }
    if (name.overflow || name.size >= sizeof(row->target))
    {
        return 0;
    }
    memcpy(row->target, name.bytes, name.size);
    memcpy(row->model, disk->model, sizeof(disk->model));
    if (disk->mounted)
    {
        row->state = BUSY;
        row->content = CONTENT_LIVE;
    }
    else if (!setup_capacity(fd, disk))
    {
        row->state = UNAVAILABLE;
    }
    else if (e.sectors < 8)
    {
        row->state = SMALL;
    }
    else
    {
        if (index
            && (!setup_read(fd, block, sizeof(block), 0) || memcmp(block, disk->boot, 512) || block[510] != 0x55
                || block[511] != 0xaa || !memcmp(block, SETUP_LIVE, sizeof(SETUP_LIVE))
                || !memcmp(block, SETUP_PENDING, sizeof(SETUP_PENDING))))
        {
            return 0;
        }
        if (!setup_read(fd, block, sizeof(block), e.first * 512))
        {
            return 0;
        }
        row->content = classify(block);
        if (!index && !memcmp(block, SETUP_PENDING, sizeof(SETUP_PENDING)))
        {
            row->content = CONTENT_PENDING;
        }
        else if (!index && row->content == CONTENT_UNKNOWN)
        {
            row->content = disk->invalid                   ? CONTENT_BAD_TABLE
                           : (disk->count || disk->gpt[0]) ? CONTENT_TABLE
                                                           : CONTENT_UNKNOWN;
        }
        if (row->content == CONTENT_LIVE)
        {
            row->state = BUSY;
        }
        else if (dest.sectors < SETUP_MIN_SECTORS)
        {
            row->state = SMALL;
        }
        else if (index > disk->count)
        {
            row->content = CONTENT_GAP;
        }
        else if (!e.usable)
        {
            row->state = OCCUPIED;
        }
        else if (index && row->content == CONTENT_UNKNOWN)
        {
            // A missing signature alone cannot prove that a partition is free.
            int empty = zeroes(fd, e.first * 512, e.sectors * 512);
            if (empty < 0)
            {
                return 0;
            }
            if (empty)
            {
                row->content = CONTENT_EMPTY;
            }
        }
        if (index && index <= disk->count && row->state == AVAILABLE && row->content != CONTENT_EMPTY
            && row->content != CONTENT_PENDING)
        {
            row->state = OCCUPIED;
        }
    }
    return 1;
}

int setup_write(
    int image,
    int target,
    const struct setup_disk* disk,
    unsigned index,
    const struct setup_reply* reviewed,
    setup_progress progress
)
{
    if (disk->mounted || !disk->writable || (index && disk->order == ~(uint64_t)0) || disk->count > SETUP_PARTS
        || index > disk->count + !!disk->gap.sectors)
    {
        return CHANGED;
    }
    const struct setup_extent e = setup_extent_at(disk, index);
    int error = setup_prepare(image, e.sectors, progress);
    if (error)
    {
        return error;
    }

    static struct setup_disk fresh;
    fresh = *disk;
    struct setup_reply now;
    if (!setup_scan(target, &fresh) || memcmp(&fresh, disk, sizeof(fresh)) || !setup_inspect(target, disk, index, &now)
        || now.state != AVAILABLE || now.content != reviewed->content || now.sectors != reviewed->sectors
        || strcmp(now.target, reviewed->target) || strcmp(now.model, reviewed->model))
    {
        return CHANGED;
    }
    error = setup_begin(target, disk, index);
    if (!error)
    {
        error = setup_volume(image, target, e.first * 512, disk, index ? disk->order + 1 : 1, progress);
    }
    if (error)
    {
        // Probe the reviewed handle, never reopen a name after a failed write.
        if (pread(target, block, 512, 0) < 0 && (errno == ENODEV || errno == ENXIO))
        {
            return CHANGED;
        }
        return error;
    }
    return setup_capacity(target, disk) ? COMPLETE : CHANGED;
}
