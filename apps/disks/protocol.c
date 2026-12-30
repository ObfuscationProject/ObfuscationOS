#include "protocol.h"

#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(struct disk_request) == 48 && sizeof(struct disk_reply) == 208, "OKD1 wire layout");

int disk_valid(const struct disk_request* r)
{
    if (memcmp(r->magic, DISK_MAGIC, 4) || r->action > DISK_EXT4 || r->part > PART_MAX || r->name[sizeof(r->name) - 1])
    {
        return 0;
    }
    size_t n = strspn(r->name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
    for (size_t i = n; i < sizeof(r->name); ++i)
    {
        if (r->name[i])
        {
            return 0;
        }
    }
    if (!r->action)
    {
        return !r->part && !r->review && !n;
    }
    if (!r->review || !n)
    {
        return 0;
    }
    if (r->action == DISK_TABLE || r->action == DISK_EJECT)
    {
        return !r->part;
    }
    return r->action < DISK_FAT32 || r->part;
}

int disk_allowed(const struct disk_row* row, unsigned action)
{
    unsigned f = row->flags;
    if ((f & (DISK_SYSTEM | DISK_SNAPSHOT)) || !(f & DISK_REMOVABLE))
    {
        return DISK_PROTECTED;
    }
    if (action == DISK_UNMOUNT)
    {
        return row->mount[0] ? DISK_OK : DISK_CHANGED;
    }
    if (row->mount[0] || (f & DISK_IN_USE))
    {
        return DISK_BUSY;
    }
    if (action == DISK_EJECT)
    {
        return row->part ? DISK_INVALID : DISK_OK;
    }
    if (action != DISK_TABLE && (f & DISK_BAD_TABLE))
    {
        return DISK_INVALID;
    }
    if ((action == DISK_EXFAT || (action == DISK_MOUNT && row->fs == FS_EXFAT)) && !(f & DISK_HAS_EXFAT))
    {
        return DISK_UNSUPPORTED;
    }
    if (action == DISK_MOUNT && row->fs == FS_ISO && (f & DISK_LEGACY))
    {
        return DISK_UNSUPPORTED;
    }
    if (action == DISK_MOUNT)
    {
        return row->fs ? DISK_OK : DISK_UNSUPPORTED;
    }
    if (f & DISK_READONLY)
    {
        return DISK_RO;
    }
    if (action == DISK_TABLE)
    {
        return row->part ? DISK_INVALID : DISK_OK;
    }
    return action >= DISK_FAT32 && action <= DISK_EXT4 && row->part ? DISK_OK : DISK_INVALID;
}

const char* disk_action_name(unsigned action)
{
    static const char* const names[] = {"list", "mount", "unmount", "eject", "table", "fat32", "exfat", "ext4"};
    return action <= DISK_EXT4 ? names[action] : "?";
}

const char* disk_fs_name(unsigned fs)
{
    static const char* const names[] = {"-", "FAT32", "exFAT", "ext4", "ISO 9660"};
    return fs <= FS_ISO ? names[fs] : "?";
}

const char* disk_message(unsigned result, int zh)
{
    static const char* const text[][2] = {
        {"Done", "已完成"},
        {"Invalid partition or request", "分区或请求无效"},
        {"Use the active, unlocked session", "请在当前已解锁的会话中操作"},
        {"Protected disk", "受保护的磁盘"},
        {"Disk in use. Close files and unmount first.", "磁盘正在使用。请先关闭文件并卸载。"},
        {"Read-only media", "只读介质"},
        {"Disk removed or changed. Refresh the list.", "磁盘已移除或更换。请刷新列表。"},
        {"Unavailable on this system", "此系统不支持此操作"},
        {"Unsupported volume size", "不支持此卷大小"},
        {"I/O failed. Check the disk before using it.", "读写失败。请先检查磁盘。"},
        {"No space left", "空间不足"},
        {"Cancelled before writing", "已在写入前取消"},
        {"Service unavailable. Refresh to check the disk.", "服务不可用。请刷新并检查磁盘。"},
        {"The disk was removed or replaced before it was unmounted. Changes not yet written are lost.",
         "磁盘在卸载前已被移除或更换。尚未写入的更改已丢失。"},
        {"Ready", "就绪"},
        {"Reading disks…", "正在读取磁盘…"},
        {"Checking the disk…", "正在检查磁盘…"},
        {"Ready to write", "准备写入"},
        {"Writing. Keep the disk connected.", "正在写入。请勿拔出磁盘。"},
        {"Flushing changes…", "正在同步更改…"}
    };
    return text[result <= DISK_SYNCING ? result : DISK_INVALID][!!zh];
}

void disk_size(char out[32], uint64_t bytes)
{
    static const char* const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    if (bytes == DISK_UNKNOWN)
    {
        strcpy(out, "—");
        return;
    }
    unsigned i = 0;
    uint64_t unit = 1;
    while (bytes / unit >= 1024 && i < 6)
    {
        unit *= 1024;
        ++i;
    }
    snprintf(out, 32, "%u.%u %s", (unsigned)(bytes / unit), (unsigned)((bytes % unit) * 10 / unit), units[i]);
}
