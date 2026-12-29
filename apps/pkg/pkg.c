/* pkg: the ObfuscationOS package manager (decision 0005, docs/PACKAGES.md).
 *
 *   pkg [-R ROOT] [-r REPO] [-K KEYDIR] install NAME[=VERSION] | update | search [TEXT]
 *   pkg [-R ROOT] [-r REPO] [-K KEYDIR] upgrade [NAME]
 *   pkg --records catalog | apply install|upgrade|remove TOKEN... | apply update index
 *   pkg [-R ROOT] rollback NAME
 *   pkg [-R ROOT] remove NAME
 *   pkg [-R ROOT] list | info NAME | verify [NAME] | recover
 *   pkg  -R ROOT  -r REPO [-K KEYDIR] bootstrap [NAME...]
 *   pkg format DEVICE        mke2fs (product features) and e2fsck -fn
 *
 * A repository is a local or HTTP directory with INDEX, INDEX.sig and NAME-VERSION.okpkg
 * files. The index must carry an Ed25519 signature by a key in KEYDIR
 * (default /etc/pkg/keys, never relative to ROOT), name this build's
 * architecture and a serial no older than the newest one this root accepted;
 * a package is trusted only through its size and SHA-256 in that index.
 *
 * Store packages unpack into ROOT/var/pkg/store/NAME/VERSION and become live
 * through the relative symlink NAME/cur; exported commands are symlinks
 * ROOT/usr/pkg/bin/CMD -> ../../../var/pkg/store/NAME/cur/files/bin/CMD.
 * Changing version is one rename of `cur` (the commit point) inside a
 * transaction recorded in ROOT/var/pkg/txn, which `recover` (and every
 * mutating command first) rolls forward or back. The previous version stays
 * unpacked as NAME/prev, so `rollback` needs no repository. System packages
 * (`bootstrap`, the installer) are laid down at their own paths on a fresh
 * root and recorded in ROOT/var/pkg/system.
 *
 * Results are sentences; with `--records` each is one `OK_PKG...` line of
 * KEY=VALUE, whose form other programs may rely on.
 *
 * `--fault STEP` stops the process at a transaction step after syncing, to
 * test recovery (steps: journal staging extracted exports prev serial flip cleanup snapshot). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../lib/startup.h"
#include "../net/net.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <dirent.h>
#include <netproto/netproto.h>
#include <okpkg/okpkg.h>
#include <stdarg.h>
#include <stdio.h> /* rename() only: output never uses stdio */
#include <stdlib.h>
#include <string.h>

#ifndef OKPKG_ARCH
#error "OKPKG_ARCH names the architecture profile this build installs packages for"
#endif

#define PATH_CAPACITY 512
#define LINK_PREFIX "../../../var/pkg/store/"
/* 2025-01-01T00:00:00Z: the volume timestamp `pkg format` uses without a clock. */
#define PROVISIONAL_EPOCH 1735689600u

static const char* root = "";
static const char* repository;
static const char* key_directory = "/etc/pkg/keys";
static const char* fault_step;
static int records; /* --records: one line of KEY=VALUE for each result, for programs */

static int catalog, applying, allow_download;
static const char* reason;

static struct okpkg_manifest manifest_new;
static struct okpkg_manifest manifest_old;
static uint8_t index_hash[32];
static struct okpkg_index index_loaded;

/* ---- utilities ------------------------------------------------------------- */

static struct
{
    int check, fd, failed;
    char path[PATH_CAPACITY];
    char* bytes;
    size_t used, capacity;
} view;

static void emit(int fd, const char* prefix, const char* format, va_list args)
{
    char line[1024];
    size_t used = okpkg_format(line, sizeof(line), "%s", prefix);
    size_t length = okpkg_vformat(line + used, sizeof(line) - used, format, args);
    used = used + length >= sizeof(line) ? sizeof(line) - 1 : used + length;
    if (fd == STDOUT_FILENO && view.check)
    {
        if (view.capacity - view.used < used)
        {
            size_t capacity = view.capacity ? view.capacity * 2 : sizeof(line);
            char* bytes = capacity > view.capacity ? realloc(view.bytes, capacity) : NULL;
            if (!bytes)
            {
                view.failed = 1;
                return;
            }
            view.bytes = bytes;
            view.capacity = capacity;
        }
        memcpy(view.bytes + view.used, line, used);
        view.used += used;
        return;
    }
    const char* p = line;
    while (used)
    {
        ssize_t n = write(fd, p, used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            return;
        }
        p += n;
        used -= (size_t)n;
    }
}

/* stdout lines; the package tools use no stdio (see lib/okpkg/src/text.c). */
static void out(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    emit(STDOUT_FILENO, "", format, args);
    va_end(args);
}

static int complaint(const char* format, va_list args)
{
    emit(STDERR_FILENO, "pkg: error: ", format, args);
    (void)!write(STDERR_FILENO, "\n", 1);
    return -1;
}

static int error(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    int result = complaint(format, args);
    va_end(args);
    return result;
}

static int refuse(const char* code, const char* format, ...)
{
    reason = code;
    va_list args;
    va_start(args, format);
    int result = complaint(format, args);
    va_end(args);
    return result;
}

static int stop_requested(void)
{
    struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
    char byte;
    if (applying && poll(&input, 1, 0) > 0 && (input.revents & POLLIN) && read(input.fd, &byte, 1) == 1 && byte == 'q')
    {
        return refuse("cancel", "stopped before the next transaction");
    }
    return 0;
}

static int rpath(char* result, const char* format, ...);

/* fsync on the target volume commits the durable writer, including /target. */
static int sync_volume(void)
{
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg"))
    {
        return -1;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        return error("open %s for sync: %s", path, strerror(errno));
    }
    int status = fsync(fd);
    int saved = errno;
    if (close(fd))
    {
        return error("close %s after sync: %s", path, strerror(errno));
    }
    if (status && (saved == EINVAL || saved == EOPNOTSUPP || saved == ENOSYS))
    {
        if (rpath(path, "/var/pkg/.commit"))
        {
            return -1;
        }
        fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0 && errno == ENOENT && !rpath(path, "/var/pkg/serial"))
        {
            fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        }
        if (fd < 0)
        {
            return error("open sync marker: %s", strerror(errno));
        }
        status = fsync(fd);
        saved = errno;
        if (close(fd))
        {
            return error("close sync marker: %s", strerror(errno));
        }
    }
    return status ? error("durability uncertain: sync %s: %s", path, strerror(saved)) : 0;
}

static int uncertain;

static int commit(void)
{
    if (sync_volume())
    {
        uncertain = 1;
        return -1;
    }
    return 0;
}

static int fault(const char* step)
{
    if (!fault_step || strcmp(fault_step, step))
    {
        return 0;
    }
    if (commit())
    {
        _exit(1);
    }
    out("OK_PKG_FAULT step=%s\n", step);
    _exit(99);
}

/* ROOT + formatted absolute path. */
static int rpath(char* result, const char* format, ...)
{
    char relative[PATH_CAPACITY];
    va_list args;
    va_start(args, format);
    size_t n = okpkg_vformat(relative, sizeof(relative), format, args);
    va_end(args);
    if (n >= sizeof(relative))
    {
        return error("path too long");
    }
    if (okpkg_format(result, PATH_CAPACITY, "%s%s", root, relative) >= PATH_CAPACITY)
    {
        return error("path too long");
    }
    return 0;
}

/* `directory`/`name`, refusing truncation. */
static int join(char* out, const char* directory, const char* name)
{
    size_t a = strlen(directory), b = strlen(name);
    if (a + 1 + b >= PATH_CAPACITY)
    {
        return error("path too long");
    }
    memcpy(out, directory, a);
    out[a] = '/';
    memcpy(out + a + 1, name, b + 1);
    return 0;
}

