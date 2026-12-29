/* Pause at each possible persistent prefix, including short writes. */
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void checkpoint(char event)
{
    const char* pipe = getenv("PKG_EVENTS");
    if (pipe && (write(atoi(pipe), &event, 1) != 1 || read(0, &event, 1) != 1))
    {
        _exit(98);
    }
}

int __real_flock(int fd, int mode);

int __wrap_flock(int fd, int mode)
{
    int result = __real_flock(fd, mode);
    if (!result)
    {
        checkpoint('L');
    }
    return result;
}

/* Once full, even space released during cleanup is unavailable. */
int deny_space(char resource)
{
    static int allocations;
    const char* limit = getenv("PKG_DENY");
    if (limit && (*limit == resource || *limit == 'B') && ++allocations >= atoi(limit + 1))
    {
        checkpoint('E');
        errno = ENOSPC;
        return 1;
    }
    return 0;
}

static int missing(const char* path)
{
    struct stat st;
    return lstat(path, &st) && errno == ENOENT;
}

char* __real_mkdtemp(char* path);

char* __wrap_mkdtemp(char* path)
{
    if (deny_space('I'))
    {
        return NULL;
    }
    char* result = __real_mkdtemp(path);
    if (result)
    {
        checkpoint('I');
    }
    return result;
}

int __real_open(const char* path, int flags, ...);

int __wrap_open(const char* path, int flags, ...)
{
    if (getenv("PKG_PATH_LIMIT") && strlen(path) > 255)
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    struct stat st;
    if (getenv("PKG_UNPRIVILEGED")
        && (strstr(path, "/var/pkg/.lock")
            || (!(flags & O_CREAT) && !stat(path, &st) && S_ISREG(st.st_mode) && !(st.st_mode & S_IROTH))))
    {
        errno = EACCES;
        return -1;
    }
    if (!(flags & O_CREAT))
    {
        const char* denied = getenv("PKG_UNREADABLE");
        if (denied && strstr(path, denied))
        {
            errno = EACCES;
            return -1;
        }
        return __real_open(path, flags);
    }
    int create = missing(path);
    if (create && deny_space('I'))
    {
        return -1;
    }
    va_list args;
    va_start(args, flags);
    int fd = __real_open(path, flags, va_arg(args, unsigned));
    va_end(args);
    if (fd >= 0 && create)
    {
        checkpoint('I');
    }
    return fd;
}

#define MUTATION(name, args, call, space)                                                                              \
    int __real_##name args;                                                                                            \
    int __wrap_##name args                                                                                             \
    {                                                                                                                  \
        char resource = (space);                                                                                       \
        if (resource && deny_space(resource))                                                                          \
        {                                                                                                              \
            return -1;                                                                                                 \
        }                                                                                                              \
        int result = __real_##name call;                                                                               \
        if (!result)                                                                                                   \
        {                                                                                                              \
            checkpoint(resource ? resource : 'M');                                                                     \
        }                                                                                                              \
        return result;                                                                                                 \
    }

MUTATION(mkdir, (const char* path, mode_t mode), (path, mode), missing(path) ? 'I' : 0)
MUTATION(unlink, (const char* path), (path), 0)
MUTATION(rmdir, (const char* path), (path), 0)
MUTATION(symlink, (const char* target, const char* path), (target, path), 'I')
MUTATION(link, (const char* from, const char* to), (from, to), missing(to) ? 'B' : 0)
MUTATION(rename, (const char* from, const char* to), (from, to), missing(to) ? 'B' : 0)
