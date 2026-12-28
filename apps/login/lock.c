#include "lock.h"

#include <ok/dirent.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

enum
{
    CLAIM_NAME = 12,
    LISTING = 1024,
    POLL_MS = 20
};

static void claim_name(char out[CLAIM_NAME], uint32_t pid)
{
    char digits[CLAIM_NAME];
    unsigned used = 0, at = 0;
    do
    {
        digits[used++] = (char)('0' + pid % 10);
        pid /= 10;
    } while (pid);
    while (used)
    {
        out[at++] = digits[--used];
    }
    out[at] = 0;
}

static int claim_pid(const char* name, uint32_t* pid)
{
    uint32_t value = 0;
    unsigned size = 0;
    if (*name < '1' || *name > '9')
    {
        return -1;
    }
    for (; name[size]; ++size)
    {
        if (size == 9 || name[size] < '0' || name[size] > '9')
        {
            return -1;
        }
        value = value * 10 + (uint32_t)(name[size] - '0');
    }
    *pid = value;
    return 0;
}

static int now_ms(uint64_t* now)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) < 0)
    {
        return -1;
    }
    *now = (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
    return 0;
}

#define SOMEONE UINT32_MAX

static int open_directory(void)
{
    struct stat info;
    if (mkdir(OK_ACCOUNT_LOCK_DIRECTORY, 0700) < 0 && errno != EEXIST)
    {
        return -1;
    }
    int fd = open(OK_ACCOUNT_LOCK_DIRECTORY, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    if (fstat(fd, &info) < 0 || !S_ISDIR(info.st_mode) || info.st_uid || (info.st_mode & 07777) != 0700)
    {
        close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

/* The lowest other live claimant, 0 when there is none. Reads the directory
 * from the start through a fresh descriptor: one call returns its entries as
 * one snapshot, and removals between two calls could hide a claim, so a
 * listing that needs a second call to show an entry says nothing: a claim came
 * meanwhile, and the caller looks again (SOMEONE, no real PID). */
static int other_claim(int directory, uint32_t self, uint32_t* other)
{
    char buffer[LISTING];
    int result = -1;
    *other = 0;
    int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t count;
    do
    {
        count = getdents64(fd, buffer, sizeof(buffer));
    } while (count < 0 && errno == EINTR);
    if (count < 0)
    {
        goto done;
    }
    for (ssize_t at = 0; at < count;)
    {
        const struct dirent* entry = (const struct dirent*)(const void*)(buffer + at);
        uint32_t pid;
        if (!entry->d_reclen)
        {
            errno = EIO;
            goto done;
        }
        at += entry->d_reclen;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
        {
            continue;
        }
        if (claim_pid(entry->d_name, &pid) < 0)
        {
            errno = EIO;
            goto done;
        }
        if (pid == self)
        {
            continue;
        }
        if (kill((pid_t)pid, 0) < 0 && errno == ESRCH)
        {
            if (unlinkat(directory, entry->d_name, 0) < 0 && errno != ENOENT)
            {
                goto done;
            }
            continue;
        }
        if (!*other || pid < *other)
        {
            *other = pid;
        }
    }
    do
    {
        count = getdents64(fd, buffer, sizeof(buffer));
    } while (count < 0 && errno == EINTR);
    if (count > 0)
    {
        *other = SOMEONE;
    }
    result = count < 0 ? -1 : 0;
done:
{
    int saved = errno;
    close(fd);
    errno = saved;
}
    return result;
}

void ok_account_unlock(struct ok_account_lock* lock)
{
    char name[CLAIM_NAME];
    int saved = errno;
    if (lock->directory < 0)
    {
        return;
    }
    claim_name(name, (uint32_t)getpid());
    unlinkat(lock->directory, name, 0);
    close(lock->directory);
    lock->directory = -1;
    errno = saved;
}

void ok_account_lock_keep(struct ok_account_lock* lock)
{
    if (lock->directory >= 0)
    {
        close(lock->directory);
        lock->directory = -1;
    }
}

int ok_account_lock(struct ok_account_lock* lock, uint32_t timeout_ms)
{
    char name[CLAIM_NAME];
    const uint32_t self = (uint32_t)getpid();
    uint64_t start, now;
    int claimed = 0;
    lock->directory = -1;
    if (now_ms(&start) < 0)
    {
        return -1;
    }
    int directory = open_directory();
    if (directory < 0)
    {
        return -1;
    }
    lock->directory = directory;
    claim_name(name, self);
    for (;;)
    {
        uint32_t other;
        if (!claimed)
        {
            int fd = openat(directory, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0)
            {
                goto fail;
            }
            close(fd);
            claimed = 1;
        }
        if (other_claim(directory, self, &other) < 0)
        {
            goto fail;
        }
        if (!other)
        {
            return 0;
        }
        if (other < self)
        {
            if (unlinkat(directory, name, 0) < 0)
            {
                goto fail;
            }
            claimed = 0;
        }
        if (now_ms(&now) < 0)
        {
            goto fail;
        }
        if (now - start >= timeout_ms)
        {
            errno = ETIMEDOUT;
            goto fail;
        }
        const struct timespec pause = {.tv_nsec = POLL_MS * 1000000L};
        nanosleep(&pause, 0);
    }
fail:
    ok_account_unlock(lock);
    return -1;
}