static int write_all(int fd, const void* data, size_t size)
{
    const uint8_t* p = data;
    while (size)
    {
        ssize_t n = write(fd, p, size);
        if (n < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return -1;
        }
        if (!n)
        {
            errno = EIO;
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static uint8_t* read_fd(int fd, size_t limit, size_t* size)
{
    size_t capacity = limit < 4096 ? limit + 1 : 4096, used = 0;
    uint8_t* data = malloc(capacity + 1);
    while (data)
    {
        if (used == capacity)
        {
            if (capacity > limit)
            {
                free(data);
                data = NULL;
                errno = EFBIG;
                break;
            }
            capacity = capacity > limit / 2 ? limit + 1 : capacity * 2;
            uint8_t* grown = realloc(data, capacity + 1);
            if (!grown)
            {
                free(data);
                data = NULL;
                break;
            }
            data = grown;
        }
        ssize_t n = read(fd, data + used, capacity - used);
        if (n < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            free(data);
            data = NULL;
            break;
        }
        if (!n)
        {
            break;
        }
        used += (size_t)n;
    }
    if (data && used > limit)
    {
        free(data);
        errno = EFBIG;
        return NULL;
    }
    if (data)
    {
        data[used] = '\0';
        *size = used;
    }
    return data;
}

static uint8_t* read_file(const char* path, size_t limit, size_t* size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return NULL;
    }
    uint8_t* data = read_fd(fd, limit, size);
    int saved = errno;
    close(fd);
    errno = saved;
    return data;
}

/* Write a whole file under a temporary name, fsync it and rename it over
 * `path`: readers see the old or the new contents. */
static int write_atomic(const char* path, const void* data, size_t size, unsigned mode)
{
    char temporary[PATH_CAPACITY];
    if (okpkg_format(temporary, sizeof(temporary), "%s.tmp", path) >= sizeof(temporary))
    {
        return error("path too long");
    }
    unlink(temporary);
    int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0)
    {
        return error("create %s: %s", temporary, strerror(errno));
    }
    int status = write_all(fd, data, size);
    if (!status && fsync(fd))
    {
        uncertain = 1;
        status = -1;
    }
    if (status)
    {
        int saved = errno;
        close(fd);
        return error("write %s: %s", temporary, strerror(saved));
    }
    if (close(fd))
    {
        return error("close %s: %s", temporary, strerror(errno));
    }
    if (rename(temporary, path))
    {
        return error("rename %s: %s", path, strerror(errno));
    }
    return 0;
}

static int read_link(const char* path, char* out, size_t capacity)
{
    ssize_t n = readlink(path, out, capacity - 1);
    if (n < 0)
    {
        return -1;
    }
    if ((size_t)n >= capacity - 1)
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    out[n] = '\0';
    return 0;
}

/* Point the symlink `path` at `target` atomically (temporary link + rename). */
static int set_link(const char* path, const char* target)
{
    char temporary[PATH_CAPACITY];
    if (okpkg_format(temporary, sizeof(temporary), "%s.tmp", path) >= sizeof(temporary))
    {
        return error("path too long");
    }
    unlink(temporary);
    if (symlink(target, temporary))
    {
        return error("symlink %s: %s", temporary, strerror(errno));
    }
    if (rename(temporary, path))
    {
        return error("rename %s: %s", path, strerror(errno));
    }
    return 0;
}

static int clear_link(const char* path)
{
    if (unlink(path) && errno != ENOENT)
    {
        return error("unlink %s: %s", path, strerror(errno));
    }
    return 0;
}

static int exists(const char* path)
{
    char target[PATH_CAPACITY];
    if (!read_link(path, target, sizeof(target)))
    {
        return 1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return errno != ENOENT && errno != ENOTDIR;
    }
    close(fd);
    return 1;
}

enum directory_action
{
    REQUIRE,
    ALLOW_MISSING,
    CLEANUP,
    CREATE
};

/* Check each parent before using it to resolve the next component. */
static int directories(char* path, enum directory_action action)
{
    for (size_t i = strlen(root);; ++i)
    {
        if (path[i] && path[i] != '/')
        {
            continue;
        }
        char end = path[i];
        path[i] = 0;
        const char* part = *path ? path : "/";
        struct stat st;
        int found;
        if (action == CLEANUP)
        {
            /* Any real directory will do. Stat fails on some layouts of older kernels. */
            int fd = open(part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            found = fd >= 0 && !close(fd);
        }
        else
        {
            found = !lstat(part, &st);
        }
        if (!found)
        {
            if (errno == ENOENT && (action == ALLOW_MISSING || action == CLEANUP))
            {
                path[i] = end;
                return 0;
            }
            if (errno != ENOENT || action != CREATE || mkdir(part, 0755))
            {
                return error("directory %s: %s", part, strerror(errno));
            }
        }
        else if (action != CLEANUP && (!S_ISDIR(st.st_mode) || (st.st_mode & 0133) != 0111))
        {
            return error("invalid package directory %s", part);
        }
        path[i] = end;
        if (!end)
        {
            return 0;
        }
    }
}

static int make_directories(const char* relative)
{
    char path[PATH_CAPACITY];
    return rpath(path, "%s", relative) || directories(path, CREATE);
}

/* Writers and privileged readers keep the private lock until exit. Other
 * readers hold a replaceable inode and check it before releasing output. */
static int lock_file(const char* path, int flags, mode_t mode)
{
    int fd = open(path, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, mode);
    struct stat st;
    if (fd < 0 || fstat(fd, &st))
    {
        return -1;
    }
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || (st.st_mode & 07777) != mode
        || ((flags & O_CREAT) && st.st_uid != geteuid()))
    {
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static int lock_packages(int reader)
{
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg") || directories(path, reader ? ALLOW_MISSING : CREATE) || rpath(path, "/var/pkg/.lock"))
    {
        return -1;
    }
    int fd = lock_file(path, reader ? O_RDONLY : O_RDWR | O_CREAT, 0600);
    if (fd >= 0)
    {
        int result = flock(fd, (reader ? LOCK_SH : LOCK_EX) | LOCK_NB);
        if (result || reader)
        {
            return result;
        }
    }
    else if (!reader || (errno != ENOENT && errno != EACCES))
    {
        return -1;
    }
    if (rpath(view.path, "/var/pkg/.readers"))
    {
        return -1;
    }
    if (reader)
    {
        view.check = 1;
        view.fd = lock_file(view.path, O_RDONLY, 0644);
        return view.fd < 0 ? (errno == ENOENT ? 0 : -1) : flock(view.fd, LOCK_SH | LOCK_NB);
    }
    fd = lock_file(view.path, O_RDWR | O_CREAT, 0644);
    if (fd < 0)
    {
        return -1;
    }
    if (!flock(fd, LOCK_EX | LOCK_NB))
    {
        return 0;
    }
    if (errno != EAGAIN && errno != EWOULDBLOCK)
    {
        return -1;
    }
    /* A public flock cannot veto a change. Lock the replacement before
     * exposing it, so old readers discard their now stale answers. */
    if (rpath(path, "/var/pkg/.readers.next") || (unlink(path) && errno != ENOENT))
    {
        return -1;
    }
    fd = lock_file(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    return fd < 0 || flock(fd, LOCK_EX | LOCK_NB) || fchmod(fd, 0644) || rename(path, view.path) ? -1 : 0;
}

static int finish_read(void)
{
    struct stat held, named;
    int same = view.fd < 0 ? lstat(view.path, &named) < 0 && errno == ENOENT
                           : !fstat(view.fd, &held) && !lstat(view.path, &named) && held.st_dev == named.st_dev
                                 && held.st_ino == named.st_ino;
    int result = 0;
    if (!same || view.failed)
    {
        result = error("cannot read a consistent package list");
    }
    else if (write_all(STDOUT_FILENO, view.bytes, view.used))
    {
        result = error("write result: %s", strerror(errno));
    }
    free(view.bytes);
    return result;
}

/* Reserve the fallback flush inode before leaving any work for recovery. */
static int prepare_state(void)
{
    char path[PATH_CAPACITY];
    if (make_directories("/var/pkg") || rpath(path, "/var/pkg/.commit"))
    {
        return -1;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    return fd < 0 || close(fd) ? error("prepare sync marker: %s", strerror(errno)) : 0;
}

struct names
{
    char** items;
    size_t count;
};

static void free_names(struct names* names)
{
    for (size_t i = 0; i < names->count; ++i)
    {
        free(names->items[i]);
    }
    free(names->items);
}

static int compare_names(const void* left, const void* right)
{
    return strcmp(*(char* const*)left, *(char* const*)right);
}

/* Durable directory cursors count live entries. Close before any mutation. */
static int snapshot(const char* path, struct names* names)
{
    *names = (struct names){0};
    DIR* dir = opendir(path);
    if (!dir)
    {
        int saved = errno;
        int result = saved == ENOENT ? 0 : error("open %s: %s", path, strerror(saved));
        errno = saved;
        return result;
    }
    size_t capacity = 0;
    for (;;)
    {
        errno = 0;
        struct dirent* entry = readdir(dir);
        if (!entry)
        {
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
        {
            continue;
        }
        if (names->count == capacity)
        {
            if (capacity > SIZE_MAX / 2 / sizeof(char*))
            {
                errno = ENOMEM;
                break;
            }
            capacity = capacity ? 2 * capacity : 16;
            char** more = realloc(names->items, capacity * sizeof(char*));
            if (!more)
            {
                break;
            }
            names->items = more;
        }
        char* name = strdup(entry->d_name);
        if (!name)
        {
            break;
        }
        names->items[names->count++] = name;
    }
    int saved = errno;
    if (closedir(dir) || saved)
    {
        free_names(names);
        return error("enumerate %s: %s", path, strerror(saved ? saved : errno));
    }
    if (names->count > 1)
    {
        qsort(names->items, names->count, sizeof(char*), compare_names);
    }
    return 0;
}

/* A tree no link names is garbage. Callers that only want the room back ignore
 * the result: a directory that cannot be emptied must not hold up the rest. */
static int remove_tree(const char* path)
{
    /* Unlink never follows a link and needs no allocation metadata. */
    if (!unlink(path) || errno == ENOENT)
    {
        return 0;
    }
    if (errno != EISDIR)
    {
        return error("unlink %s: %s", path, strerror(errno));
    }
    struct names names;
    if (snapshot(path, &names))
    {
        return -1;
    }
    int status = 0;
    for (size_t i = 0; !status && i < names.count; ++i)
    {
        char child[PATH_CAPACITY];
        if (join(child, path, names.items[i]) || remove_tree(child))
        {
            status = -1;
        }
    }
    free_names(&names);
    if (!status && rmdir(path))
    {
        status = error("rmdir %s: %s", path, strerror(errno));
    }
    return status;
}

static void sha256(const uint8_t* data, size_t size, uint8_t digest[32])
{
    struct np_sha256 hash;
    np_sha256_init(&hash);
    np_sha256_update(&hash, data, size);
    np_sha256_final(&hash, digest);
}

/* ---- serial ---------------------------------------------------------------- */

static int stored_serial(uint32_t* result)
{
    char path[PATH_CAPACITY];
    size_t size;
    *result = 0;
    if (rpath(path, "/var/pkg/serial"))
    {
        return -1;
    }
    struct stat st;
    if (lstat(path, &st))
    {
        return errno == ENOENT ? 0 : error("stat %s: %s", path, strerror(errno));
    }
    uint8_t* data = S_ISREG(st.st_mode) ? read_file(path, 11, &size) : NULL;
    if (!data)
    {
        return error("cannot read serial %s", path);
    }
    int valid = size >= 2 && data[size - 1] == '\n' && data[0] != '0';
    uint64_t value = 0;
    for (size_t i = 0; valid && i + 1 < size; ++i)
    {
        valid = data[i] >= '0' && data[i] <= '9';
        value = value * 10 + (unsigned)(data[i] - '0');
    }
    free(data);
    if (!valid || value > UINT32_MAX)
    {
        return error("invalid serial %s", path);
    }
    *result = (uint32_t)value;
    return 0;
}

static char location[PATH_CAPACITY], origin[PATH_CAPACITY];
static int carry_archives(uint32_t seen, char* destination);

static int store_serial(uint32_t serial)
{
    uint32_t seen;
    if (stored_serial(&seen) || serial < seen)
    {
        return error("cannot advance accepted serial");
    }
    if (serial == seen)
    {
        return 0;
    }
    char path[PATH_CAPACITY], text[16];
    /* Local media have no staged HTTP snapshot to carry the payloads. */
    if (!*origin && seen && (rpath(path, "/var/pkg/cache/%u", serial) || carry_archives(seen, path)))
    {
        return -1;
    }
    /* The old identity must survive a cut before the serial rename. */
    if (make_directories("/var/pkg/accepted") || rpath(path, "/var/pkg/accepted/%u", serial)
        || write_atomic(path, index_hash, sizeof(index_hash), 0644) || commit())
    {
        return -1;
    }
    if (rpath(path, "/var/pkg/serial"))
    {
        return -1;
    }
    size_t n = okpkg_format(text, sizeof(text), "%u\n", serial);
    if (write_atomic(path, text, n, 0644) || commit())
    {
        return -1;
    }
    fault("serial");
    return 0;
}

/* ---- repository -------------------------------------------------------------- */

static enum
{
    CACHE_IDLE,
    CACHE_NEW,
    CACHE_REFRESH
} staged;

static int check_space(uint64_t bytes, size_t nodes);

/* The accepted serial selects a complete directory. Unselected trees are private. */
static void clean_unselected(const char* directory)
{
    char cache[PATH_CAPACITY], keep[16];
    struct names names;
    uint32_t seen;
    if (rpath(cache, "%s", directory) || snapshot(cache, &names))
    {
        return;
    }
    if (names.count && !stored_serial(&seen))
    {
        okpkg_format(keep, sizeof(keep), "%u", seen);
        for (size_t i = 0; i < names.count; ++i)
        {
            char path[PATH_CAPACITY];
            if (strcmp(names.items[i], keep) && !join(path, cache, names.items[i]))
            {
                (void)remove_tree(path);
            }
        }
    }
    free_names(&names);
}

static void clean_cache(void)
{
    clean_unselected("/var/pkg/accepted");
    clean_unselected("/var/pkg/cache");
}

static int download(const char* name, char* file, uint64_t size, const uint8_t* hash)
{
    char url[PATH_CAPACITY];
    if (join(url, origin, name) || rpath(file, "/var/pkg/cache/incoming/%s", name)
        || make_directories("/var/pkg/cache/incoming")
        || net_download(url, 0, 60, 600 + size / 1024, file, hash, size, hash != NULL))
    {
        return refuse("network", "download failed: %s", name);
    }
    return 0;
}

static int stage_metadata(const char* name, size_t limit)
{
    char path[PATH_CAPACITY], source[PATH_CAPACITY];
    size_t size;
    if (download(name, source, limit, NULL) || join(path, location, name))
    {
        return -1;
    }
    uint8_t* data = read_file(source, limit, &size);
    if (!data)
    {
        return error("cannot read %s", source);
    }
    int status = write_atomic(path, data, size, 0644);
    free(data);
    return status;
}

static int set_origin(const char* url)
{
    size_t length = strlen(url);
    if (length >= sizeof(origin) || strncmp(url, "http://", 7) || strpbrk(url, "?#\r\n"))
    {
        return error("expected HTTP repository directory");
    }
    memmove(origin, url, length + 1);
    if (origin[length - 1] == '/')
    {
        origin[length - 1] = 0;
    }
    return 0;
}

static int cached_origin(void)
{
    char path[PATH_CAPACITY];
    size_t size;
    if (join(path, location, "origin"))
    {
        return -1;
    }
    uint8_t* url = read_file(path, sizeof(origin) - 1, &size);
    if (!url || strlen((char*)url) != size || set_origin((char*)url))
    {
        free(url);
        return error("bad cached repository origin");
    }
    free(url);
    return 0;
}

static int select_repo(int refresh)
{
    char path[PATH_CAPACITY];
    if (!repository)
    {
        uint32_t seen;
        if (stored_serial(&seen) || rpath(location, "/var/pkg/cache/%u", seen))
        {
            return -1;
        }
        /* Without an origin the directory only holds archives, for a snapshot to come. */
        if (join(path, location, "origin"))
        {
            return -1;
        }
        if (exists(path))
        {
            if (cached_origin())
            {
                return -1;
            }
            repository = refresh ? origin : location;
        }
        else
        {
            if (rpath(location, "/var/pkg/repo"))
            {
                return -1;
            }
            if (refresh)
            {
                return error("first update needs -r http://HOST/PATH");
            }
            repository = location;
        }
    }
    if (strncmp(repository, "http://", 7))
    {
        if (refresh)
        {
            return error("update needs an HTTP repository");
        }
        return 0;
    }
    if (set_origin(repository) || check_space(OKPKG_INDEX_MAX * 2, 8) || prepare_state()
        || make_directories("/var/pkg/cache/new") || rpath(location, "/var/pkg/cache/new")
        || stage_metadata("INDEX", OKPKG_INDEX_MAX) || stage_metadata("INDEX.sig", 512)
        || join(path, location, "origin") || write_atomic(path, origin, strlen(origin), 0644))
    {
        return -1;
    }
    repository = location;
    staged = CACHE_NEW;
    return 0;
}

static int publish_cache(void)
{
    if (!staged)
    {
        return 0;
    }
    if (staged == CACHE_REFRESH)
    {
        /* Both signatures cover identical bytes. Publish the new origin last. */
        static const char* const files[] = {"INDEX", "INDEX.sig", "origin"};
        for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i)
        {
            char source[PATH_CAPACITY], path[PATH_CAPACITY];
            if (rpath(source, "/var/pkg/cache/new/%s", files[i]) || join(path, location, files[i])
                || rename(source, path))
            {
                return error("refresh %s: %s", files[i], strerror(errno));
            }
        }
        staged = CACHE_IDLE;
        return commit();
    }
    char destination[PATH_CAPACITY];
    if (rpath(destination, "/var/pkg/cache/%u", index_loaded.serial) || commit())
    {
        return -1;
    }
    if (rename(location, destination))
    {
        return error("publish snapshot: %s", strerror(errno));
    }
    strcpy(location, destination);
    staged = CACHE_IDLE;
    if (commit())
    {
        return -1;
    }
    fault("snapshot");
    if (store_serial(index_loaded.serial))
    {
        return -1;
    }
    clean_cache();
    return 0;
}

static int compare_accepted(uint32_t serial)
{
    char path[PATH_CAPACITY];
    struct stat st;
    size_t size;
    if (rpath(path, "/var/pkg/accepted/%u", serial))
    {
        return -1;
    }
    if (!lstat(path, &st))
    {
        uint8_t* saved = S_ISREG(st.st_mode) ? read_file(path, sizeof(index_hash), &size) : NULL;
        int same = saved && size == sizeof(index_hash) && !memcmp(saved, index_hash, size);
        free(saved);
        return same ? 0 : error("different index at accepted serial");
    }
    /* Seeds and older installations predate the separate digest. */
    if (errno != ENOENT || rpath(path, "/var/pkg/cache/%u/INDEX", serial))
    {
        return error("cannot check accepted index");
    }
    if (!exists(path) && rpath(path, "/var/pkg/repo/INDEX"))
    {
        return -1;
    }
    if (!exists(path))
    {
        return error("unknown index at accepted serial");
    }
    uint8_t* old = read_file(path, OKPKG_INDEX_MAX, &size);
    if (!old)
    {
        return error("cannot compare current index");
    }
    char header[96];
    size_t length =
        okpkg_format(header, sizeof(header), OKPKG_INDEX_MAGIC "\narch %s\nserial %u\n", OKPKG_ARCH, serial);
    if (size < length || memcmp(old, header, length))
    {
        free(old);
        return error("unknown index at accepted serial");
    }
    uint8_t digest[32];
    sha256(old, size, digest);
    free(old);
    return memcmp(digest, index_hash, sizeof(digest)) ? error("different index at accepted serial") : 0;
}

static uint8_t* read_archive(const char* path, const struct okpkg_index_row* row, int cached)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | (cached ? O_NOFOLLOW | O_NONBLOCK : 0));
    if (fd < 0)
    {
        return NULL;
    }
    size_t size;
    uint8_t* data = read_fd(fd, (size_t)row->size, &size);
    if (data)
    {
        uint8_t digest[32];
        sha256(data, size, digest);
        if (size != row->size || memcmp(digest, row->sha256, 32))
        {
            free(data);
            data = NULL;
        }
        else if (cached && !catalog)
        {
            /* Repair only the cache inode whose bytes we just verified. */
            struct stat st;
            if ((fstat(fd, &st) || (st.st_mode & 07777) != 0644) && fchmod(fd, 0644))
            {
                error("cannot make %s readable: %s", path, strerror(errno));
            }
        }
    }
    close(fd);
    return data;
}

/* Share verified archives while the old serial still selects a complete cache. */
static int carry_archives(uint32_t seen, char* destination)
{
    char source[PATH_CAPACITY], target[PATH_CAPACITY];
    for (size_t i = 0; i < index_loaded.count; ++i)
    {
        const struct okpkg_index_row* row = &index_loaded.rows[i];
        if (rpath(source, "/var/pkg/cache/%u/%s", seen, row->file)
            || (destination && join(target, destination, row->file)))
        {
            return -1;
        }
        /* A fragmented archive can still be read when stat fails. */
        struct stat st;
        if (!destination && !lstat(source, &st) && (!S_ISREG(st.st_mode) || (st.st_mode & 07777) == 0644))
        {
            continue;
        }
        /* What cannot be read is downloaded again when it is needed. */
        uint8_t* data = read_archive(source, row, 1);
        const int intact = data != NULL;
        free(data);
        /* A second name needs no room for a second copy. */
        if (intact && destination && (directories(destination, CREATE) || link(source, target)))
        {
            return error("cannot retain %s: %s", row->file, strerror(errno));
        }
    }
    return 0;
}

static int load_index(int refresh)
{
    if (select_repo(refresh))
    {
        return -1;
    }
    char path[PATH_CAPACITY], key_id[17], expected[17], err[160];
    uint8_t signature[64], public_key[32] = {0};
    size_t index_size, sig_size, key_size;
    if (join(path, repository, "INDEX"))
    {
        return -1;
    }
    uint8_t* index = read_file(path, OKPKG_INDEX_MAX, &index_size);
    if (!index)
    {
        return error("read %s: %s", path, strerror(errno));
    }
    if (join(path, repository, "INDEX.sig"))
    {
        free(index);
        return -1;
    }
    uint8_t* sig = read_file(path, 512, &sig_size);
    if (!sig)
    {
        free(index);
        return refuse("signature", "read %s: %s", path, strerror(errno));
    }
    int status = okpkg_parse_signature((char*)sig, sig_size, key_id, signature);
    free(sig);
    if (status)
    {
        free(index);
        return refuse("signature", "malformed index signature");
    }
    char key_name[24];
    okpkg_format(key_name, sizeof(key_name), "%s.pub", key_id);
    if (join(path, key_directory, key_name))
    {
        free(index);
        return -1;
    }
    uint8_t* key = read_file(path, 128, &key_size);
    if (!key)
    {
        free(index);
        return refuse("signature", "index signed by untrusted key %s", key_id);
    }
    status = key_size < 64 || okpkg_parse_hex((char*)key, 64, public_key)
             || (key_size > 64 && !(key_size == 65 && key[64] == '\n'));
    free(key);
    okpkg_key_id(public_key, expected);
    if (status || strcmp(expected, key_id))
    {
        free(index);
        return refuse("signature", "trusted key %s is malformed", key_id);
    }
    if (okpkg_ed25519_verify(signature, index, index_size, public_key))
    {
        free(index);
        return refuse("signature", "index signature does not verify");
    }
    sha256(index, index_size, index_hash);
    status = okpkg_parse_index((char*)index, index_size, &index_loaded, err, sizeof(err));
    free(index);
    if (status)
    {
        return error("index: %s", err);
    }
    if (strcmp(index_loaded.arch, OKPKG_ARCH))
    {
        return error("index is for %s, this system is %s", index_loaded.arch, OKPKG_ARCH);
    }
    uint32_t seen;
    if (stored_serial(&seen))
    {
        return -1;
    }
    if (index_loaded.serial < seen)
    {
        return error(
            "index serial %u is older than the accepted serial %u (replayed index)",
            index_loaded.serial,
            seen
        );
    }
    if (seen == index_loaded.serial && compare_accepted(seen))
    {
        return -1;
    }
    if (*origin)
    {
        for (size_t i = 0; i < index_loaded.count; ++i)
        {
            if (index_loaded.rows[i].layout != OKPKG_LAYOUT_STORE)
            {
                return error("remote system package");
            }
        }
        if (staged && seen && seen < index_loaded.serial && carry_archives(seen, location))
        {
            return -1;
        }
        if (staged && seen == index_loaded.serial)
        {
            char previous[PATH_CAPACITY];
            if (rpath(previous, "/var/pkg/cache/%u", seen))
            {
                return -1;
            }
            if (exists(previous))
            {
                if (carry_archives(seen, NULL))
                {
                    return -1;
                }
                staged = CACHE_REFRESH;
                strcpy(location, previous);
            }
        }
    }
    return 0;
}

static int search(const char* query)
{
    if (repository && !strncmp(repository, "http://", 7))
    {
        return error("run update before search");
    }
    if (load_index(0))
    {
        return -1;
    }
    for (size_t i = 0; i < index_loaded.count; ++i)
    {
        const struct okpkg_index_row* row = &index_loaded.rows[i];
        if (row->layout == OKPKG_LAYOUT_STORE && strstr(row->name, query))
        {
            if (records)
            {
                out("OK_PKG_SEARCH name=%s version=%s serial=%u\n", row->name, row->version, index_loaded.serial);
            }
            else
            {
                out("%s %s\n", row->name, row->version);
            }
        }
    }
    return 0;
}

static const struct okpkg_index_row* find_row(const char* name, const char* version, enum okpkg_layout layout)
{
    const struct okpkg_index_row* best = NULL;
    for (size_t i = 0; i < index_loaded.count; ++i)
    {
        const struct okpkg_index_row* row = &index_loaded.rows[i];
        if (strcmp(row->name, name) || row->layout != layout)
        {
            continue;
        }
        if (version)
        {
            if (!strcmp(row->version, version))
            {
                return row;
            }
        }
        else if (!best || okpkg_version_compare(row->version, best->version) > 0)
        {
            best = row;
        }
    }
    return best;
}

/* The single-byte staging component is no longer than any version. */
static int check_paths(const struct okpkg_manifest* manifest)
{
    char base[PATH_CAPACITY];
    size_t prefix = strlen(root);
    if (manifest->layout == OKPKG_LAYOUT_STORE)
    {
        if (rpath(base, "/var/pkg/store/%s/%s/files", manifest->name, manifest->version))
        {
            return -1;
        }
        prefix = strlen(base);
    }
    for (size_t i = 0; i < manifest->count; ++i)
    {
        if (prefix + 1 + strlen(manifest->entries[i].path) > 255)
        {
            return error("package path exceeds 255 bytes under this root");
        }
    }
    return 0;
}

/* Read a package named by the verified index and check it completely. The
 * caller frees *blob; the manifest text is blob + *text_offset. */
static int fetch(
    const struct okpkg_index_row* row,
    struct okpkg_manifest* manifest,
    uint8_t** blob,
    const uint8_t** payload,
    size_t* text_offset,
    size_t* text_size
)
{
    char path[PATH_CAPACITY], err[160];
    if (join(path, repository, row->file))
    {
        return -1;
    }
    uint8_t* data = read_archive(path, row, *origin != 0);
    char incoming[PATH_CAPACITY];
    if (!data && *origin)
    {
        if (rpath(incoming, "/var/pkg/repo/%s", row->file))
        {
            return -1;
        }
        data = read_archive(incoming, row, 0);
    }
    int remote = *origin && !data;
    if (remote)
    {
        if (catalog)
        {
            return 1; /* A listing never downloads a missing archive. */
        }
        if (applying)
        {
            if (!allow_download)
            {
                return refuse("changed", "archive no longer cached");
            }
            out("OK_PKG_PROGRESS phase=download name=%s\n", row->name);
        }
        if (check_space(row->size, 2) || download(row->file, incoming, row->size, row->sha256))
        {
            return -1;
        }
        data = read_archive(incoming, row, 0);
    }
    if (!data)
    {
        return refuse("archive", "%s missing or differs from the signed index (size or SHA-256)", row->file);
    }
    if (okpkg_parse_package(data, (size_t)row->size, manifest, payload, text_offset, text_size, err, sizeof(err)))
    {
        free(data);
        return error("%s: %s", row->file, err);
    }
    if (strcmp(manifest->name, row->name) || strcmp(manifest->version, row->version)
        || strcmp(manifest->arch, OKPKG_ARCH) || manifest->layout != row->layout)
    {
        free(data);
        return error("%s: manifest identity differs from the index", row->file);
    }
    if (check_paths(manifest))
    {
        free(data);
        return -1;
    }
    if (remote && (chmod(incoming, 0644) || rename(incoming, path) || commit()))
    {
        free(data);
        return error("cannot cache %s", row->file);
    }
    *blob = data;
    return 0;
}

/* ---- installed state -------------------------------------------------------- */

static int current_link(const char* name, const char* which, char* version, size_t capacity)
{
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg/store/%s", name) || directories(path, CLEANUP)
        || rpath(path, "/var/pkg/store/%s/%s", name, which))
    {
        return -1;
    }
    if (read_link(path, version, capacity))
    {
        if (errno != ENOENT)
        {
            return error("readlink %s: %s", path, strerror(errno));
        }
        okpkg_format(version, capacity, "-");
        return 0;
    }
    struct stat st;
    if (okpkg_check_version(version) || rpath(path, "/var/pkg/store/%s/%s", name, version) || lstat(path, &st)
        || !S_ISDIR(st.st_mode))
    {
        return error("%s/%s points at an invalid generation", name, which);
    }
    return 0;
}

/* The signed index has no descriptions. Use the archive only after the
 * usual checks, and the producer label only for its exact manifest. */
static char* licenses;
static char installed_license[121];

static void hex_text(char* result, const uint8_t* bytes, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < size; ++i)
    {
        *result++ = digits[bytes[i] >> 4];
        *result++ = digits[bytes[i] & 15];
    }
    *result = 0;
}

static void license_for(char label[121], const uint8_t* text, size_t size)
{
    uint8_t digest[32];
    char key[65];
    *label = 0;
    sha256(text, size, digest);
    hex_text(key, digest, sizeof(digest));
    for (const char* at = licenses; at && *at;)
    {
        const char* end = strchr(at, '\n');
        if (!end)
        {
            break;
        }
        if (end - at > 65 && end - at <= 185 && at[64] == ' ' && !memcmp(at, key, 64))
        {
            size_t length = (size_t)(end - at) - 65;
            memcpy(label, at + 65, length);
            label[length] = 0;
            return;
        }
        at = end + 1;
    }
}

static int load_installed(const char* name, const char* version, struct okpkg_manifest* manifest)
{
    char path[PATH_CAPACITY], err[160];
    size_t size;
    if (rpath(path, "/var/pkg/store/%s/%s/info", name, version))
    {
        return -1;
    }
    struct stat st;
    if (lstat(path, &st) || !S_ISREG(st.st_mode))
    {
        return error("bad manifest %s", path);
    }
    uint8_t* text = read_file(path, OKPKG_MANIFEST_MAX, &size);
    if (!text)
    {
        return error("read %s: %s", path, strerror(errno));
    }
    if (catalog)
    {
        license_for(installed_license, text, size);
    }
    int status = okpkg_decode_manifest((char*)text, size, manifest, err, sizeof(err));
    free(text);
    if (status)
    {
        return error("%s: %s", path, err);
    }
    if (strcmp(manifest->name, name) || strcmp(manifest->version, version) || strcmp(manifest->arch, OKPKG_ARCH)
        || manifest->layout != OKPKG_LAYOUT_STORE)
    {
        return error("%s: identity differs from its location", path);
    }
    return 0;
}

static int check_activation(const struct okpkg_manifest* manifest)
{
    char err[160];
    return okpkg_check_activation(manifest, err, sizeof(err)) ? error("%s: %s", manifest->name, err) : 0;
}

static void export_target(char* out, size_t capacity, const char* name, const char* command)
{
    okpkg_format(out, capacity, LINK_PREFIX "%s/cur/files/bin/%s", name, command);
}

/* The package owning an export link, or "" for a foreign entry. */
static void export_owner(const char* link, char* owner, size_t capacity)
{
    owner[0] = '\0';
    size_t prefix = strlen(LINK_PREFIX);
    if (strncmp(link, LINK_PREFIX, prefix))
    {
        return;
    }
    const char* slash = strchr(link + prefix, '/');
    if (!slash || strncmp(slash, "/cur/files/bin/", 15))
    {
        return;
    }
    size_t length = (size_t)(slash - (link + prefix));
    if (length >= capacity)
    {
        return;
    }
    memcpy(owner, link + prefix, length);
    owner[length] = '\0';
}

/* Bare names in oksh resolve builtins and /bin before package commands. */
static int check_command(const char* command)
{
    static const char* const builtins[] = {"cd", "exit", "echo", "help", "jobs", "fg", "bg"};
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i)
    {
        if (!strcmp(command, builtins[i]))
        {
            return error("%s is an oksh builtin", command);
        }
    }
    char path[PATH_CAPACITY];
    struct stat st;
    if (rpath(path, "/bin/%s", command) || !lstat(path, &st) || errno != ENOENT)
    {
        return error("cannot export %s over a system command", command);
    }
    return 0;
}

