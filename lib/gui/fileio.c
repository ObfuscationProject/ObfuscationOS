/* okgui files: whole-file reads and the durable replacement (gui.h). */
#define _GNU_SOURCE
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_fd(int fd, size_t limit, char** data, size_t* length, int tail, int stream)
{
    char* buffer = NULL;
    size_t used = 0, capacity = 0;
    struct stat status;
    int error = fstat(fd, &status) ? errno : 0;
    if (!error && !S_ISREG(status.st_mode) && !(stream && S_ISCHR(status.st_mode)))
    {
        error = EINVAL;
    }
    if (!error && tail && !stream && status.st_size > 0 && (uintmax_t)status.st_size > limit
        && lseek(fd, status.st_size - (off_t)limit, SEEK_SET) < 0)
    {
        error = errno;
    }
    while (!error)
    {
        if (used == capacity)
        {
            if (capacity >= limit)
            {
                if (tail)
                {
                    break;
                }
                /* A full buffer may already be at EOF. */
                char extra;
                ssize_t got = read(fd, &extra, 1);
                if (got < 0 && errno == EINTR)
                {
                    continue;
                }
                error = got < 0 ? errno : got ? EFBIG : 0;
                break;
            }
            size_t grown = capacity ? capacity * 2 : stream ? limit : 4096;
            if (grown > limit)
            {
                grown = limit;
            }
            char* next = realloc(buffer, grown + 1);
            if (!next)
            {
                error = ENOMEM;
                break;
            }
            buffer = next;
            capacity = grown;
        }
        ssize_t got = read(fd, buffer + used, capacity - used);
        if (got < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            if (stream && used && errno == EAGAIN)
            {
                break;
            }
            error = errno;
            break;
        }
        if (got == 0)
        {
            break;
        }
        used += (size_t)got;
    }
    if (error)
    {
        free(buffer);
        return error;
    }
    if (!buffer && !(buffer = malloc(1)))
    {
        return ENOMEM;
    }
    buffer[used] = 0;
    *data = buffer;
    *length = used;
    return 0;
}

static int read_file(const char* path, size_t limit, char** data, size_t* length, int tail, int stream, int flags)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY | flags);
    if (fd < 0)
    {
        return errno;
    }
    int error = read_fd(fd, limit, data, length, tail, stream);
    close(fd);
    return error;
}

int gui_read_file(const char* path, size_t limit, char** data, size_t* length)
{
    return read_file(path, limit, data, length, 0, 0, 0);
}

int gui_read_tail(const char* path, size_t limit, char** data, size_t* length, int stream)
{
    return read_file(path, limit, data, length, 1, stream, 0);
}

static int write_all(int fd, const char* data, size_t length)
{
    while (length)
    {
        ssize_t wrote = write(fd, data, length);
        if (wrote < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return errno;
        }
        if (!wrote)
        {
            return EIO;
        }
        data += wrote;
        length -= (size_t)wrote;
    }
    return 0;
}

