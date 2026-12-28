#include <ok/dirent.h>
#include "../login/system_users.h"
#include "../seat/seat_protocol.h"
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
#define KEPT "/run/sessiond"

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

/* Records for a successor: one short line each, named by the session. */

static int kept = -1;

static int open_kept(void)
{
    if (kept < 0 && (mkdir(KEPT, 0700) == 0 || errno == EEXIST))
    {
        kept = open(KEPT, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    return kept < 0 ? -1 : 0;
}

static int keep(const char* name, const struct text_line* line)
{
    int fd = open_kept() < 0 ? -1 : openat(kept, "new", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return -1;
    }
    int whole = write(fd, line->bytes, line->size) == (ssize_t)line->size;
    close(fd);
    return whole ? renameat(kept, "new", kept, name) : -1;
}

static const char* session_name(struct text_line* name, uint32_t id)
{
    text_reset(name);
    text_u64(name, id);
    name->bytes[name->size] = 0;
    return name->bytes;
}

int pr_keep_session(uint32_t id, uint32_t uid, uint32_t gid, int32_t leader, const char* tty)
{
    struct text_line name, t;
    text_reset(&t);
    text_u64(&t, uid);
    text_add(&t, " ");
    text_u64(&t, gid);
    text_add(&t, " ");
    text_u64(&t, (uint64_t)leader);
    text_add(&t, " ");
    text_add(&t, tty);
    return keep(session_name(&name, id), &t);
}

void pr_forget_session(uint32_t id)
{
    struct text_line name;
    if (open_kept() == 0)
    {
        unlinkat(kept, session_name(&name, id), 0);
    }
}

int pr_keep_power(uint32_t operation)
{
    struct text_line t;
    text_reset(&t);
    text_u64(&t, operation);
    if (operation)
    {
        return keep("power", &t);
    }
    return open_kept() < 0 || (unlinkat(kept, "power", 0) < 0 && errno != ENOENT) ? -1 : 0;
}

static ssize_t load(const char* name, char* out, size_t capacity)
{
    int fd = openat(kept, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t count = read(fd, out, capacity - 1);
    close(fd);
    out[count < 0 ? 0 : count] = 0;
    return count;
}

/* The next field of a line, ended by a space. */
static int take(const char** at, uint64_t* value)
{
    size_t size = 0;
    while ((*at)[size] && (*at)[size] != ' ')
    {
        ++size;
    }
    if (!(*at)[size] || sp_unsigned(*at, size, UINT32_MAX, value) < 0)
    {
        return -1;
    }
    *at += size + 1;
    return 0;
}

uint32_t pr_restore(struct ss_table* table)
{
    char buffer[2048], line[64];
    ssize_t count, at = 0;
    uint64_t operation = 0;
    uint32_t last = table->next_id, owners[4 * SS_SESSIONS];
    unsigned gone = 0;
    const char* name;
    if (open_kept() < 0 || list(kept, buffer, sizeof(buffer), &count) < 0)
    {
        return 0;
    }
    while (gone < sizeof(owners) / sizeof(owners[0]) && (name = next_name(buffer, count, &at)))
    {
        uint64_t id, uid, gid, leader;
        const char* field = line;
        ssize_t size = load(name, line, sizeof(line));
        if (!strcmp(name, "power"))
        {
            if (size <= 0 || sp_unsigned(line, (size_t)size, 16, &operation) < 0)
            {
                operation = 0;
            }
            continue;
        }
        if (sp_unsigned(name, strlen(name), UINT32_MAX, &id) < 0 || !id || size <= 0 || take(&field, &uid) < 0
            || take(&field, &gid) < 0 || take(&field, &leader) < 0)
        {
            unlinkat(kept, name, 0); /* not a whole record */
            continue;
        }
        last = id > last ? (uint32_t)id : last;
        table->next_id = (uint32_t)id - 1;
        if (!leader || getsid((pid_t)leader) != (pid_t)leader || pr_exited((pid_t)leader)
            || !ss_create(table, (uint32_t)uid, (uint32_t)gid, (int32_t)leader, (int32_t)leader, field))
        {
            unlinkat(kept, name, 0);
            owners[gone++] = (uint32_t)uid;
        }
    }
    table->next_id = last;
    while (gone--)
    {
        unsigned i = 0;
        while (i < SS_SESSIONS && !(table->sessions[i].id && table->sessions[i].uid == owners[gone]))
        {
            ++i;
        }
        if (i == SS_SESSIONS)
        {
            pr_runtime_remove(owners[gone]);
        }
    }
    return (uint32_t)operation;
}