static int check_export_directory(enum directory_action action)
{
    char path[PATH_CAPACITY];
    struct names entries;
    if (rpath(path, "/usr/pkg/bin") || directories(path, action) || snapshot(path, &entries))
    {
        return -1;
    }
    free_names(&entries);
    return 0;
}

static int for_each_installed(int (*visit)(const char* name, void* context), void* context);

/* A desktop file may be ordinary upstream data. Only declarations reserve IDs. */
static int declares_launcher(const struct okpkg_manifest* m, const struct okpkg_entry* e, const uint8_t* payload)
{
    struct okpkg_launcher app;
    if (e->kind != OKPKG_FILE || e->size > OKPKG_LAUNCHER_MAX)
    {
        return 0;
    }
    if (payload)
    {
        return !okpkg_parse_launcher(m, e, payload + e->offset, &app);
    }
    char path[PATH_CAPACITY];
    struct stat st;
    if (rpath(path, "/var/pkg/store/%s/%s/files/%s", m->name, m->version, e->path) || lstat(path, &st)
        || !S_ISREG(st.st_mode))
    {
        return 0;
    }
    size_t size;
    uint8_t digest[32];
    uint8_t* data = read_file(path, OKPKG_LAUNCHER_MAX, &size);
    if (data)
    {
        sha256(data, size, digest);
    }
    int valid = data && size == e->size && !memcmp(digest, e->sha256, sizeof(digest))
                && !okpkg_parse_launcher(m, e, data, &app);
    free(data);
    return valid;
}

