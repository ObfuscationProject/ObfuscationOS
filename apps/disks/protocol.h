#pragma once
#include <stdint.h>

#define DISK_HELLO "OKADMIN1 DISKS\n"
#define DISK_MAGIC "OKD1"
#define DISK_MAX 50
#define PART_MAX 128
#define DISK_UNKNOWN UINT64_MAX

enum disk_action
{
    DISK_LIST,
    DISK_MOUNT,
    DISK_UNMOUNT,
    DISK_EJECT,
    DISK_TABLE,
    DISK_FAT32,
    DISK_EXFAT,
    DISK_EXT4
};

enum disk_fs
{
    FS_UNKNOWN,
    FS_FAT32,
    FS_EXFAT,
    FS_EXT4,
    FS_ISO
};

enum disk_flags
{
    DISK_SYSTEM = 1,
    DISK_REMOVABLE = 2,
    DISK_READONLY = 4,
    DISK_HAS_EXFAT = 8,
    DISK_BAD_TABLE = 16,
    DISK_SNAPSHOT = 32,
    DISK_IN_USE = 64,
    DISK_LEGACY = 128
};

enum disk_result
{
    DISK_OK,
    DISK_INVALID,
    DISK_DENIED,
    DISK_PROTECTED,
    DISK_BUSY,
    DISK_RO,
    DISK_CHANGED,
    DISK_UNSUPPORTED,
    DISK_RANGE,
    DISK_IO,
    DISK_FULL,
    DISK_CANCELLED,
    DISK_OFFLINE,
    DISK_LOST,
    DISK_READY,
    DISK_ROW,
    DISK_CHECKING,
    DISK_CONFIRM,
    DISK_WRITING,
    DISK_SYNCING
};

/* Local frames. Only the worker chooses paths, extents, owner and mount options. */
struct disk_request
{
    char magic[4];
    uint32_t action;
    uint64_t review;
    uint32_t part;
    char name[28];
};

struct disk_row
{
    uint64_t review, bytes, start, length, free_bytes, errors;
    uint32_t flags, part, fs, logical;
    char name[28], model[44], mount[64];
};

struct disk_reply
{
    char magic[4];
    uint32_t result;
    struct disk_row row;
};

int disk_valid(const struct disk_request* request);
int disk_allowed(const struct disk_row* row, unsigned action);
const char* disk_action_name(unsigned action);
const char* disk_fs_name(unsigned fs);
const char* disk_message(unsigned result, int zh);
void disk_size(char out[32], uint64_t bytes);
