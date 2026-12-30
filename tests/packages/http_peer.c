/* A file per scripted HTTP response. No socket or external server. */
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static time_t elapsed;

int __wrap_clock_gettime(clockid_t id, struct timespec* now)
{
    (void)id;
    *now = (struct timespec){.tv_sec = elapsed};
    return 0;
}

int __wrap_socket(int domain, int type, int protocol)
{
    (void)domain;
    (void)type;
    (void)protocol;
    return open("/dev/null", O_RDONLY);
}

int __wrap_connect(int fd, const struct sockaddr* address, socklen_t length)
{
    (void)fd;
    (void)address;
    (void)length;
    return 0;
}

ssize_t __wrap_send(int fd, const void* bytes, size_t size, int flags)
{
    (void)flags;
    char name[64], path[1024];
    if (size < 16 || memcmp(bytes, "GET /repo/", 10))
    {
        return -1;
    }
    const char* start = (const char*)bytes + 10;
    const char* end = memchr(start, ' ', size - 10);
    if (!end || end - start >= (int)sizeof(name))
    {
        return -1;
    }
    memcpy(name, start, (size_t)(end - start));
    name[end - start] = 0;
    if (strchr(name, '/') || !getenv("HTTP_PEER"))
    {
        return -1;
    }
    snprintf(path, sizeof(path), "%s/%s", getenv("HTTP_PEER"), name);
    int input = open(path, O_RDONLY);
    if (input < 0 || dup2(input, fd) < 0)
    {
        return -1;
    }
    close(input);
    return (ssize_t)size;
}

ssize_t __wrap_recv(int fd, void* data, size_t size, int flags)
{
    (void)flags;
    const char* delay = getenv("HTTP_DELAY");
    if (delay)
    {
        elapsed += atoi(delay);
        if (elapsed >= 60 && getenv("HTTP_STALL"))
        {
            errno = EAGAIN;
            return -1;
        }
    }
    size_t chunk = getenv("HTTP_KIB") ? 1024 : 29;
    return read(fd, data, size > chunk ? chunk : size);
}