static const struct okpkg_entry* manifest_entry(const struct okpkg_manifest* m, const char* path)
{
    for (size_t i = 0; m && i < m->count; ++i)
    {
        if (!strcmp(m->entries[i].path, path))
        {
            return &m->entries[i];
        }
    }
    return NULL;
}

struct launchers
{
    const char* owner;
    const char* paths[OKPKG_ENTRIES_MAX];
    size_t count;
};

static int launcher_owner(const char* name, void* context)
{
    const struct launchers* added = context;
    char cur[32];
    if (!strcmp(name, added->owner) || current_link(name, "cur", cur, sizeof(cur)) || !strcmp(cur, "-")
        || load_installed(name, cur, &manifest_old) || okpkg_check_activation(&manifest_old, NULL, 0))
    {
        return 0;
    }
    for (size_t i = 0; i < added->count; ++i)
    {
        const struct okpkg_entry* e = manifest_entry(&manifest_old, added->paths[i]);
        if (e && declares_launcher(&manifest_old, e, NULL))
        {
            return refuse("launcher", "launcher %s already belongs to package %s", okpkg_launcher_file(e->path), name);
        }
    }
    return 0;
}

static int check_export_conflicts(const struct okpkg_manifest* manifest, const struct okpkg_manifest* live)
{
    if (check_export_directory(ALLOW_MISSING))
    {
        return -1;
    }
    for (size_t i = 0; i < manifest->count; ++i)
    {
        const struct okpkg_entry* entry = &manifest->entries[i];
        if (!entry->exported)
        {
            continue;
        }
        char path[PATH_CAPACITY], link[PATH_CAPACITY], owner[OKPKG_NAME_MAX + 1];
        const struct okpkg_entry* old = manifest_entry(live, entry->path);
        if ((!old || !old->exported) && check_command(entry->path + 4))
        {
            return -1;
        }
        if (rpath(path, "/usr/pkg/%s", entry->path))
        {
            return -1;
        }
        if (read_link(path, link, sizeof(link)))
        {
            if (exists(path))
            {
                return error("/usr/pkg/%s exists and is not a package export", entry->path);
            }
            continue;
        }
        export_owner(link, owner, sizeof(owner));
        char target[PATH_CAPACITY];
        export_target(target, sizeof(target), manifest->name, entry->path + 4);
        if (strcmp(link, target))
        {
            return error("/usr/pkg/%s is exported by %s", entry->path, owner[0] ? owner : "a foreign link");
        }
    }
    return 0;
}

/* The writer lock covers the check through publication of cur. */
static int check_conflicts(const struct okpkg_manifest* incoming, const char* cur, const uint8_t* payload)
{
    const struct okpkg_manifest* live = NULL;
    if (strcmp(cur, "-"))
    {
        if (load_installed(incoming->name, cur, &manifest_old))
        {
            return -1;
        }
        live = &manifest_old;
    }
    if (check_export_conflicts(incoming, live))
    {
        return -1;
    }
    struct launchers added = {.owner = incoming->name};
    for (size_t i = 0; i < incoming->count; ++i)
    {
        const struct okpkg_entry* e = &incoming->entries[i];
        const char* file = okpkg_launcher_file(e->path);
        if (!file || !declares_launcher(incoming, e, payload))
        {
            continue;
        }
        const struct okpkg_entry* old = manifest_entry(live, e->path);
        if (old && declares_launcher(live, old, NULL))
        {
            continue;
        }
        char path[PATH_CAPACITY];
        struct stat st;
        if (rpath(path, "/usr/share/applications/%s", file) || !lstat(path, &st) || errno != ENOENT)
        {
            return refuse("launcher", "launcher %s conflicts with the system image", file);
        }
        added.paths[added.count++] = e->path;
    }
    return added.count ? for_each_installed(launcher_owner, &added) : 0;
}

static int add_exports(const struct okpkg_manifest* manifest)
{
    int ready = 0;
    for (size_t i = 0; i < manifest->count; ++i)
    {
        const struct okpkg_entry* entry = &manifest->entries[i];
        if (!entry->exported)
        {
            continue;
        }
        char path[PATH_CAPACITY], link[PATH_CAPACITY], target[PATH_CAPACITY];
        if (rpath(path, "/usr/pkg/%s", entry->path))
        {
            return -1;
        }
        export_target(target, sizeof(target), manifest->name, entry->path + 4);
        if (!read_link(path, link, sizeof(link)) && !strcmp(link, target))
        {
            continue;
        }
        if (!ready && make_directories("/usr/pkg/bin"))
        {
            return -1;
        }
        ready = 1;
        /* Every sibling name, including CMD.tmp, may be another export. */
        if (symlink(target, path))
        {
            return error("create export %s: %s", path, strerror(errno));
        }
    }
    return 0;
}

/* Remove the exports of `name` that `keep` (NULL: none) does not export. */
static int prune_exports(const char* name, const struct okpkg_manifest* keep)
{
    char directory_path[PATH_CAPACITY];
    if (rpath(directory_path, "/usr/pkg/bin") || directories(directory_path, CLEANUP))
    {
        return -1;
    }
    struct names names;
    if (snapshot(directory_path, &names))
    {
        return -1;
    }
    int status = 0;
    for (size_t j = 0; !status && j < names.count; ++j)
    {
        const char* command = names.items[j];
        char path[PATH_CAPACITY], link[PATH_CAPACITY], owner[OKPKG_NAME_MAX + 1], exported[PATH_CAPACITY];
        if (strlen(command) > OKPKG_NAME_MAX)
        {
            continue;
        }
        if (join(path, directory_path, command))
        {
            status = -1;
            break;
        }
        if (read_link(path, link, sizeof(link)))
        {
            /* Neither a file nor an overlong link is an export. */
            if (errno != EINVAL && errno != ENOENT && errno != ENAMETOOLONG)
            {
                status = error("readlink %s: %s", path, strerror(errno));
            }
            continue;
        }
        export_owner(link, owner, sizeof(owner));
        char target[PATH_CAPACITY];
        export_target(target, sizeof(target), name, command);
        if (strcmp(owner, name) || strcmp(link, target))
        {
            continue;
        }
        int kept = 0;
        okpkg_format(exported, sizeof(exported), "bin/%s", command);
        for (size_t i = 0; keep && i < keep->count; ++i)
        {
            if (keep->entries[i].exported && !strcmp(keep->entries[i].path, exported))
            {
                kept = 1;
            }
        }
        if (!kept && unlink(path))
        {
            status = error("unlink %s: %s", path, strerror(errno));
        }
    }
    free_names(&names);
    return status;
}

/* Remove everything but cur, prev and the versions they name. */
static int collect_garbage(const char* name)
{
    char directory_path[PATH_CAPACITY], cur[32], prev[32];
    if (current_link(name, "cur", cur, sizeof(cur)) || current_link(name, "prev", prev, sizeof(prev)))
    {
        return -1;
    }
    if (rpath(directory_path, "/var/pkg/store/%s", name))
    {
        return -1;
    }
    struct names names;
    if (snapshot(directory_path, &names))
    {
        return -1;
    }
    int status = 0;
    for (size_t i = 0; i < names.count; ++i)
    {
        const char* d = names.items[i];
        if (!strcmp(d, "cur") || !strcmp(d, "prev") || !strcmp(d, cur) || !strcmp(d, prev))
        {
            continue;
        }
        char path[PATH_CAPACITY];
        if (join(path, directory_path, d) || remove_tree(path))
        {
            status = -1;
        }
    }
    free_names(&names);
    return status;
}

struct verification
{
    size_t checked;
    int unreadable;
    int bad;
};

static int verify_tree(const struct okpkg_manifest* manifest, char* base, struct verification* result);

static int verify_generation(const struct okpkg_manifest* manifest)
{
    char base[PATH_CAPACITY];
    struct verification result = {0};
    if (rpath(base, "/var/pkg/store/%s/%s/files", manifest->name, manifest->version)
        || verify_tree(manifest, base, &result) || result.unreadable)
    {
        return error("damaged generation %s %s", manifest->name, manifest->version);
    }
    return 0;
}

/* ---- transactions ----------------------------------------------------------- */

struct transaction
{
    char op[8];
    char name[OKPKG_NAME_MAX + 1];
    char from[32], to[32], prev_before[32], prev_after[32];
    int fresh;
    int legacy;
};

static int valid_transaction(const struct transaction* t)
{
    int removal = !strcmp(t->op, "remove");
    if (okpkg_check_name(t->name) || (!removal && strcmp(t->op, "switch")) || (!strcmp(t->from, t->to))
        || (strcmp(t->from, "-") && okpkg_check_version(t->from))
        || (removal ? strcmp(t->to, "-") : okpkg_check_version(t->to))
        || (strcmp(t->prev_before, "-") && okpkg_check_version(t->prev_before))
        || strcmp(t->prev_after, removal ? "-" : t->from) || (t->fresh && (removal || !strcmp(t->to, t->prev_before)))
        || (!removal && strcmp(t->prev_before, "-") && (!strcmp(t->from, "-") || !strcmp(t->prev_before, t->from))))
    {
        return 0;
    }
    return 1;
}

enum
{
    SLOT_FLAG = sizeof("OKPKGTXN 2\n") - 1,
    SLOT_BODY = SLOT_FLAG + 1,
    SLOT_SIZE = 256
};

/* No allocation, even for the directory entry. The flag commits a flushed body. */
static int update_slot(const char* path, const char* record)
{
    int fd = open(path, O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return error("open transaction: %s", strerror(errno));
    }
    /* A prior process may have stopped just after clearing the flag. */
    int failed = commit();
    if (!failed && record)
    {
        failed =
            lseek(fd, SLOT_BODY, SEEK_SET) < 0 || write_all(fd, record + SLOT_BODY, SLOT_SIZE - SLOT_BODY) || commit();
    }
    if (!failed)
    {
        failed = lseek(fd, SLOT_FLAG, SEEK_SET) < 0 || write_all(fd, record ? "+" : "-", 1);
    }
    if (close(fd) || failed)
    {
        return error("update transaction: %s", strerror(errno));
    }
    return commit();
}

static int write_transaction(const struct transaction* t)
{
    char path[PATH_CAPACITY], text[SLOT_SIZE] = {0};
    if (!valid_transaction(t))
    {
        return error("invalid transaction for %s", t->name);
    }
    /* Backward recovery needs the export set of the live generation. */
    if (!strcmp(t->op, "switch") && strcmp(t->from, "-") && load_installed(t->name, t->from, &manifest_old))
    {
        return -1;
    }
    if (prepare_state() || rpath(path, "/var/pkg/txn"))
    {
        return -1;
    }
    size_t n = okpkg_format(
        text,
        sizeof(text),
        "OKPKGTXN 2\n+op %s\nname %s\nfrom %s\nto %s\nprev-before %s\nprev-after %s\nfresh %d\nend\n",
        t->op,
        t->name,
        t->from,
        t->to,
        t->prev_before,
        t->prev_after,
        t->fresh
    );
    if (n >= sizeof(text))
    {
        return error("transaction exceeds slot");
    }
    struct stat st;
    if (!lstat(path, &st))
    {
        return update_slot(path, text);
    }
    /* Readers check the slot, and any user may read package state. */
    if (errno != ENOENT || write_atomic(path, text, sizeof(text), 0644))
    {
        return -1;
    }
    return commit();
}

