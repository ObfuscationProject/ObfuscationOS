/* okgui files: whole-file reads and the durable replacement (gui.h). */
#define _GNU_SOURCE
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_file(const char* path, size_t limit, char** data, size_t* length, int tail, int stream)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0)
    {
        return errno;
    }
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
    close(fd);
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

int gui_read_file(const char* path, size_t limit, char** data, size_t* length)
{
    return read_file(path, limit, data, length, 0, 0);
}

int gui_read_tail(const char* path, size_t limit, char** data, size_t* length, int stream)
{
    return read_file(path, limit, data, length, 1, stream);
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

static int keep_permissions(int fd, const struct stat* original)
{
    struct stat current;
    if (fstat(fd, &current))
    {
        return errno;
    }
    /* A caller may be able to set only one of the two. */
    if (current.st_gid != original->st_gid && fchown(fd, (uid_t)-1, original->st_gid) && errno != EPERM)
    {
        return errno;
    }
    if (current.st_uid != original->st_uid && fchown(fd, original->st_uid, (gid_t)-1) && errno != EPERM)
    {
        return errno;
    }
    /* Writes and ownership changes can clear set-ID bits. */
    mode_t mode = original->st_mode & 07777;
    if (fchmod(fd, mode) || fstat(fd, &current))
    {
        return errno;
    }
    return (current.st_mode & 07777) == mode ? 0 : EPERM;
}

int gui_durable_write_result(const char* path, const void* data, size_t length, int* replaced)
{
    *replaced = 0;
    const char* slash = strrchr(path, '/');
    const char* leaf = slash ? slash + 1 : path;
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
    {
        return EINVAL;
    }
    int parent = open_parent(path);
    if (parent < 0)
    {
        return errno;
    }
    struct stat original;
    int exists = !fstatat(parent, leaf, &original, AT_SYMLINK_NOFOLLOW);
    if ((!exists && errno != ENOENT) || (exists && !S_ISREG(original.st_mode)))
    {
        int error = exists ? (S_ISDIR(original.st_mode) ? EISDIR : EINVAL) : errno;
        close(parent);
        return error;
    }
    /* Keep the temporary independent of the destination's path budget. */
    char temporary[11];
    unsigned pid = (unsigned)getpid() & 0xffffff;
    int fd = -1, error = EEXIST;
    for (unsigned attempt = 0; attempt < 128; ++attempt)
    {
        snprintf(temporary, sizeof(temporary), ".g%06x%02x", pid, attempt);
        if (!strcmp(temporary, leaf))
        {
            continue;
        }
        fd = openat(parent, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, exists ? 0600 : 0644);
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
        close(parent);
        return error;
    }
    error = write_all(fd, data, length);
    if (!error && exists)
    {
        error = keep_permissions(fd, &original);
    }
    if (!error && fsync(fd))
    {
        error = errno;
    }
    if (close(fd) && !error)
    {
        error = errno;
    }
    if (!error && renameat(parent, temporary, parent, leaf))
    {
        error = errno;
    }
    if (error)
    {
        unlinkat(parent, temporary, 0);
    }
    else
    {
        *replaced = 1;
        error = fsync(parent) ? errno : 0;
    }
    close(parent);
    return error;
}
