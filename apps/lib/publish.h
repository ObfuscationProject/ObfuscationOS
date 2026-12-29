#ifndef OK_SERVICE_PUBLISH_H
#define OK_SERVICE_PUBLISH_H
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

/* One writer per name in a protected runtime directory. */
static inline int publish_bytes(const char* path, const void* value, size_t size)
{
    char staging[96];
    if (strlen(path) + 5 > sizeof(staging))
    {
        return -1;
    }
    strcpy(staging, path);
    strcpy(staging + strlen(path), ".new");
    unlink(staging);
    int fd = open(staging, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
    {
        return -1;
    }
    int failed = write(fd, value, size) != (ssize_t)size;
    if (close(fd) || failed || rename(staging, path))
    {
        unlink(staging);
        return -1;
    }
    return 0;
}

static inline int publish_value(const char* path, const char* value)
{
    return publish_bytes(path, value, strlen(value));
}
#endif