static int clear_transaction(const struct transaction* t)
{
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg/txn"))
    {
        return -1;
    }
    if (t->legacy)
    {
        return commit() || clear_link(path) || commit();
    }
    return update_slot(path, NULL);
}

static int read_transaction(struct transaction* t, int* present)
{
    char path[PATH_CAPACITY];
    size_t size;
    memset(t, 0, sizeof(*t));
    *present = 0;
    if (rpath(path, "/var/pkg/txn"))
    {
        return -1;
    }
    struct stat st;
    if (lstat(path, &st))
    {
        return errno == ENOENT ? 0 : error("stat %s: %s", path, strerror(errno));
    }
    uint8_t* data = S_ISREG(st.st_mode) ? read_file(path, 1024, &size) : NULL;
    if (!data)
    {
        return error("cannot read transaction %s", path);
    }
    t->legacy = size >= SLOT_FLAG && !memcmp(data, "OKPKGTXN 1\n", SLOT_FLAG);
    if (!t->legacy)
    {
        if (size != SLOT_SIZE || memcmp(data, "OKPKGTXN 2\n", SLOT_FLAG) || (st.st_mode & 0022) || st.st_nlink != 1
            || (data[SLOT_FLAG] != '+' && data[SLOT_FLAG] != '-'))
        {
            free(data);
            return error("invalid transaction slot %s", path);
        }
        if (data[SLOT_FLAG] == '-')
        {
            free(data);
            return 0;
        }
        while (size && !data[size - 1])
        {
            --size;
        }
    }
    *present = 1;
    static const char* const keys[] = {"op", "name", "from", "to", "prev-before", "prev-after", "fresh"};
    char* fields[] = {t->op, t->name, t->from, t->to, t->prev_before, t->prev_after, NULL};
    const size_t capacities[] = {
        sizeof(t->op),
        sizeof(t->name),
        sizeof(t->from),
        sizeof(t->to),
        sizeof(t->prev_before),
        sizeof(t->prev_after),
        2
    };
    char fresh[2] = "";
    fields[6] = fresh;
    int matched = !memchr(data, 0, size);
    char* line = (char*)data + (t->legacy ? SLOT_FLAG : SLOT_BODY);
    for (size_t k = 0; matched && k < 7; ++k)
    {
        size_t key = strlen(keys[k]);
        char* end = strchr(line, '\n');
        size_t length = end ? (size_t)(end - line) : 0;
        if (!end || length <= key + 1 || strncmp(line, keys[k], key) || line[key] != ' '
            || length - key - 1 >= capacities[k])
        {
            matched = 0;
            break;
        }
        memcpy(fields[k], line + key + 1, length - key - 1);
        fields[k][length - key - 1] = '\0';
        line = end + 1;
    }
    matched = matched && !strcmp(line, "end\n") && (fresh[0] == '0' || fresh[0] == '1');
    t->fresh = fresh[0] == '1';
    free(data);
    if (!matched || !valid_transaction(t))
    {
        return error("transaction record is malformed; inspect %s", path);
    }
    return 0;
}

static int point(const char* name, const char* which, const char* version)
{
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg/store/%s/%s", name, which))
    {
        return -1;
    }
    char current[32], temporary[PATH_CAPACITY];
    if (current_link(name, which, current, sizeof(current))
        || rpath(temporary, "/var/pkg/store/%s/%s.tmp", name, which))
    {
        return -1;
    }
    (void)remove_tree(temporary);
    if (!strcmp(current, version))
    {
        return 0;
    }
    return strcmp(version, "-") ? set_link(path, version) : clear_link(path);
}

/* Reserve the replacement without losing the only link to the old prev. */
static int prepare_previous(const struct transaction* t)
{
    if (!strcmp(t->prev_before, "-"))
    {
        return point(t->name, "prev", t->prev_after);
    }
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg/store/%s/prev.tmp", t->name) || clear_link(path))
    {
        return -1;
    }
    return symlink(t->prev_after, path) ? error("prepare prev: %s", strerror(errno)) : 0;
}

static int publish_previous(const struct transaction* t)
{
    char previous[32], prepared[32], path[PATH_CAPACITY], temporary[PATH_CAPACITY];
    if (current_link(t->name, "prev", previous, sizeof(previous)))
    {
        return -1;
    }
    if (!strcmp(previous, t->prev_after))
    {
        return 0;
    }
    if (current_link(t->name, "prev.tmp", prepared, sizeof(prepared)) || strcmp(prepared, t->prev_after)
        || rpath(path, "/var/pkg/store/%s/prev", t->name) || rpath(temporary, "/var/pkg/store/%s/prev.tmp", t->name))
    {
        return error("invalid prepared prev for %s", t->name);
    }
    return rename(temporary, path) ? error("publish prev: %s", strerror(errno)) : 0;
}

/* A damaged program is for verify to report. It cannot repair itself, so it
 * must not hold up every other package and the boot. */
static int settle_exports(const char* name, const char* version)
{
    const struct okpkg_manifest* live = NULL;
    if (strcmp(version, "-"))
    {
        /* Without the manifest, stale commands wait for the next switch or removal. */
        if (load_installed(name, version, &manifest_old))
        {
            return 0;
        }
        live = &manifest_old;
        /* Installing the same version again restores what cannot be created now. */
        (void)add_exports(live);
    }
    return prune_exports(name, live);
}

/* After the commit point: prune exports, drop old versions, end. */
static int finish_switch(const struct transaction* t)
{
    if (publish_previous(t) || settle_exports(t->name, t->to))
    {
        return -1;
    }
    (void)collect_garbage(t->name);
    fault("cleanup");
    return clear_transaction(t);
}

/* Before the commit point: restore cur/prev, drop what the switch added. */
static int undo_switch(const struct transaction* t)
{
    if (point(t->name, "cur", t->from) || point(t->name, "prev", t->prev_before) || settle_exports(t->name, t->from))
    {
        return -1;
    }
    if (strcmp(t->from, "-"))
    {
        (void)collect_garbage(t->name);
    }
    else
    {
        char path[PATH_CAPACITY];
        if (rpath(path, "/var/pkg/store/%s", t->name))
        {
            return -1;
        }
        (void)remove_tree(path);
    }
    return clear_transaction(t);
}

static int finish_remove(const struct transaction* t)
{
    const char* name = t->name;
    char path[PATH_CAPACITY];
    if (point(name, "cur", "-") || commit() || prune_exports(name, NULL) || point(name, "prev", "-"))
    {
        return -1;
    }
    if (rpath(path, "/var/pkg/store/%s", name))
    {
        return -1;
    }
    (void)remove_tree(path);
    return clear_transaction(t);
}

static int recover(int verbose)
{
    struct transaction t;
    int present;
    uint32_t seen;
    if (stored_serial(&seen) || read_transaction(&t, &present))
    {
        return -1;
    }
#if OK_STARTUP_TRACE
    if (verbose)
    {
        STARTUP("pkg", present ? "journal" : "clean");
    }
#endif
    clean_cache();
    static const char* const temporary[] = {"/var/pkg/txn.tmp", "/var/pkg/serial.tmp"};
    char path[PATH_CAPACITY];
    for (size_t i = 0; i < sizeof(temporary) / sizeof(temporary[0]); ++i)
    {
        if (rpath(path, "%s", temporary[i]))
        {
            return -1;
        }
        (void)remove_tree(path);
    }
    if (!present)
    {
        if (verbose)
        {
            struct stat st;
            if (rpath(path, seen ? "/var/pkg/serial" : "/var/pkg/.commit"))
            {
                return -1;
            }
            if (!lstat(path, &st))
            {
                if (commit())
                {
                    return -1;
                }
            }
            else if (errno != ENOENT)
            {
                return error("stat %s: %s", path, strerror(errno));
            }
            if (records)
            {
                out("OK_PKG op=recover state=clean\n");
            }
            else
            {
                out("Nothing to recover.\n");
            }
        }
        return 0;
    }
    char cur[32], prev[32];
    if (current_link(t.name, "cur", cur, sizeof(cur)) || current_link(t.name, "prev", prev, sizeof(prev)))
    {
        return -1;
    }
    /* Early removals omitted prev. current_link already checked its target. */
    if (t.legacy && !strcmp(t.op, "remove") && !strcmp(t.prev_before, "-"))
    {
        strcpy(t.prev_before, prev);
    }
    if ((strcmp(cur, t.from) && strcmp(cur, t.to)) || (strcmp(prev, t.prev_before) && strcmp(prev, t.prev_after)))
    {
        return error("generation links disagree with transaction for %s", t.name);
    }
    if (!strcmp(t.op, "remove"))
    {
        if (finish_remove(&t))
        {
            return -1;
        }
        if (records)
        {
            out("OK_PKG op=recover action=forward txn=remove name=%s\n", t.name);
        }
        else
        {
            out("Finished removing %s.\n", t.name);
        }
        return 0;
    }
    if (!strcmp(cur, t.to))
    {
        if (finish_switch(&t))
        {
            return -1;
        }
        if (records)
        {
            out("OK_PKG op=recover action=forward txn=switch name=%s version=%s\n", t.name, t.to);
        }
        else
        {
            out("Finished the interrupted change: %s is now %s.\n", t.name, t.to);
        }
    }
    else
    {
        if (undo_switch(&t))
        {
            return -1;
        }
        if (records)
        {
            out("OK_PKG op=recover action=back txn=switch name=%s version=%s\n", t.name, t.from);
        }
        else
        {
            if (strcmp(t.from, "-"))
            {
                out("Undid the interrupted change: %s stays at %s.\n", t.name, t.from);
            }
            else
            {
                out("Undid the interrupted installation of %s.\n", t.name);
            }
        }
    }
    return 0;
}

/* An export spans the cur rename. It may be absent on one side, never private. */
static int check_public_paths(const struct okpkg_manifest* source, const struct okpkg_manifest* other)
{
    for (size_t i = 0; i < source->count; ++i)
    {
        const struct okpkg_entry* entry = &source->entries[i];
        if (!entry->exported)
        {
            continue;
        }
        size_t j = 0;
        while (j < other->count && strcmp(entry->path, other->entries[j].path))
        {
            ++j;
        }
        if (j < other->count && other->entries[j].exported)
        {
            continue;
        }
        char path[PATH_CAPACITY];
        struct stat st;
        if (rpath(path, "/var/pkg/store/%s/%s/files/%s", other->name, other->version, entry->path) || !lstat(path, &st)
            || errno != ENOENT)
        {
            return error("%s is private in %s %s", entry->path, other->name, other->version);
        }
    }
    return 0;
}

/* Refused before the commit point. After a failed flush only recovery may judge the disk. */
static int abandon_switch(const struct transaction* t)
{
    return uncertain || undo_switch(t) ? error("incomplete cleanup, run pkg recover") : -1;
}

static int run_switch(const struct transaction* t, const struct okpkg_manifest* target, uint32_t serial)
{
    if (strcmp(t->from, "-")
        && (check_public_paths(target, &manifest_old) || check_public_paths(&manifest_old, target)))
    {
        return abandon_switch(t);
    }
    if (add_exports(target))
    {
        return abandon_switch(t);
    }
    fault("exports");
    if (prepare_previous(t))
    {
        return abandon_switch(t);
    }
    fault("prev");
    if (commit() || (serial && store_serial(serial)))
    {
        return abandon_switch(t);
    }
    if (point(t->name, "cur", t->to))
    {
        return abandon_switch(t); /* the commit point */
    }
    if (commit())
    {
        return -1;
    }
    fault("flip");
    return finish_switch(t);
}

/* ---- unpacking ---------------------------------------------------------------- */

static int lay_down(const struct okpkg_manifest* manifest, const uint8_t* payload, const char* base, int system)
{
    for (size_t i = 0; i < manifest->count; ++i)
    {
        const struct okpkg_entry* entry = &manifest->entries[i];
        char path[PATH_CAPACITY];
        if (join(path, base, entry->path))
        {
            return -1;
        }
        if (entry->kind == OKPKG_DIR)
        {
            if (mkdir(path, entry->mode & 07777))
            {
                struct stat st;
                if (!system || errno != EEXIST || lstat(path, &st) || !S_ISDIR(st.st_mode)
                    || (st.st_mode & 07777) != entry->mode)
                {
                    return error("cannot create directory %s with its declared mode", path);
                }
            }
        }
        else if (entry->kind == OKPKG_SYMLINK)
        {
            if (symlink(entry->target, path))
            {
                return error("symlink %s: %s", path, strerror(errno));
            }
        }
        else
        {
            int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, entry->mode);
            if (fd < 0)
            {
                return error("create %s: %s", path, strerror(errno));
            }
            if (write_all(fd, payload + entry->offset, (size_t)entry->size))
            {
                int saved = errno;
                close(fd);
                return error("write %s: %s", path, strerror(saved));
            }
            if (close(fd))
            {
                return error("close %s: %s", path, strerror(errno));
            }
        }
    }
    return 0;
}

/* Unpack a store package to NAME/_, then rename it into place.
 * An existing NAME/VERSION (the previous version) is reused when its
 * manifest is byte-identical. */
