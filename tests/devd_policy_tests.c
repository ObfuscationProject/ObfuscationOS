/* Run devd's scan loop against one keyboard and a simulated notify fd. */
#define _GNU_SOURCE
#include "idle_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int scans = -1, attempts, notified, interrupted;
static int verifications, publications;
static int fixed_stats, keyboard_stats, disk_added;
static struct idle_clock idle;
static const char keyboard[] = "/dev/input/event0";

static int model_open(const char* path, int flags, ...)
{
    if (!strcmp(path, "/dev"))
    {
        return open("dev", flags);
    }
    if (!strcmp(path, "/dev/input"))
    {
        return open("dev/input", flags);
    }
    if (!strcmp(path, "/run/devd/devices.next"))
    {
        assert(notified); /* Even a failed publication cannot hold up sessiond. */
        return open("next", flags, 0644);
    }
    if (!strcmp(path, "/run/disks"))
    {
        return open("disks", flags);
    }
    errno = ENOENT;
    return -1;
}

static int model_stat(int fd, const char* name, struct stat* info, int flags)
{
    if (!strcmp(name, "null"))
    {
        ++fixed_stats;
        assert(!fstatat(fd, name, info, flags));
        info->st_mode = S_IFCHR | 0666;
        return 0;
    }
    if (strcmp(name, "event0"))
    {
        int status = fstatat(fd, name, info, flags);
        if (!status && !strcmp(name, "input") && scans >= 5)
        {
            info->st_mode ^= 0001;
        }
        return status;
    }
    ++keyboard_stats;
    if (scans == -1 || scans == 7)
    {
        errno = EIO;
        return -1;
    }
    if (!scans && !interrupted++)
    {
        errno = EINTR;
        return -1;
    }
    *info = (struct stat){.st_mode = S_IFCHR | 0600, .st_ino = 42};
    if (scans == 3 || scans >= 9)
    {
        info->st_uid = info->st_gid = 71;
    }
    return 0;
}

static int model_chown(const char* path, uid_t uid, gid_t gid)
{
    assert(!strcmp(path, keyboard) && uid == 71 && gid == 71);
    ++attempts;
    errno = EIO;
    return scans == 0 || scans == 4 ? -1 : 0;
}

static int model_verify(const char* path, struct stat* info)
{
    if (!strcmp(path, "/run/removable"))
    {
        assert(disk_added); /* Only looked for beside a disk record. */
        errno = ENOENT;
        return -1;
    }
    assert(!strcmp(path, keyboard));
    if (scans == 6)
    {
        errno = EIO;
        return -1;
    }
    if (scans == 8 && !verifications++)
    {
        errno = EINTR;
        return -1;
    }
    *info = (struct stat){.st_mode = S_IFCHR | 0600, .st_ino = scans == 1 ? 43 : 42, .st_uid = 71, .st_gid = 71};
    return 0;
}

static ssize_t model_write(int fd, const void* bytes, size_t size)
{
    if (fd != 23)
    {
        return write(fd, bytes, size);
    }
    assert(size == 1 && !memcmp(bytes, "R", 1) && !notified);
    assert(scans == 2 && attempts == 3); /* Complete scan and verified policy. */
    notified = 1;
    return 1;
}

static int model_publish(void)
{
    if (scans == 2 || scans == 5 || scans == 8)
    {
        assert(access("published", F_OK) == (scans == 2 ? -1 : 0));
        errno = ENOSPC;
        return -1;
    }
    ++publications;
    return rename("next", "published");
}

static int next_scan(const struct timespec* pause)
{
    assert(notified == (scans >= 2));
    if (scans == -1)
    {
        assert(access("published", F_OK));
    }
    if (scans >= 5 && !disk_added)
    {
        assert(publications == (scans < 9 ? 2 : 3));
    }
    if (++scans == 10)
    {
        assert(attempts == 7 && interrupted == 2 && verifications == 2);
        fixed_stats = keyboard_stats = 0;
    }
    if (scans >= 10)
    {
        if (idle.elapsed == IDLE_MS)
        {
            if (!disk_added)
            {
                assert(idle.wakes == 1200 && !fixed_stats && keyboard_stats == idle.wakes);
                /* A new boot inventory record must appear on the next scan. */
                FILE* disk = fopen("disks", "w");
                assert(disk && fputs("sata40p2 512 9000 1 0\n", disk) >= 0 && !fclose(disk));
                assert(!pause->tv_sec && pause->tv_nsec == 500000000);
                disk_added = 1;
                return 0;
            }
            assert(publications == 4 && keyboard_stats == idle.wakes + 1);
            char text[2048] = {0};
            FILE* snapshot = fopen("published", "r");
            assert(snapshot && fread(text, 1, sizeof text - 1, snapshot) && !fclose(snapshot));
            assert(strstr(text, "disk name=sata40p2 "));
            _exit(0);
        }
        assert(idle_wait(&idle, (int)(pause->tv_sec * 1000 + pause->tv_nsec / 1000000)));
    }
    return 0;
}

#define main devd_main
#define geteuid() 0u
#define getegid() 0u
#define open model_open
#define mkdir(path, mode) 0
#define rename(old, new) model_publish()
#define unlink(path) unlink("next")
#define fstatat model_stat
#define chown model_chown
#define chmod(path, mode) (-1)
#define lstat model_verify
#define write model_write
#define nanosleep(pause, left) next_scan(pause)
#include "../apps/devd/main.c"
#undef main

long ok_syscall1(long number, long value)
{
    (void)number;
    (void)value;
    return -1;
}

long ok_syscall_ret(long result)
{
    return result;
}

int main(void)
{
    FILE* node = fopen("dev/null", "w");
    assert(node && !fclose(node));
    char* environment[] = {"OK_SERVICE_READY_FD=23", NULL};
    config.rules = 1;
    config.rule[0] = (struct dd_rule){.path = "/dev/input/event0", .uid = 71, .gid = 71, .mode = 0600};
    return devd_main(1, NULL, environment);
}
