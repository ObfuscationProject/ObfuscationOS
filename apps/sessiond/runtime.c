#include <ok/dirent.h>
#include "../login/system_users.h"
#include "../seat/seat_text.h"
#include "../session/compositor_protocol.h"
#include "launch.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#ifndef AT_REMOVEDIR
#define AT_REMOVEDIR 0x200
#endif

/* Directories of ended sessions, out of every user's reach. Each entry is a
 * directory: one that lies deeper is moved up here before its parent goes, so
 * no tree is too deep and one step stays small. */
#define RETIRED "/run/sessiond-old"

enum
{
    STEP_MS = 20,
    RETRY_MS = 5000
};

static struct
{
    int fd; /* -1: not open yet */
    int pending;
    uint32_t next;
    uint64_t due;
} retired = {.fd = -1};

void pr_runtime_path(char out[PR_RUNTIME_PATH], uint32_t uid)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "/run/user/");
    text_u64(&t, uid);
    memcpy(out, t.bytes, t.size);
    out[t.size] = 0;
}

int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step)
{
    struct stat st;
    char path[PR_RUNTIME_PATH];
    pr_runtime_path(path, uid);
    *step = "mkdir-run-user";
    if (mkdir("/run/user", 0755) < 0 && errno != EEXIST)
    {
        return -1;
    }
    *step = "mkdir";
    if (mkdir(path, 0700) < 0 && errno != EEXIST)
    {
        return -1;
    }
    *step = "lstat";
    if (lstat(path, &st) < 0)
    {
        return -1;
    }
    if (!S_ISDIR(st.st_mode))
    {
        errno = ENOTDIR;
        return -1;
    }
    *step = "chown";
    if ((st.st_uid != uid || st.st_gid != gid) && chown(path, uid, gid) < 0)
    {
        return -1;
    }
    *step = "chmod";
    if ((st.st_mode & 07777) != 0700 && chmod(path, 0700) < 0)
    {
        return -1;
    }
    return 0;
}

static int display_directory(const char* path, mode_t mode)
{
    struct stat st;
    if (mkdir(path, 0700) < 0 && errno != EEXIST)
    {
        return -1;
    }
    if (lstat(path, &st) < 0)
    {
        return -1;
    }
    if (!S_ISDIR(st.st_mode))
    {
        errno = ENOTDIR;
        return -1;
    }
    if ((st.st_uid != OK_SYSTEM_DISPLAY_UID || st.st_gid != OK_SYSTEM_DISPLAY_UID)
        && chown(path, OK_SYSTEM_DISPLAY_UID, OK_SYSTEM_DISPLAY_UID) < 0)
    {
        return -1;
    }
    return (st.st_mode & 07777) == mode ? 0 : chmod(path, mode);
}

int pr_display_directory(void)
{
    /* Read-only installations can still start a desktop. */
    display_directory("/var/display", 0700);
    return display_directory(CP_DIRECTORY, 0711);
}

static int open_retired(void)
{
    if (retired.fd < 0 && (mkdir(RETIRED, 0700) == 0 || errno == EEXIST))
    {
        retired.fd = open(RETIRED, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    return retired.fd < 0 ? -1 : 0;
}

/* Move a directory here under a name nobody uses. */
static int retire(int from, const char* name)
{
    for (unsigned tries = 0; tries < 64; ++tries)
    {
        struct text_line to;
        text_reset(&to);
        text_u64(&to, retired.next++);
        to.bytes[to.size] = 0;
        if (renameat(from, name, retired.fd, to.bytes) == 0)
        {
            return 0;
        }
        if (errno != EEXIST && errno != ENOTEMPTY)
        {
            return -1;
        }
    }
    return -1;
}

int pr_runtime_remove(uint32_t uid)
{
    char path[PR_RUNTIME_PATH];
    pr_runtime_path(path, uid);
    if (rmdir(path) == 0 || errno == ENOENT)
    {
        return 0;
    }
    if (open_retired() < 0 || retire(AT_FDCWD, path) < 0)
    {
        return -1;
    }
    retired.pending = 1;
    retired.due = 0;
    return 0;
}

static int list(int directory, char* buffer, size_t size, ssize_t* count)
{
    int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    *count = getdents64(fd, buffer, size);
    close(fd);
    return *count < 0 ? -1 : 0;
}

static const char* next_name(const char* buffer, ssize_t count, ssize_t* at)
{
    while (*at < count)
    {
        const struct dirent* entry = (const struct dirent*)(const void*)(buffer + *at);
        if (!entry->d_reclen)
        {
            break;
        }
        *at += entry->d_reclen;
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
        {
            return entry->d_name;
        }
    }
    return 0;
}

/* The user owned it, so nothing here follows a link. A process that still has
 * it open must not add to it. */
static int clear(const char* name)
{
    char buffer[1024];
    ssize_t count, at = 0;
    int directory = openat(retired.fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0)
    {
        return unlinkat(retired.fd, name, 0);
    }
    (void)!fchown(directory, 0, 0);
    int result = fchmod(directory, 0700) < 0 || list(directory, buffer, sizeof(buffer), &count) < 0 ? -1 : 0;
    unsigned seen = 0, removed = 0;
    while (!result && (name = next_name(buffer, count, &at)))
    {
        ++seen;
        removed += unlinkat(directory, name, 0) == 0 || unlinkat(directory, name, AT_REMOVEDIR) == 0
                   || retire(directory, name) == 0;
    }
    close(directory);
    return result || (seen && !removed) ? -1 : 0;
}

void pr_runtime_step(uint64_t now)
{
    char buffer[256];
    ssize_t count, at = 0;
    if (!retired.pending || now < retired.due)
    {
        return;
    }
    retired.due = now + RETRY_MS;
    if (open_retired() < 0 || list(retired.fd, buffer, sizeof(buffer), &count) < 0)
    {
        return;
    }
    const char* name = next_name(buffer, count, &at);
    if (!name)
    {
        retired.pending = 0;
        return;
    }
    if (unlinkat(retired.fd, name, AT_REMOVEDIR) == 0 || clear(name) == 0)
    {
        retired.due = now + STEP_MS;
    }
}

void pr_runtime_resume(void)
{
    retired.pending = 1;
}

uint64_t pr_runtime_due(void)
{
    return retired.pending ? retired.due : UINT64_MAX;
}