static int unpack_store(
    const struct okpkg_manifest* manifest,
    const uint8_t* payload,
    const uint8_t* text,
    size_t text_size,
    int fresh
)
{
    char final[PATH_CAPACITY], staging[PATH_CAPACITY], files[PATH_CAPACITY], info[PATH_CAPACITY];
    if (rpath(final, "/var/pkg/store/%s/%s", manifest->name, manifest->version)
        || rpath(staging, "/var/pkg/store/%s/_", manifest->name))
    {
        return -1;
    }
    if (!fresh)
    {
        size_t size;
        if (join(info, final, "info"))
        {
            return -1;
        }
        struct stat st;
        if (lstat(info, &st) || !S_ISREG(st.st_mode))
        {
            return error("invalid retained manifest");
        }
        uint8_t* existing = read_file(info, OKPKG_MANIFEST_MAX, &size);
        int same = existing && size == text_size && !memcmp(existing, text, size);
        free(existing);
        if (!same)
        {
            return error("store holds a different %s %s; remove it first", manifest->name, manifest->version);
        }
        return 0;
    }
    char store[PATH_CAPACITY];
    okpkg_format(store, sizeof(store), "/var/pkg/store/%s", manifest->name);
    if (make_directories(store))
    {
        return -1;
    }
    if (join(files, staging, "files") || join(info, staging, "info"))
    {
        return -1;
    }
    if (mkdir(staging, 0755) || mkdir(files, 0755))
    {
        return error("mkdir %s: %s", staging, strerror(errno));
    }
    fault("staging");
    if (lay_down(manifest, payload, files, 0))
    {
        return -1;
    }
    if (write_atomic(info, text, text_size, 0644))
    {
        return -1;
    }
    if (commit())
    {
        return -1;
    }
    if (rename(staging, final))
    {
        return error("rename %s: %s", final, strerror(errno));
    }
    if (commit())
    {
        return -1;
    }
    fault("extracted");
    return 0;
}

/* ---- commands ---------------------------------------------------------------- */

/* Include metadata, publication links and a margin for directory growth. */
static int check_space(uint64_t bytes, size_t nodes)
{
    struct statvfs fs;
    if (statvfs(*root ? root : "/", &fs) || !fs.f_frsize)
    {
        return error("cannot check package space");
    }
    if (fs.f_bavail < bytes / fs.f_frsize + nodes + 16 || fs.f_favail < nodes + 16)
    {
        return refuse("space", "insufficient free blocks or inodes");
    }
    return 0;
}

static int install(const char* name, const char* version, int upgrade_only)
{
    char cur[32], prev[32];
    if (current_link(name, "cur", cur, sizeof(cur)) || current_link(name, "prev", prev, sizeof(prev)))
    {
        return -1;
    }
    const struct okpkg_index_row* row = find_row(name, version, OKPKG_LAYOUT_STORE);
    if (!row)
    {
        return error("%s%s%s is not in the repository", name, version ? "=" : "", version ? version : "");
    }
    if (strcmp(cur, "-") && okpkg_version_compare(row->version, cur) < 0)
    {
        return refuse("newer", "%s %s is older than the installed %s; use rollback", name, row->version, cur);
    }
    if (upgrade_only && !strcmp(cur, "-"))
    {
        return error("%s is not installed", name);
    }
    uint8_t* blob;
    const uint8_t* payload;
    size_t text_offset, text_size;
    if (fetch(row, &manifest_new, &blob, &payload, &text_offset, &text_size))
    {
        return -1;
    }
    if (stop_requested())
    {
        free(blob);
        return -1;
    }
    if (!strcmp(row->version, cur))
    {
        int mismatch = unpack_store(&manifest_new, payload, blob + text_offset, text_size, 0);
        free(blob);
        if (mismatch || verify_generation(&manifest_new) || check_export_conflicts(&manifest_new, &manifest_new)
            || add_exports(&manifest_new) || commit() || publish_cache() || store_serial(index_loaded.serial))
        {
            return -1;
        }
        if (records)
        {
            out("OK_PKG op=%s name=%s version=%s state=unchanged\n", upgrade_only ? "upgrade" : "install", name, cur);
        }
        else if (!upgrade_only) /* an upgrade sums up */
        {
            out("%s %s is already installed.\n", name, cur);
        }
        return 0;
    }
    if (applying)
    {
        out("OK_PKG_PROGRESS phase=commit name=%s\n", name);
    }
    if (check_conflicts(&manifest_new, cur, payload) || publish_cache())
    {
        free(blob);
        return -1;
    }
    /* Without cur nothing is installed. Garbage may be incomplete, so never reuse it. */
    if ((!strcmp(cur, "-") && point(name, "prev", "-")) || collect_garbage(name))
    {
        free(blob);
        return -1;
    }
    if (!strcmp(cur, "-"))
    {
        okpkg_format(prev, sizeof(prev), "-");
    }
    const int fresh = strcmp(prev, row->version) != 0;
    struct transaction t = {.op = "switch", .fresh = fresh};
    okpkg_format(t.name, sizeof(t.name), "%s", name);
    okpkg_format(t.from, sizeof(t.from), "%s", cur);
    okpkg_format(t.to, sizeof(t.to), "%s", row->version);
    okpkg_format(t.prev_before, sizeof(t.prev_before), "%s", prev);
    okpkg_format(t.prev_after, sizeof(t.prev_after), "%s", strcmp(cur, "-") ? cur : prev);
    if (check_space(
            fresh ? manifest_new.payload + text_size : 0,
            (fresh ? manifest_new.count : 0) + manifest_new.exports
        )
        || write_transaction(&t))
    {
        free(blob);
        return -1;
    }
    fault("journal");
    int status = unpack_store(&manifest_new, payload, blob + text_offset, text_size, fresh);
    free(blob);
    if (status || verify_generation(&manifest_new))
    {
        return abandon_switch(&t);
    }
    if (run_switch(&t, &manifest_new, index_loaded.serial))
    {
        return -1;
    }
    if (records)
    {
        out("OK_PKG op=%s name=%s version=%s from=%s serial=%u\n",
            upgrade_only ? "upgrade" : "install",
            name,
            row->version,
            cur,
            index_loaded.serial);
    }
    else
    {
        if (strcmp(cur, "-"))
        {
            out("Changed %s from %s to %s.\n", name, cur, row->version);
        }
        else
        {
            out("Installed %s %s.\n", name, row->version);
        }
    }
    return 0;
}

static int for_each_installed(int (*visit)(const char* name, void* context), void* context)
{
    char path[PATH_CAPACITY];
    if (rpath(path, "/var/pkg/store"))
    {
        return -1;
    }
    struct names names;
    if (snapshot(path, &names))
    {
        return -1;
    }
    int status = 0;
    for (size_t i = 0; !status && i < names.count; ++i)
    {
        if (!okpkg_check_name(names.items[i]))
        {
            status = visit(names.items[i], context);
        }
    }
    free_names(&names);
    return status;
}

/* Never overwrite a pending switch or continue after a failed flush. */
static int can_continue(void)
{
    struct transaction t;
    int pending;
    return !uncertain && !(reason && !strcmp(reason, "cancel")) && !read_transaction(&t, &pending) && !pending;
}

static int upgrade_one(const char* name, int* changed)
{
    char cur[32];
    if (current_link(name, "cur", cur, sizeof(cur)))
    {
        return -1;
    }
    if (!strcmp(cur, "-"))
    {
        return 0;
    }
    const struct okpkg_index_row* row = find_row(name, NULL, OKPKG_LAYOUT_STORE);
    if (row && !strcmp(row->version, cur))
    {
        return install(name, cur, 1);
    }
    if (!row || okpkg_version_compare(row->version, cur) <= 0)
    {
        return 0;
    }
    ++*changed;
    return install(name, row->version, 1);
}

struct upgrades
{
    int changed, failed;
};

static int upgrade_installed(const char* name, void* context)
{
    struct upgrades* batch = context;
    if (!upgrade_one(name, &batch->changed))
    {
        return 0;
    }
    batch->failed = 1;
    return can_continue() ? 0 : -1;
}

static int command_upgrade(const char* name)
{
    if (load_index(0))
    {
        return -1;
    }
    struct upgrades batch = {0};
    if (name)
    {
        char cur[32];
        if (okpkg_check_name(name) || current_link(name, "cur", cur, sizeof(cur)))
        {
            return error("bad package name");
        }
        if (!strcmp(cur, "-"))
        {
            return error("%s is not installed", name);
        }
        if (upgrade_one(name, &batch.changed))
        {
            return -1;
        }
    }
    else if (for_each_installed(upgrade_installed, &batch) || batch.failed)
    {
        return -1;
    }
    if (publish_cache() || store_serial(index_loaded.serial))
    {
        return -1;
    }
    if (!batch.changed)
    {
        if (records)
        {
            out("OK_PKG op=upgrade state=current serial=%u\n", index_loaded.serial);
        }
        else
        {
            out("Everything is up to date.\n");
        }
    }
    return 0;
}

static int command_rollback(const char* name)
{
    char cur[32], prev[32];
    if (current_link(name, "cur", cur, sizeof(cur)) || current_link(name, "prev", prev, sizeof(prev)))
    {
        return -1;
    }
    if (!strcmp(cur, "-"))
    {
        return error("%s is not installed", name);
    }
    if (!strcmp(prev, "-"))
    {
        return error("%s has no previous version to roll back to", name);
    }
    if (load_installed(name, prev, &manifest_new) || check_activation(&manifest_new) || verify_generation(&manifest_new)
        || check_conflicts(&manifest_new, cur, NULL))
    {
        return -1;
    }
    struct transaction t = {.op = "switch", .fresh = 0};
    okpkg_format(t.name, sizeof(t.name), "%s", name);
    okpkg_format(t.from, sizeof(t.from), "%s", cur);
    okpkg_format(t.to, sizeof(t.to), "%s", prev);
    okpkg_format(t.prev_before, sizeof(t.prev_before), "%s", prev);
    okpkg_format(t.prev_after, sizeof(t.prev_after), "%s", cur);
    if (collect_garbage(name) || write_transaction(&t))
    {
        return -1;
    }
    fault("journal");
    if (run_switch(&t, &manifest_new, 0))
    {
        return -1;
    }
    if (records)
    {
        out("OK_PKG op=rollback name=%s version=%s from=%s\n", name, prev, cur);
    }
    else
    {
        out("Changed %s from %s back to %s.\n", name, cur, prev);
    }
    return 0;
}

static int command_remove(const char* name)
{
    char cur[32], prev[32];
    if (current_link(name, "cur", cur, sizeof(cur)) || current_link(name, "prev", prev, sizeof(prev)))
    {
        return -1;
    }
    if (!strcmp(cur, "-"))
    {
        return error("%s is not installed", name);
    }
    struct transaction t = {.op = "remove", .fresh = 0};
    okpkg_format(t.name, sizeof(t.name), "%s", name);
    okpkg_format(t.from, sizeof(t.from), "%s", cur);
    okpkg_format(t.to, sizeof(t.to), "-");
    okpkg_format(t.prev_before, sizeof(t.prev_before), "%s", prev);
    okpkg_format(t.prev_after, sizeof(t.prev_after), "-");
    if (check_export_directory(CLEANUP) || write_transaction(&t))
    {
        return -1;
    }
    fault("journal");
    if (finish_remove(&t))
    {
        return -1;
    }
    if (records)
    {
        out("OK_PKG op=remove name=%s version=%s\n", name, cur);
    }
    else
    {
        out("Removed %s %s.\n", name, cur);
    }
    return 0;
}

static void describe(
    const char* kind,
    const char* name,
    const char* version,
    const char* token,
    const struct okpkg_manifest* m,
    const char* label,
    size_t bytes,
    size_t download
)
{
    char summary[241], license[241];
    const char* text = m ? m->summary : "";
    hex_text(summary, (const uint8_t*)text, strlen(text));
    hex_text(license, (const uint8_t*)label, strlen(label));
    out("OK_PKG_ITEM kind=%s name=%s version=%s token=%s size=%zu download=%zu entries=%zu summary=%s license=%s\n",
        kind,
        name,
        version,
        token,
        bytes,
        download,
        m ? m->count : 0,
        *summary ? summary : "-",
        *license ? license : "-");
    for (size_t i = 0; m && i < m->count; ++i)
    {
        const struct okpkg_entry* entry = &m->entries[i];
        if (entry->exported)
        {
            out("OK_PKG_ADD command=%s\n", entry->path + 4);
        }
        if (!*label && entry->kind == OKPKG_FILE && !strncmp(entry->path, "share/licenses/", 15))
        {
            out("OK_PKG_ADD notice=%s\n", entry->path);
        }
    }
}

static int list_one(const char* name, void* context)
{
    (void)context;
    char cur[32], prev[32];
    if (current_link(name, "cur", cur, sizeof(cur)) || (!catalog && current_link(name, "prev", prev, sizeof(prev))))
    {
        if (catalog)
        {
            out("OK_PKG_ERROR reason=manifest\n");
            return 0;
        }
        return -1;
    }
    if (strcmp(cur, "-"))
    {
        if (catalog)
        {
            char token[64];
            okpkg_format(token, sizeof(token), "%s=%s", name, cur);
            int bad = load_installed(name, cur, &manifest_old);
            if (bad)
            {
                out("OK_PKG_ERROR reason=manifest\n");
            }
            describe(
                "installed",
                name,
                cur,
                token,
                bad ? NULL : &manifest_old,
                bad ? "" : installed_license,
                bad ? 0 : (size_t)manifest_old.payload,
                0
            );
        }
        else if (records)
        {
            out("OK_PKG_LIST name=%s version=%s previous=%s layout=store\n", name, cur, prev);
        }
        else
        {
            if (strcmp(prev, "-"))
            {
                out("%s %s (previous version %s)\n", name, cur, prev);
            }
            else
            {
                out("%s %s\n", name, cur);
            }
        }
    }
    return 0;
}

