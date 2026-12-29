#include "install.h"

#include "../seat/seat_text.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <netproto/netproto.h>
#include <string.h>

static uint8_t block[SETUP_BLOCK], header[SETUP_BLOCK], map[SETUP_BLOCKS / 8], digest[32];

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

static struct setup_extent extent(const struct setup_disk* disk, unsigned index)
{
    return index ? disk->parts[index - 1] : (struct setup_extent){.sectors = disk->sectors, .usable = 1};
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
    if (index > disk->count || disk->count > SETUP_PARTS)
    {
        return 0;
    }
    const struct setup_extent e = extent(disk, index);
    if (e.first > disk->sectors || e.sectors > disk->sectors - e.first || (index && (!e.first || !e.number)))
    {
        return 0;
    }
    *row = (struct setup_reply){.event = TARGET, .sectors = e.sectors, .part = e.number};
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
    struct stat info;
    if (disk->mounted)
    {
        row->state = BUSY;
        row->content = CONTENT_LIVE;
    }
    else if (
        !disk->writable || disk->sectors > (uint64_t)__LONG_MAX__ / 512 || fstat(fd, &info)
        || info.st_size != (off_t)(disk->sectors * 512)
    )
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
            && (!setup_read(fd, block, sizeof(block), 0) || classify(block) != CONTENT_UNKNOWN || block[510] != 0x55
                || block[511] != 0xaa || memcmp(block, disk->boot, sizeof(disk->boot))
                || (disk->gpt_sector
                    && (!setup_read(fd, block, 512, disk->gpt_sector * 512)
                        || memcmp(disk->gpt, block, sizeof(disk->gpt))))))
        {
            return 0;
        }
        if (!setup_read(fd, block, sizeof(block), e.first * 512))
        {
            return 0;
        }
        row->content = classify(block);
        if (!index && row->content == CONTENT_UNKNOWN)
        {
            row->content = disk->invalid ? CONTENT_BAD_TABLE : disk->count ? CONTENT_TABLE : CONTENT_UNKNOWN;
        }
        if (row->content == CONTENT_LIVE)
        {
            row->state = BUSY;
        }
        else if (e.sectors < SETUP_BYTES / 512)
        {
            row->state = SMALL;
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
        if (index && row->state == AVAILABLE && row->content != CONTENT_EMPTY && row->content != CONTENT_PENDING)
        {
            row->state = OCCUPIED;
        }
    }
    return 1;
}

/* The first boot sector is the commit record. The filesystem starts at byte 1024. */
static int put(int fd, const void* bytes, size_t length, uint64_t offset)
{
    return pwrite(fd, bytes, length, (off_t)offset) == (ssize_t)length;
}

static int stream(int image, int target, uint64_t base, unsigned stage, setup_progress progress)
{
    struct np_sha256 sha;
    np_sha256_init(&sha);
    uint64_t cursor = SETUP_BLOCK;
    unsigned last = 101;
    for (unsigned i = 0; i < SETUP_BLOCKS; ++i)
    {
        unsigned percent = i * 100 / SETUP_BLOCKS;
        if (last != percent)
        {
            progress(stage, last = percent);
        }
        uint64_t position = base + i * SETUP_BLOCK;
        if (stage == VERIFYING)
        {
            if (!setup_read(target, block, sizeof(block), position))
            {
                return READ_FAILED;
            }
            if (!i)
            {
                if (memcmp(block, SETUP_PENDING, sizeof(SETUP_PENDING)))
                {
                    return VERIFY_FAILED;
                }
                memcpy(block, header, 512);
            }
        }
        else if (map[i / 8] & (1u << (i % 8)))
        {
            if (!setup_read(image, block, sizeof(block), cursor))
            {
                return BAD_IMAGE;
            }
            cursor += sizeof(block);
        }
        else
        {
            memset(block, 0, sizeof(block));
        }
        if (stage == WRITING)
        {
            size_t skip = i ? 0 : 512;
            if (!put(target, block + skip, sizeof(block) - skip, position + skip))
            {
                return WRITE_FAILED;
            }
        }
        else
        {
            if (!i && stage == CHECKING)
            {
                if (classify(block) != CONTENT_SYSTEM || block[1080] != 0x53 || block[1081] != 0xef)
                {
                    return BAD_IMAGE;
                }
                memcpy(header, block, sizeof(header));
            }
            np_sha256_update(&sha, block, sizeof(block));
        }
    }
    if (stage != WRITING)
    {
        uint8_t actual[32];
        np_sha256_final(&sha, actual);
        if (memcmp(digest, actual, sizeof(actual)))
        {
            return stage == CHECKING ? BAD_IMAGE : VERIFY_FAILED;
        }
    }
    return 0;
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
    if (!setup_read(image, digest, sizeof(digest), 0) || !setup_read(image, map, sizeof(map), sizeof(digest)))
    {
        return BAD_IMAGE;
    }
    int error = stream(image, target, 0, CHECKING, progress);
    if (error)
    {
        return error;
    }
    struct setup_reply now;
    if (!setup_inspect(target, disk, index, &now) || now.state != AVAILABLE || now.content != reviewed->content
        || now.sectors != reviewed->sectors || strcmp(now.target, reviewed->target)
        || strcmp(now.model, reviewed->model))
    {
        return CHANGED;
    }
    uint64_t base = extent(disk, index).first * 512;
    uint8_t pending[512] = SETUP_PENDING;
    if (!put(target, pending, sizeof(pending), base) || fsync(target))
    {
        return WRITE_FAILED;
    }
    // Remove a backup GPT outside the new filesystem as well.
    if (!index && disk->sectors * 512 > SETUP_BYTES)
    {
        memset(block, 0, sizeof(block));
        uint64_t end = disk->sectors * 512;
        size_t tail = end - SETUP_BYTES > sizeof(block) ? sizeof(block) : (size_t)(end - SETUP_BYTES);
        if (!put(target, block, tail, end - tail))
        {
            return WRITE_FAILED;
        }
    }
    error = stream(image, target, base, WRITING, progress);
    if (error || fsync(target))
    {
        return WRITE_FAILED;
    }
    error = stream(image, target, base, VERIFYING, progress);
    if (error)
    {
        return error;
    }
    if (!put(target, header, 512, base) || fsync(target))
    {
        return WRITE_FAILED;
    }
    if (!setup_read(target, block, sizeof(block), base) || memcmp(header, block, sizeof(block)))
    {
        return VERIFY_FAILED;
    }
    return COMPLETE;
}
