/* okgui files: whole-file reads and the durable replacement (gui.h). */
#define _GNU_SOURCE
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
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
            /* Leave room for an EOF probe. A growing file still follows the usual limit. */
            if (!capacity && !stream && !tail && status.st_size > 0 && (uintmax_t)status.st_size < limit)
            {
                grown = (size_t)status.st_size + 1;
            }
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

static int same_inode(const struct stat* a, const struct stat* b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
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
    int parent, pin, private;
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
static int document_open(gui_document** out, const char* path, size_t limit, char** data, size_t* length, int private)
{
    struct stat entry;
    int missing = lstat(path, &entry);
    if (missing && errno != ENOENT)
    {
        return errno;
    }
    int link = !missing && S_ISLNK(entry.st_mode);
    if (link && private)
    {
        return ELOOP;
    }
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
    doc->private = private;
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
            if (link || !data)
            {
                int pin = -1;
                error = writable(parent, doc->leaf, &doc->identity, &pin);
                if (pin >= 0)
                {
                    close(pin);
                }
            }
            if (!error && data)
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

int gui_document_open(gui_document** out, const char* path, size_t limit, char** data, size_t* length)
{
    return document_open(out, path, limit, data, length, 0);
}

int gui_document_prepare(gui_document** out, const char* path)
{
    return document_open(out, path, 0, NULL, NULL, 0);
}

int gui_document_open_private(gui_document** out, const char* path, size_t limit, char** data, size_t* length)
{
    return document_open(out, path, limit, data, length, 1);
}

int gui_document_changed(const gui_document* doc, const char* path)
{
    struct stat current;
    if (doc->pin < 0)
    {
        return !lstat(path, &current) || errno != ENOENT;
    }
    const struct stat* old = &doc->identity;
    return stat(path, &current) || !same_file(old, &current)
           || (!doc->private
               && (old->st_size != current.st_size || old->st_mtim.tv_sec != current.st_mtim.tv_sec
                   || old->st_mtim.tv_nsec != current.st_mtim.tv_nsec));
}

static int check_path(const gui_document* doc, const char* path)
{
    struct stat current, parent;
    if (gui_document_changed(doc, path))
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

/* The name belongs to the file that was made under it, not to whoever took it since. */
static int still(int parent, const char* leaf, const struct stat* file)
{
    struct stat current;
    if (fstatat(parent, leaf, &current, AT_SYMLINK_NOFOLLOW))
    {
        return errno == ENOENT ? ESTALE : errno;
    }
    return same_inode(file, &current) ? 0 : ESTALE;
}

static int drop(int parent, const char* leaf, const struct stat* file)
{
    int error = still(parent, leaf, file);
    return error ? error : unlinkat(parent, leaf, 0) ? errno : 0;
}

static int publish(
    int parent,
    const char* leaf,
    const char* temporary,
    const struct stat* made,
    const struct stat* original
)
{
    int error = still(parent, temporary, made);
    if (error)
    {
        return error;
    }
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

/* A rename would disconnect the other names. Keep a private, durable undo
 * copy until the shared inode has reached disk. Only the owner's directory
 * can protect the recovery name while the write is in progress. */
static int copy_document(int from, int to, off_t size)
{
    char buffer[4096];
    off_t at = 0;
    while (at < size)
    {
        size_t n = size - at < (off_t)sizeof(buffer) ? (size_t)(size - at) : sizeof(buffer);
        ssize_t got = pread(from, buffer, n, at);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got <= 0)
        {
            return got ? errno : EIO;
        }
        int error = write_all(to, buffer, (size_t)got);
        if (error)
        {
            return error;
        }
        at += got;
    }
    return 0;
}

static int save_links(gui_document* doc, const char* path, int parent, int pin, const void* data, size_t length)
{
    struct stat directory, backup, current;
    int error = lock_directory(parent);
    if (!error)
    {
        error = check_path(doc, path);
    }
    if (error)
    {
        return error;
    }
    if (fstat(parent, &directory) || directory.st_uid != geteuid() || (directory.st_mode & 0022)
        || doc->identity.st_uid != geteuid() || (doc->identity.st_mode & 0022) || doc->identity.st_size < 0
        || doc->identity.st_size > (10 << 20) || flock(pin, LOCK_EX | LOCK_NB))
    {
        return EMLINK;
    }
    char name[48];
    snprintf(name, sizeof(name), ".okedit-backup-%llu", (unsigned long long)doc->identity.st_ino);
    int fd = openat(parent, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return EMLINK;
    }
    if (fstat(fd, &backup))
    {
        close(fd);
        return EMLINK;
    }
    int keep = 0;
    if (copy_document(doc->pin, fd, doc->identity.st_size) || fsync(fd) || fsync(parent)
        || still(parent, name, &backup))
    {
        error = EMLINK;
    }
    else if (check_path(doc, path) || fstat(pin, &current) || !same_file(&current, &doc->identity))
    {
        error = ESTALE;
    }
    else
    {
        error = write_all(pin, data, length);
        if (!error && ((current.st_size > (off_t)length && ftruncate(pin, (off_t)length)) || fsync(pin)))
        {
            error = errno;
        }
        if (error
            && (lseek(pin, 0, SEEK_SET) || copy_document(fd, pin, current.st_size) || ftruncate(pin, current.st_size)
                || fsync(pin)))
        {
            keep = 1;
        }
        if (!keep && (fstat(pin, &current) || still(parent, doc->leaf, &current)))
        {
            keep = 1;
        }
        if (!keep)
        {
            doc->identity = current;
        }
    }
    close(fd);
    if (keep)
    {
        return ENOTRECOVERABLE;
    }
    if (drop(parent, name, &backup) || fsync(parent))
    {
        return EMLINK;
    }
    return error;
}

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
    struct stat made;
    if (fstat(fd, &made))
    {
        error = errno;
        close(fd);
        return error; /* without its identity the name cannot be given back */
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
        else if (!same_inode(&made, &next))
        {
            error = ESTALE;
        }
    }
    if (close(fd) && !error)
    {
        error = errno;
    }
    /* The directory survives replacement. Only serialize the final check and publish. */
    int locked = lock_directory(parent);
    if (!error)
    {
        error = locked;
    }
    if (!error && doc)
    {
        error = check_path(doc, path);
    }
    if (!error)
    {
        struct stat latest;
        if (doc && !doc->private && original && (fstat(doc->pin, &latest) || latest.st_nlink > 1))
        {
            error = EMLINK;
        }
        else
        {
            error = publish(parent, leaf, temporary, &made, original);
        }
    }
    if (error)
    {
        if (pin >= 0)
        {
            close(pin);
        }
        drop(parent, temporary, &made);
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
    if (!original)
    {
        error = drop(parent, temporary, &made);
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
    if (!error && exists && doc && !doc->private && original.st_nlink > 1)
    {
        error = save_links(doc, path, parent, pin, data, length);
    }
    else if (!error)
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

int gui_private_create_at(int directory, const char* leaf, const void* data, size_t length)
{
    if (!*leaf || strchr(leaf, '/') || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
    {
        return EINVAL;
    }
    int parent = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0)
    {
        return errno;
    }
    struct stat status;
    int published;
    int error = !fstatat(parent, leaf, &status, AT_SYMLINK_NOFOLLOW) ? EEXIST : errno;
    if (error == ENOENT)
    {
        /* A null original makes publish use linkat, even if a name arrived meanwhile. */
        error = write_at(parent, leaf, NULL, data, length, &published, NULL, NULL, PRIVATE_REPLACE);
    }
    close(parent);
    return error;
}

int gui_durable_create(const char* path, const void* data, size_t length)
{
    int replaced;
    return write_file(path, data, length, CREATE_ONLY, &replaced, NULL);
}

int gui_durable_write_result(const char* path, const void* data, size_t length, int* replaced)
{
    return write_file(path, data, length, REPLACE, replaced, NULL);
}

int gui_document_save(gui_document* doc, const char* path, const void* data, size_t length)
{
    int replaced;
    return doc ? write_file(path, data, length, doc->private ? PRIVATE_REPLACE : REPLACE, &replaced, doc) : EINVAL;
}

int gui_read_regular(const char* path, size_t limit, char** data, size_t* length)
{
    return read_file(path, limit, data, length, 0, 0, O_NOFOLLOW);
}

/* 0 when the kernel moved the name, refusing an occupied one in the same step. ENOSYS: it cannot. */
static int move_exclusive(int parent, const char* from, const char* to)
{
    if (!syscall(SYS_renameat2, parent, from, parent, to, 1 /* RENAME_NOREPLACE */))
    {
        return 0;
    }
    /* Linux answers EINVAL for a filesystem without it, older kernels of ours EOPNOTSUPP. */
    return errno == EINVAL || errno == EOPNOTSUPP ? ENOSYS : errno;
}

/* Files moves within one directory. */
int gui_move_file(const char* from, const char* to)
{
    const char *source = strrchr(from, '/'), *target = strrchr(to, '/');
    size_t prefix = source ? (size_t)(source + 1 - from) : 0;
    if ((target ? (size_t)(target + 1 - to) : 0) != prefix || strncmp(from, to, prefix))
    {
        return EXDEV;
    }
    from += prefix;
    to += prefix;
    int parent = open_parent(from - prefix);
    if (parent < 0)
    {
        return errno;
    }
    int error = lock_directory(parent);
    struct stat status;
    if (!error)
    {
        error = fstatat(parent, from, &status, AT_SYMLINK_NOFOLLOW) ? errno : 0;
    }
    if (!error && !S_ISREG(status.st_mode) && !S_ISDIR(status.st_mode))
    {
        error = EOPNOTSUPP;
    }
    if (!error)
    {
        error = move_exclusive(parent, from, to);
        if (!error)
        {
            error = fsync(parent) ? errno : 0;
        }
        else if (error == ENOSYS)
        {
            /* A link refuses an occupied name too, but a directory cannot have
             * a second one, and rename would replace what appears meanwhile. */
            error = S_ISDIR(status.st_mode) ? EOPNOTSUPP : linkat(parent, from, parent, to, 0) ? errno : 0;
            /* Persist the second name before dropping the first, and drop it
             * only while both name one file: a new version saved under the old
             * name in between stays. */
            if (!error)
            {
                error = fstatat(parent, to, &status, AT_SYMLINK_NOFOLLOW) ? errno : still(parent, from, &status);
            }
            if (!error && fsync(parent))
            {
                error = errno;
            }
            if (!error)
            {
                error = still(parent, to, &status);
            }
            if (!error)
            {
                error = drop(parent, from, &status);
            }
            if (!error && fsync(parent))
            {
                error = errno;
            }
        }
    }
    close(parent);
    return error;
}

enum change
{
    MAKE_DIRECTORY,
    REMOVE_DIRECTORY,
    REMOVE_FILE
};

/* Under the directory's lock: not between the check and the publication of a writer or a move. */
static int change_name(const char* path, enum change change)
{
    int parent = open_parent(path);
    if (parent < 0)
    {
        return errno;
    }
    const char* leaf = basename_of(path);
    int error = lock_directory(parent);
    if (!error)
    {
        int failed = change == MAKE_DIRECTORY ? mkdirat(parent, leaf, 0755)
                                              : unlinkat(parent, leaf, change == REMOVE_DIRECTORY ? AT_REMOVEDIR : 0);
        error = failed || fsync(parent) ? errno : 0;
    }
    close(parent);
    return error;
}

int gui_make_directory(const char* path)
{
    return change_name(path, MAKE_DIRECTORY);
}

int gui_remove(const char* path, int directory)
{
    return change_name(path, directory ? REMOVE_DIRECTORY : REMOVE_FILE);
}