static int list_system(void)
{
    char path[PATH_CAPACITY], err[160];
    if (rpath(path, "/var/pkg/system"))
    {
        return -1;
    }
    struct names names;
    if (snapshot(path, &names))
    {
        return -1;
    }
    int status = 0;
    for (size_t i = 0; !status && i < names.count; ++i)
    {
        if (okpkg_check_name(names.items[i]))
        {
            continue;
        }
        char record[PATH_CAPACITY];
        size_t size;
        uint8_t* text = join(record, path, names.items[i]) ? NULL : read_file(record, OKPKG_MANIFEST_MAX, &size);
        if (!text || okpkg_parse_manifest((char*)text, size, &manifest_old, err, sizeof(err)))
        {
            if (catalog)
            {
                out("OK_PKG_ERROR reason=manifest\n");
            }
            else
            {
                status = error("system record %s is unreadable", names.items[i]);
            }
        }
        else
        {
            if (catalog)
            {
                license_for(installed_license, text, size);
                describe(
                    "system",
                    manifest_old.name,
                    manifest_old.version,
                    "-",
                    &manifest_old,
                    installed_license,
                    (size_t)manifest_old.payload,
                    0
                );
            }
            else if (records)
            {
                out("OK_PKG_LIST name=%s version=%s previous=- layout=system\n",
                    manifest_old.name,
                    manifest_old.version);
            }
            else
            {
                out("%s %s (system)\n", manifest_old.name, manifest_old.version);
            }
        }
        free(text);
    }
    free_names(&names);
    return status;
}

static int command_list(void)
{
    if (list_system() || for_each_installed(list_one, NULL))
    {
        return -1;
    }
    return 0;
}

static int command_catalog(void)
{
    if (repository && !strncmp(repository, "http://", 7))
    {
        return error("run update before catalog");
    }
    char path[PATH_CAPACITY];
    size_t size;
    if (!rpath(path, "/etc/pkg/licenses"))
    {
        licenses = (char*)read_file(path, OKPKG_INDEX_MAX, &size);
    }
    if (command_list())
    {
        return -1;
    }
    int failed = load_index(0);
    if (*origin)
    {
        out("OK_PKG_SOURCE download=%u space=%u\n", OKPKG_INDEX_MAX + 512u, 2u * OKPKG_INDEX_MAX + 1024u);
    }
    if (failed)
    {
        /* Installed packages remain usable without a repository. */
        out("OK_PKG_ERROR reason=%s\n", reason ? reason : "index");
        return 0;
    }
    for (size_t i = 0; i < index_loaded.count; ++i)
    {
        const struct okpkg_index_row* row = &index_loaded.rows[i];
        if (find_row(row->name, NULL, OKPKG_LAYOUT_STORE) != row)
        {
            continue;
        }
        char cur[32], hash[65], token[128], label[121] = "";
        if (current_link(row->name, "cur", cur, sizeof(cur)))
        {
            continue; /* Already reported by the installed listing. */
        }
        int order = !strcmp(cur, "-") ? 1 : okpkg_version_compare(row->version, cur);
        uint8_t* blob = NULL;
        const uint8_t* payload;
        size_t offset, length;
        int remote = fetch(row, &manifest_new, &blob, &payload, &offset, &length);
        if (remote < 0)
        {
            out("OK_PKG_ERROR reason=archive\n");
            continue;
        }
        if (!remote)
        {
            license_for(label, blob + offset, length);
            free(blob);
        }
        const char* kind = !strcmp(cur, "-") ? "install" : order > 0 ? "upgrade" : order < 0 ? "newer" : "current";
        hex_text(hash, row->sha256, sizeof(row->sha256));
        okpkg_format(token, sizeof(token), "%s=%s:%d:%s", row->name, cur, remote, hash);
        describe(
            kind,
            row->name,
            row->version,
            token,
            remote ? NULL : &manifest_new,
            label,
            (size_t)row->size,
            remote ? (size_t)row->size : 0
        );
    }
    return 0;
}

static int apply_one(char* name, int remove, int upgrade)
{
    char* expected = strchr(name, '=');
    if (!expected)
    {
        return error("missing package version");
    }
    *expected++ = 0;
    char cur[32];
    if (okpkg_check_name(name) || current_link(name, "cur", cur, sizeof(cur)) || stop_requested())
    {
        return -1;
    }
    if (remove)
    {
        if (strcmp(expected, cur))
        {
            return refuse("changed", "installed version changed");
        }
        out("OK_PKG_PROGRESS phase=commit name=%s\n", name);
        return command_remove(name);
    }
    const struct okpkg_index_row* row = find_row(name, NULL, OKPKG_LAYOUT_STORE);
    char hash[65], check[104];
    if (!row || (upgrade ? !strcmp(cur, "-") : strcmp(cur, "-")))
    {
        return refuse("changed", "package selection changed");
    }
    if (upgrade && okpkg_version_compare(row->version, cur) <= 0)
    {
        return refuse("newer", "already up to date");
    }
    hex_text(hash, row->sha256, sizeof(row->sha256));
    allow_download = strstr(expected, ":1:") != NULL;
    okpkg_format(check, sizeof(check), "%s:%d:%s", cur, allow_download, hash);
    if (strcmp(expected, check))
    {
        return refuse("changed", "package selection changed");
    }
    out("OK_PKG_PROGRESS phase=check name=%s\n", name);
    return install(name, row->version, upgrade);
}

/* Recheck the reviewed versions and bytes under the writer lock. An
 * upgrade batch contains just the rows the user saw. */
static int command_apply(const char* op, int count, char** specs)
{
    int remove = !strcmp(op, "remove"), upgrade = !strcmp(op, "upgrade");
    if ((!remove && !upgrade && strcmp(op, "install")) || (!upgrade && count != 1) || count > (int)OKPKG_INDEX_ROWS_MAX
        || (repository && !strncmp(repository, "http://", 7)))
    {
        return error("invalid package request");
    }
    if (!remove && load_index(0))
    {
        return -1;
    }
    const char* failure = NULL;
    for (int i = 0; i < count; ++i)
    {
        reason = NULL;
        if (apply_one(specs[i], remove, upgrade))
        {
            if (!upgrade || !can_continue())
            {
                return -1;
            }
            failure = reason ? reason : "failed";
        }
    }
    reason = failure;
    return failure ? -1 : 0;
}

static int command_info(const char* name)
{
    char cur[32], prev[32];
    if (current_link(name, "cur", cur, sizeof(cur)) || current_link(name, "prev", prev, sizeof(prev)))
    {
        return -1;
    }
    if (!strcmp(cur, "-"))
    {
        return error("%s is not installed", name);
    }
    if (load_installed(name, cur, &manifest_old))
    {
        return -1;
    }
    out("name %s\nversion %s\nprevious %s\narch %s\nsummary %s\nentries %zu\nexports",
        manifest_old.name,
        manifest_old.version,
        prev,
        manifest_old.arch,
        manifest_old.summary,
        manifest_old.count);
    for (size_t i = 0; i < manifest_old.count; ++i)
    {
        if (manifest_old.entries[i].exported)
        {
            out(" %s", manifest_old.entries[i].path + 4);
        }
    }
    out("\n");
    return 0;
}

static int denied(void)
{
    return errno == EACCES || errno == EPERM;
}

/* Every listed path is checked separately. Count children to catch extras. */
static int check_children(const struct okpkg_manifest* manifest, const char* path, const char* directory)
{
    struct names names;
    if (snapshot(path, &names))
    {
        return denied() ? 1 : -1;
    }
    free_names(&names);
    size_t expected = 0;
    size_t length = strlen(directory);
    for (size_t i = 0; i < manifest->count; ++i)
    {
        const char* entry = manifest->entries[i].path;
        const char* slash = strrchr(entry, '/');
        if (slash ? (size_t)(slash - entry) == length && !strncmp(entry, directory, length) : !length)
        {
            ++expected;
        }
    }
    return names.count == expected ? 0 : error("unexpected entries in generation at %s", path);
}

/* Re-hash every installed entry against the stored manifest. */
static int verify_tree(const struct okpkg_manifest* manifest, char* base, struct verification* result)
{
    int bad = 0;
    if (directories(base, REQUIRE) || check_children(manifest, base, ""))
    {
        return 1;
    }
    for (size_t i = 0; i < manifest->count; ++i)
    {
        const struct okpkg_entry* entry = &manifest->entries[i];
        char path[PATH_CAPACITY], link[PATH_CAPACITY];
        if (join(path, base, entry->path))
        {
            return ++bad;
        }
        struct stat st;
        int missing = lstat(path, &st);
        if (missing && denied())
        {
            error("unreadable entry %s", path);
            ++result->unreadable;
            continue;
        }
        if (missing || (entry->kind == OKPKG_DIR && !S_ISDIR(st.st_mode))
            || (entry->kind == OKPKG_FILE && !S_ISREG(st.st_mode))
            || (entry->kind == OKPKG_SYMLINK && !S_ISLNK(st.st_mode))
            || (entry->kind != OKPKG_SYMLINK && (st.st_mode & 07777) != entry->mode))
        {
            error("changed type or mode %s", path);
            return 1;
        }
        if (entry->kind == OKPKG_DIR)
        {
            int children = check_children(manifest, path, entry->path);
            if (children < 0)
            {
                return 1;
            }
            if (children > 0)
            {
                error("unreadable directory %s", path);
                ++result->unreadable;
                continue;
            }
        }
        if (entry->kind == OKPKG_SYMLINK)
        {
            if (read_link(path, link, sizeof(link)) || strcmp(link, entry->target))
            {
                error("changed symlink %s", path);
                ++bad;
            }
        }
        else if (entry->kind == OKPKG_FILE)
        {
            size_t size;
            uint8_t digest[32];
            uint8_t* data = read_file(path, OKPKG_PACKAGE_MAX, &size);
            if (!data && denied())
            {
                error("unreadable file %s", path);
                ++result->unreadable;
                continue;
            }
            if (data)
            {
                sha256(data, size, digest);
            }
            if (!data || size != entry->size || memcmp(digest, entry->sha256, 32))
            {
                error("changed file %s", path);
                ++bad;
            }
            free(data);
        }
        ++result->checked;
    }
    return bad;
}

static int verify_one(const char* name, void* context)
{
    struct verification* total = context;
    char cur[32], base[PATH_CAPACITY];
    if (current_link(name, "cur", cur, sizeof(cur)))
    {
        return -1;
    }
    if (!strcmp(cur, "-"))
    {
        return 0;
    }
    if (load_installed(name, cur, &manifest_old) || rpath(base, "/var/pkg/store/%s/%s/files", name, cur))
    {
        return -1;
    }
    struct verification result = {0};
    int problems = check_activation(&manifest_old) || check_export_directory(ALLOW_MISSING)
                   || verify_tree(&manifest_old, base, &result);
    for (size_t i = 0; !problems && i < manifest_old.count; ++i)
    {
        if (!manifest_old.entries[i].exported)
        {
            continue;
        }
        char path[PATH_CAPACITY], link[PATH_CAPACITY], target[PATH_CAPACITY];
        if (rpath(path, "/usr/pkg/%s", manifest_old.entries[i].path))
        {
            return -1;
        }
        export_target(target, sizeof(target), name, manifest_old.entries[i].path + 4);
        struct stat st;
        if (check_command(manifest_old.entries[i].path + 4) || read_link(path, link, sizeof(link))
            || strcmp(link, target) || stat(path, &st) || !S_ISREG(st.st_mode) || !(st.st_mode & 0001))
        {
            error("export %s is wrong", path);
            ++problems;
        }
        ++result.checked;
    }
    if (result.unreadable)
    {
        error("%d unreadable entries, run admin pkg verify %s", result.unreadable, name);
    }
    if (records)
    {
        out("OK_PKG_VERIFY name=%s version=%s checked=%zu result=%s\n",
            name,
            cur,
            result.checked,
            problems            ? "fail"
            : result.unreadable ? "unreadable"
                                : "ok");
    }
    else
    {
        out("%s %s: %s\n", name, cur, problems ? "damaged" : result.unreadable ? "unreadable" : "ok");
    }
    total->bad += problems;
    total->unreadable += result.unreadable;
    return 0;
}

enum
{
    VERIFY_UNREADABLE = 3
};

static int command_verify(const char* name)
{
    struct verification total = {0};
    if (name)
    {
        if (okpkg_check_name(name))
        {
            return error("bad package name");
        }
        char cur[32];
        if (current_link(name, "cur", cur, sizeof(cur)))
        {
            return -1;
        }
        if (!strcmp(cur, "-"))
        {
            return error("%s is not installed", name);
        }
        if (verify_one(name, &total))
        {
            return -1;
        }
    }
    else if (for_each_installed(verify_one, &total))
    {
        return -1;
    }
    if (total.bad)
    {
        return error("%d entries differ from their manifests", total.bad);
    }
    return total.unreadable ? VERIFY_UNREADABLE : 0;
}

static int fresh_root(void)
{
    struct names entries;
    if (snapshot(root, &entries))
    {
        return -1;
    }
    int empty = !entries.count;
    int ext4 = entries.count == 1 && !strcmp(entries.items[0], "lost+found");
    free_names(&entries);
    if (ext4)
    {
        char path[PATH_CAPACITY];
        struct stat st;
        if (rpath(path, "/lost+found") || lstat(path, &st) || !S_ISDIR(st.st_mode) || (st.st_mode & 07777) != 0700
            || snapshot(path, &entries))
        {
            return error("bootstrap needs an empty 0700 lost+found");
        }
        empty = !entries.count;
        free_names(&entries);
    }
    return empty ? 0 : error("bootstrap needs a fresh root");
}