static int open_parent(const char* path)
{
    const char* slash = strrchr(path, '/');
    if (!slash || slash == path)
    {
        return open(slash ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    char* directory = strndup(path, (size_t)(slash - path));
    if (!directory)
    {
        return -1;
    }
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int saved = errno;
    free(directory);
    errno = saved;
    return fd;
}

int gui_sync_parent(const char* path)
{
    int fd = open_parent(path);
    if (fd < 0)
    {
        return errno;
    }
    int error = fsync(fd) ? errno : 0;
    close(fd);
    return error;
}

int gui_durable_write(const char* path, const void* data, size_t length)
{
    int replaced;
    return gui_durable_write_result(path, data, length, &replaced);
}

static int same_file(const struct stat* a, const struct stat* b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_uid == b->st_uid && a->st_gid == b->st_gid
           && a->st_mode == b->st_mode;
}

static int writable(int parent, const char* leaf, const struct stat* original, int* pin)
{
    if (!S_ISREG(original->st_mode))
    {
        return S_ISDIR(original->st_mode) ? EISDIR : EINVAL;
    }
    if (original->st_mode & (S_ISUID | S_ISGID))
    {
        return EPERM;
    }
    if (!(original->st_mode & 0222))
    {
        return EACCES;
    }
    /* Directory permission alone is insufficient. */
    int fd = openat(parent, leaf, O_WRONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY);
    if (fd < 0)
    {
        return errno;
    }
    struct stat actual;
    int error = fstat(fd, &actual) ? errno : same_file(original, &actual) ? 0 : ESTALE;
    *pin = fd;
    return error;
}

static int keep_permissions(int fd, const struct stat* original, mode_t mode)
{
    struct stat current;
    if (fstat(fd, &current))
    {
        return errno;
    }
    if ((current.st_uid != original->st_uid || current.st_gid != original->st_gid)
        && fchown(fd, original->st_uid, original->st_gid))
    {
        return errno;
    }
    if (fchmod(fd, mode) || fstat(fd, &current))
    {
        return errno;
    }
    return current.st_uid == original->st_uid && current.st_gid == original->st_gid && (current.st_mode & 07777) == mode
               ? 0
               : EPERM;
}

struct gui_document
{
    int parent, pin;
    char* leaf;
    struct stat identity;
};

void gui_document_close(gui_document* doc)
{
    if (doc)
    {
        if (doc->pin >= 0)
        {
            close(doc->pin);
        }
        close(doc->parent);
        free(doc->leaf);
        free(doc);
    }
}

static const char* basename_of(const char* path)
{
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* Resolve at open. realpath bounds traversal and interprets each relative link in its own directory. */
int gui_document_open(gui_document** out, const char* path, size_t limit, char** data, size_t* length)
{
    struct stat entry;
    int missing = lstat(path, &entry);
    if (missing && errno != ENOENT)
    {
        return errno;
    }
    int link = !missing && S_ISLNK(entry.st_mode);
    char* resolved = missing ? strdup(path) : realpath(path, NULL);
    if (!resolved)
    {
        return errno == ENOENT ? ENOLINK : errno;
    }
    int parent = open_parent(resolved);
    if (parent < 0)
    {
        int error = errno;
        free(resolved);
        return error == ENOENT ? ENOTDIR : error;
    }
    gui_document* doc = calloc(1, sizeof(*doc));
    if (!doc)
    {
        close(parent);
        free(resolved);
        return ENOMEM;
    }
    doc->parent = parent;
    doc->pin = -1;
    doc->leaf = strdup(basename_of(resolved));
    free(resolved);
    int error = !doc->leaf ? ENOMEM : !*doc->leaf ? EINVAL : 0;
    if (!error && !missing)
    {
        doc->pin = openat(parent, doc->leaf, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
        if (doc->pin < 0 || fstat(doc->pin, &doc->identity) || stat(path, &entry))
        {
            error = errno;
        }
        else if (!same_file(&entry, &doc->identity))
        {
            error = ESTALE;
        }
        else
        {
            if (link)
            {
                int pin = -1;
                error = writable(parent, doc->leaf, &doc->identity, &pin);
                if (pin >= 0)
                {
                    close(pin);
                }
            }
            if (!error)
            {
                error = read_fd(doc->pin, limit, data, length, 0, 0);
            }
        }
    }
    if (error)
    {
        gui_document_close(doc);
        return error == ENOENT ? ESTALE : error;
    }
    *out = doc;
    return missing ? ENOENT : 0;
}

static int check_path(const gui_document* doc, const char* path)
{
    struct stat current, parent;
    if (doc->pin < 0)
    {
        if (!lstat(path, &current) || errno != ENOENT)
        {
            return ESTALE;
        }
    }
    else if (stat(path, &current) || !same_file(&doc->identity, &current))
    {
        return ESTALE;
    }
    /* A different name can be a hard link to the same inode. */
    char* resolved = doc->pin < 0 ? strdup(path) : realpath(path, NULL);
    if (!resolved)
    {
        return errno == ENOMEM ? ENOMEM : ESTALE;
    }
    int fd = open_parent(resolved);
    int error = fd < 0 || fstat(fd, &current) || fstat(doc->parent, &parent) || current.st_dev != parent.st_dev
                        || current.st_ino != parent.st_ino || strcmp(doc->leaf, basename_of(resolved))
                    ? ESTALE
                    : 0;
    if (fd >= 0)
    {
        close(fd);
    }
    free(resolved);
    return error;
}

static int lock_directory(int fd)
{
    while (flock(fd, LOCK_EX))
    {
        if (errno != EINTR)
        {
            return errno;
        }
    }
    return 0;
}

static int publish(int parent, const char* leaf, const char* temporary, const struct stat* original)
{
    if (!original)
    {
        return linkat(parent, temporary, parent, leaf, 0) ? errno : 0;
    }
    struct stat current;
    if (fstatat(parent, leaf, &current, AT_SYMLINK_NOFOLLOW))
    {
        return errno == ENOENT ? ESTALE : errno;
    }
    if (!same_file(original, &current))
    {
        return ESTALE;
    }
    return renameat(parent, temporary, parent, leaf) ? errno : 0;
}

enum write_policy
{
    REPLACE,
    CREATE_ONLY,
    PRIVATE_REPLACE
};

static int write_at(
    int parent,
    const char* leaf,
    const struct stat* original,
    const void* data,
    size_t length,
    int* replaced,
    gui_document* doc,
    const char* path,
    enum write_policy policy
)
{
    /* Keep the temporary independent of the destination's path budget. */
    char temporary[11];
    unsigned pid = (unsigned)getpid() & 0xffffff;
    int fd = -1;
    int error = EEXIST;
    for (unsigned attempt = 0; attempt < 128; ++attempt)
    {
        snprintf(temporary, sizeof(temporary), ".g%06x%02x", pid, attempt);
        if (!strcmp(temporary, leaf))
        {
            continue;
        }
        fd = openat(
            parent,
            temporary,
            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
            original || policy == PRIVATE_REPLACE ? 0600 : 0644
        );
        if (fd >= 0)
        {
            break;
        }
        error = errno;
        if (error != EEXIST)
        {
            break;
        }
    }
    if (fd < 0)
    {
        return error;
    }
    error = write_all(fd, data, length);
    if (!error && original)
    {
        error = keep_permissions(fd, original, policy == PRIVATE_REPLACE ? 0600 : original->st_mode & 07777);
    }
    else if (!error && policy == PRIVATE_REPLACE && fchmod(fd, 0600))
    {
        error = errno;
    }
    if (!error && fsync(fd))
    {
        error = errno;
    }
    int pin = -1;
    struct stat next;
    if (!error && doc)
    {
        /* Keep the new identity even if directory sync fails after publication. */
        pin = openat(parent, temporary, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (pin < 0 || fstat(pin, &next))
        {
            error = errno;
        }
    }
    if (close(fd) && !error)
    {
        error = errno;
    }
    if (!error)
    {
        /* The directory survives replacement. Only serialize the final check and publish. */
        error = lock_directory(parent);
    }
    if (!error && doc)
    {
        error = check_path(doc, path);
    }
    if (!error)
    {
        error = publish(parent, leaf, temporary, original);
    }
    if (error)
    {
        if (pin >= 0)
        {
            close(pin);
        }
        unlinkat(parent, temporary, 0);
        return error;
    }
    *replaced = 1;
    if (doc)
    {
        if (doc->pin >= 0)
        {
            close(doc->pin);
        }
        doc->pin = pin;
        doc->identity = next;
    }
    if (!original && unlinkat(parent, temporary, 0))
    {
        error = errno;
    }
    if (fsync(parent) && !error)
    {
        error = errno;
    }
    return error;
}

static int write_file(
    const char* path,
    const void* data,
    size_t length,
    enum write_policy policy,
    int* replaced,
    gui_document* doc
)
{
    *replaced = 0;
    const char* leaf = doc ? doc->leaf : basename_of(path);
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
    {
        return EINVAL;
    }
    int parent = doc ? openat(doc->parent, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC) : open_parent(path);
    if (parent < 0)
    {
        return errno;
    }
    struct stat original;
    int exists = !fstatat(parent, leaf, &original, AT_SYMLINK_NOFOLLOW);
    int error = exists ? (policy == CREATE_ONLY ? EEXIST : 0) : errno == ENOENT ? 0 : errno;
    if (!error && doc && (exists != (doc->pin >= 0) || (exists && !same_file(&original, &doc->identity))))
    {
        error = ESTALE;
    }
    int pin = -1;
    if (!error && exists)
    {
        error = writable(parent, leaf, &original, &pin);
    }
    if (!error)
    {
        error = write_at(parent, leaf, exists ? &original : NULL, data, length, replaced, doc, path, policy);
    }
    if (pin >= 0)
    {
        close(pin);
    }
    close(parent);
    return error;
}

int gui_durable_create(const char* path, const void* data, size_t length)
{
    int replaced;
    return write_file(path, data, length, CREATE_ONLY, &replaced, NULL);
}

int gui_durable_write_private(const char* path, const void* data, size_t length)
{
    int replaced;
    return write_file(path, data, length, PRIVATE_REPLACE, &replaced, NULL);
}

int gui_durable_write_result(const char* path, const void* data, size_t length, int* replaced)
{
    return write_file(path, data, length, REPLACE, replaced, NULL);
}

int gui_document_save(gui_document* doc, const char* path, const void* data, size_t length)
{
    int replaced;
    return doc ? write_file(path, data, length, REPLACE, &replaced, doc) : EINVAL;
}

int gui_read_regular(const char* path, size_t limit, char** data, size_t* length)
{
    return read_file(path, limit, data, length, 0, 0, O_NOFOLLOW);
}

/* Files moves within one directory. linkat refuses every occupied name. */
int gui_move_file(const char* from, const char* to)
{
    const char *source = strrchr(from, '/'), *target = strrchr(to, '/');
    size_t prefix = source ? (size_t)(source + 1 - from) : 0;
    if ((target ? (size_t)(target + 1 - to) : 0) != prefix || strncmp(from, to, prefix))
    {
        return EXDEV;
    }
    int parent = open_parent(from);
    if (parent < 0)
    {
        return errno;
    }
    int error = lock_directory(parent);
    struct stat status;
    if (!error)
    {
        error = fstatat(parent, from + prefix, &status, AT_SYMLINK_NOFOLLOW) ? errno : 0;
    }
    if (!error && S_ISDIR(status.st_mode))
    {
        /* A directory has one name only. If a foreign program takes the new
           name after this check, rename replaces nothing but an empty directory. */
        struct stat occupied;
        error = !fstatat(parent, to + prefix, &occupied, AT_SYMLINK_NOFOLLOW) ? EEXIST : errno == ENOENT ? 0 : errno;
        if (!error && (renameat(parent, from + prefix, parent, to + prefix) || fsync(parent)))
        {
            error = errno;
        }
        close(parent);
        return error;
    }
    if (!error && !S_ISREG(status.st_mode))
    {
        error = EOPNOTSUPP;
    }
    if (!error && linkat(parent, from + prefix, parent, to + prefix, 0))
    {
        error = errno;
    }
    /* Persist the second name before dropping the first. */
    if (!error && (fsync(parent) || unlinkat(parent, from + prefix, 0) || fsync(parent)))
    {
        error = errno;
    }
    close(parent);
    return error;
}
