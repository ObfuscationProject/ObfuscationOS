/* Pause at each possible persistent prefix, including short writes. */
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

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

int __real_mkstemp(char* path);

int __wrap_mkstemp(char* path)
{
    int fd = __real_mkstemp(path);
    if (fd >= 0)
    {
        checkpoint('C');
    }
    return fd;
}

int __real_open(const char* path, int flags, ...);

int __wrap_open(const char* path, int flags, ...)
{
    if (!(flags & O_CREAT))
    {
        return __real_open(path, flags);
    }
    va_list args;
    va_start(args, flags);
    int fd = __real_open(path, flags, va_arg(args, unsigned));
    va_end(args);
    if (fd >= 0)
    {
        checkpoint('C');
    }
    return fd;
}

#define MUTATION(name, args, call)                                                                                     \
    int __real_##name args;                                                                                            \
    int __wrap_##name args                                                                                             \
    {                                                                                                                  \
        int result = __real_##name call;                                                                               \
        if (!result)                                                                                                   \
        {                                                                                                              \
            checkpoint('M');                                                                                           \
        }                                                                                                              \
        return result;                                                                                                 \
    }

MUTATION(mkdir, (const char* path, mode_t mode), (path, mode))
MUTATION(unlink, (const char* path), (path))
MUTATION(rmdir, (const char* path), (path))
MUTATION(symlink, (const char* target, const char* path), (target, path))
MUTATION(rename, (const char* from, const char* to), (from, to))