static int command_bootstrap(char** names, int count)
{
    char path[PATH_CAPACITY];
    if (!repository || !strncmp(repository, "http://", 7) || count > (int)OKPKG_INDEX_ROWS_MAX)
    {
        return error("bootstrap needs a local repository and bounded selection");
    }
    /* Claim a fresh tree before creating the package lock inside it. */
    if (!*root || fresh_root() || rpath(path, "/var") || mkdir(path, 0755))
    {
        return error("bootstrap needs -R ROOT (a fresh root)");
    }
    if (lock_packages(0) || load_index(0))
    {
        return -1;
    }
    const struct okpkg_index_row* rows[OKPKG_INDEX_ROWS_MAX];
    size_t selected = 0;
    if (count)
    {
        for (int i = 0; i < count; ++i)
        {
            const struct okpkg_index_row* row = find_row(names[i], NULL, OKPKG_LAYOUT_SYSTEM);
            if (!row)
            {
                return error("system package %s is not in the repository", names[i]);
            }
            rows[selected++] = row;
        }
    }
    else
    {
        for (size_t i = 0; i < index_loaded.count; ++i)
        {
            const struct okpkg_index_row* row = &index_loaded.rows[i];
            if (row->layout == OKPKG_LAYOUT_SYSTEM && find_row(row->name, NULL, OKPKG_LAYOUT_SYSTEM) == row)
            {
                rows[selected++] = row;
            }
        }
    }
    if (!selected)
    {
        return error("the repository holds no system package");
    }
    for (size_t i = 0; i < selected; ++i)
    {
        uint8_t* blob;
        const uint8_t* payload;
        size_t text_offset, text_size;
        if (fetch(rows[i], &manifest_new, &blob, &payload, &text_offset, &text_size))
        {
            return -1;
        }
        int status = lay_down(&manifest_new, payload, root, 1);
        if (!status)
        {
            status = prepare_state() || make_directories("/var/pkg/system");
        }
        if (!status)
        {
            status = rpath(path, "/var/pkg/system/%s", manifest_new.name);
        }
        if (!status)
        {
            status = write_atomic(path, blob + text_offset, text_size, 0644);
        }
        free(blob);
        if (status)
        {
            return -1;
        }
        if (commit())
        {
            return -1;
        }
        if (records)
        {
            out("OK_PKG op=bootstrap name=%s version=%s entries=%zu\n",
                manifest_new.name,
                manifest_new.version,
                manifest_new.count);
        }
        else
        {
            out("Installed %s %s.\n", manifest_new.name, manifest_new.version);
        }
    }
    if (make_directories("/var/pkg/store") || store_serial(index_loaded.serial))
    {
        return -1;
    }
    return commit();
}

/* The installer's first step on a blank disk: the guest mke2fs with the
 * product root's feature set (tools/mkext4.py --format journalled), then a
 * read-only e2fsck. Programs come from /bin (ports/e2fsprogs). */
static int run_program(char* const argv[], char* const env[])
{
    pid_t child = fork();
    if (child < 0)
    {
        return error("fork: %s", strerror(errno));
    }
    if (!child)
    {
        execve(argv[0], argv, env);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0)
    {
        if (errno != EINTR)
        {
            return error("waitpid: %s", strerror(errno));
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

/* A random (version 4) UUID from getrandom(2). */
static int random_uuid(char out[37])
{
    uint8_t bytes[16];
    size_t done = 0;
    while (done < sizeof(bytes))
    {
        ssize_t n = getrandom(bytes + done, sizeof(bytes) - done, 0);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            return error("getrandom: %s", strerror(errno));
        }
        done += (size_t)n;
    }
    bytes[6] = (uint8_t)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (uint8_t)((bytes[8] & 0x3f) | 0x80);
    static const char digits[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < 16; ++i)
    {
        if (i == 4 || i == 6 || i == 8 || i == 10)
        {
            out[o++] = '-';
        }
        out[o++] = digits[bytes[i] >> 4];
        out[o++] = digits[bytes[i] & 15];
    }
    out[o] = '\0';
    return 0;
}

static int command_format(const char* device)
{
    if (device[0] != '/')
    {
        return error("format needs an absolute device path");
    }
    /* Keep the device locked across exec even if the manager dies. */
    int lock = open(device, O_RDWR | O_NOFOLLOW);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB))
    {
        return error("cannot lock device %s: %s", device, strerror(errno));
    }
    /* The volume UUID and directory hash seed come from getrandom: without
     * /dev/random libuuid would make time-based UUIDs, looking up a MAC
     * address through a UDP socket, and a used UDP socket leaves the
     * kernel's network producers active, which refuses a clean halt. */
    char uuid[37], seed[37], options[96];
    if (random_uuid(uuid) || random_uuid(seed))
    {
        return -1;
    }
    okpkg_format(options, sizeof(options), "lazy_itable_init=0,lazy_journal_init=0,nodiscard,hash_seed=%s", seed);
    char* const mkfs[] = {
        "/bin/mke2fs",
        "-F",
        "-q",
        "-t",
        "ext4",
        "-b",
        "4096",
        "-I",
        "256",
        "-O",
        "none,has_journal,extent,filetype,sparse_super,large_file,metadata_csum,dir_index",
        "-J",
        "size=4",
        "-E",
        options,
        "-U",
        uuid,
        "-L",
        "ObfuscationOS",
        "-m",
        "0",
        (char*)device,
        NULL
    };
    /* Without a realtime clock (a blank disk gives the recovery image no
     * provisional time) time() is not meaningful: stamp the volume with a
     * fixed epoch, which e2fsprogs takes from SOURCE_DATE_EPOCH and
     * E2FSPROGS_FAKE_TIME, so the host e2fsck sees no future timestamps. */
    static char epoch[48], fake[48];
    struct timespec now;
    const int clock_ok = !clock_gettime(CLOCK_REALTIME, &now) && now.tv_sec > 1577836800 && now.tv_sec < 0x7f000000;
    char* env[] = {"PATH=/bin", NULL, NULL, NULL};
    if (!clock_ok)
    {
        okpkg_format(epoch, sizeof(epoch), "SOURCE_DATE_EPOCH=%lu", (unsigned long)PROVISIONAL_EPOCH);
        okpkg_format(fake, sizeof(fake), "E2FSPROGS_FAKE_TIME=%lu", (unsigned long)PROVISIONAL_EPOCH);
        env[1] = epoch;
        env[2] = fake;
    }
    int status = run_program(mkfs, env);
    if (status)
    {
        return error("mke2fs %s exited with %d", device, status);
    }
    char* const check[] = {"/bin/e2fsck", "-fn", (char*)device, NULL};
    status = run_program(check, env);
    if (status)
    {
        return error("e2fsck -fn %s exited with %d after formatting", device, status);
    }
    /* No package state on a raw disk. The recovery halt flushes it. */
    sync();
    if (records)
    {
        out("OK_PKG op=format device=%s fsck=clean clock=%s\n", device, clock_ok ? "realtime" : "provisional");
    }
    else
    {
        out("Formatted %s.\n", device);
    }
    return 0;
}

static int usage(void)
{
    static const char text[] =
        "usage: pkg [-R ROOT] [-r REPO] [-K KEYDIR] [--records] [--fault STEP] COMMAND\n"
        "  update | search [TEXT] | install NAME[=VERSION] | upgrade [NAME] | rollback NAME | remove NAME\n"
        "  --records catalog | --records apply install|upgrade|remove TOKEN... | apply update index\n"
        "  list | info NAME | verify [NAME] | recover | bootstrap [NAME...] | format DEVICE\n";
    (void)!write(STDERR_FILENO, text, sizeof(text) - 1);
    return 2;
}

static int parse_spec(char* spec, char** name, char** version)
{
    *name = spec;
    *version = NULL;
    char* equals = strchr(spec, '=');
    if (equals)
    {
        *equals = '\0';
        *version = equals + 1;
        if (okpkg_check_version(*version))
        {
            return error("bad version: %s", *version);
        }
    }
    if (okpkg_check_name(*name))
    {
        return error("bad package name: %s", *name);
    }
    return 0;
}

int main(int argc, char** argv)
{
#if OK_STARTUP_TRACE
    if (argc == 2 && !strcmp(argv[1], "recover"))
    {
        STARTUP("pkg", "start");
    }
#endif
    int root_option = 0;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; ++i)
    {
        if (!strcmp(argv[i], "--records"))
        {
            records = 1;
            continue;
        }
        if (i + 1 >= argc)
        {
            return usage();
        }
        if (!strcmp(argv[i], "-R"))
        {
            root_option = 1;
            root = argv[++i];
        }
        else if (!strcmp(argv[i], "-r"))
        {
            repository = argv[++i];
        }
        else if (!strcmp(argv[i], "-K"))
        {
            key_directory = argv[++i];
        }
        else if (!strcmp(argv[i], "--fault"))
        {
            fault_step = argv[++i];
        }
        else
        {
            return usage();
        }
    }
    if (i >= argc)
    {
        return usage();
    }
    umask(0); /* package modes are exact (the sticky /tmp of a system package) */
    if (strlen(root) == 1 && root[0] == '/')
    {
        root = "";
    }
    if (root[0] && (root[0] != '/' || root[strlen(root) - 1] == '/'))
    {
        return usage();
    }
    const char* command = argv[i++];
    int rest = argc - i;
    char** args = argv + i;
    catalog = records && !strcmp(command, "catalog") && !rest;
    applying = records && !strcmp(command, "apply") && rest >= 2;
    int reader = catalog || !strcmp(command, "search") || !strcmp(command, "list") || !strcmp(command, "info")
                 || !strcmp(command, "verify");
    if (!strcmp(command, "format"))
    {
        if (rest != 1)
        {
            return usage();
        }
        return (root_option ? error("format does not accept -R") : command_format(args[0])) ? 1 : 0;
    }
    if (!reader && !*root && geteuid())
    {
        error("this needs the administrator: put \"admin\" in front of it");
        return 1;
    }
    if (!strcmp(command, "bootstrap"))
    {
        return command_bootstrap(args, rest) ? 1 : 0;
    }
    if (lock_packages(reader))
    {
        error("cannot lock package state: %s", strerror(errno));
        if (catalog || applying)
        {
            if (view.check)
            {
                finish_read();
                view.check = 0;
            }
            out("OK_PKG_ERROR reason=busy\n");
        }
        return 1;
    }
    if (reader)
    {
        struct transaction t;
        int pending;
        if (read_transaction(&t, &pending) || pending)
        {
            if (catalog)
            {
                out("OK_PKG_ERROR reason=recover\n");
                if (view.check)
                {
                    finish_read();
                }
            }
            error("run pkg recover before reading package state");
            return 1;
        }
    }
    int status;
    if (catalog)
    {
        status = command_catalog();
        free(licenses);
        if (!status)
        {
            out("OK_PKG_END state=complete\n");
        }
    }
    else if (!strcmp(command, "search") && rest <= 1)
    {
        status = search(rest ? args[0] : "");
    }
    else if (!strcmp(command, "list") && !rest)
    {
        status = command_list();
    }
    else if (!strcmp(command, "info") && rest == 1)
    {
        status = okpkg_check_name(args[0]) ? error("bad package name") : command_info(args[0]);
    }
    else if (!strcmp(command, "verify") && rest <= 1)
    {
        status = command_verify(rest ? args[0] : NULL);
        if (status == VERIFY_UNREADABLE)
        {
            return status;
        }
    }
    else if (!strcmp(command, "recover") && !rest)
    {
        STARTUP("pkg", "locked");
        status = recover(1);
        STARTUP("pkg", status ? "failed" : "ready");
    }
    else if (reader)
    {
        return usage();
    }
    else if (recover(0))
    {
        status = -1;
    }
    else if (
        (!strcmp(command, "update") && !rest)
        || (applying && rest == 2 && !strcmp(args[0], "update") && !strcmp(args[1], "index") && !repository)
    )
    {
        if (applying)
        {
            out("OK_PKG_PROGRESS phase=download name=INDEX\n");
        }
        status = stop_requested() || load_index(1) || stop_requested() || publish_cache()
                 || store_serial(index_loaded.serial);
        if (!status)
        {
            if (records)
            {
                out("OK_PKG op=update serial=%u\n", index_loaded.serial);
            }
            else
            {
                out("The package list is up to date.\n");
            }
        }
    }
    else if (applying)
    {
        status = command_apply(args[0], rest - 1, args + 1);
    }
    else if (!strcmp(command, "install") && rest == 1)
    {
        char *name, *version;
        status = parse_spec(args[0], &name, &version);
        if (!status)
        {
            status = load_index(0);
        }
        if (!status)
        {
            status = install(name, version, 0);
        }
    }
    else if (!strcmp(command, "upgrade") && rest <= 1)
    {
        status = command_upgrade(rest ? args[0] : NULL);
    }
    else if (!strcmp(command, "rollback") && rest == 1)
    {
        status = okpkg_check_name(args[0]) ? error("bad package name") : command_rollback(args[0]);
    }
    else if (!strcmp(command, "remove") && rest == 1)
    {
        status = okpkg_check_name(args[0]) ? error("bad package name") : command_remove(args[0]);
    }
    else
    {
        return usage();
    }
    if (applying && status)
    {
        out("OK_PKG_ERROR reason=%s\n", reason ? reason : "failed");
    }
    if (view.check && finish_read())
    {
        return 1;
    }
    if (!reader && *origin && !uncertain)
    {
        clean_cache();
    }
    return status ? 1 : 0;
}
