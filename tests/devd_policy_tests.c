/* Run devd's scan loop against one keyboard and a simulated notify fd. */
#define _GNU_SOURCE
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
    errno = ENOENT;
    return -1;
}

static int model_stat(int fd, const char* name, struct stat* info, int flags)
{
    if (strcmp(name, "event0"))
    {
        int status = fstatat(fd, name, info, flags);
        if (!status && !strcmp(name, "input") && scans >= 5)
        {
            info->st_mode ^= 0001;
        }
        return status;
    }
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

static int next_scan(void)
{
    assert(notified == (scans >= 2));
    if (scans == -1)
    {
        assert(access("published", F_OK));
    }
    if (scans >= 5)
    {
        assert(publications == (scans < 9 ? 2 : 3));
    }
    if (++scans == 10)
    {
        assert(attempts == 7 && interrupted == 2 && verifications == 2);
        _exit(0);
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
#define nanosleep(pause, left) ((void)(pause), next_scan())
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
    char* environment[] = {"OK_SERVICE_READY_FD=23", NULL};
    config.rules = 1;
    config.rule[0] = (struct dd_rule){.path = "/dev/input/event0", .uid = 71, .gid = 71, .mode = 0600};
    return devd_main(1, NULL, environment);
}
