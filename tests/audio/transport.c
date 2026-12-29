/* Use the other end of the model's connected AF_UNIX stream. */
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int __wrap_socket(int domain, int type, int protocol)
{
    assert(domain == AF_UNIX && type == (SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC) && protocol == 0);
    int fd = atoi(getenv("TEST_SOCKET"));
    assert(!fcntl(fd, F_SETFL, O_NONBLOCK));
    return fd;
}

int __wrap_connect(int fd, const struct sockaddr* address, socklen_t length)
{
    const struct sockaddr_un* un = (const struct sockaddr_un*)address;
    assert(fd >= 0 && length == sizeof *un && un->sun_family == AF_UNIX && !strcmp(un->sun_path, AUDIO_SOCKET));
    return 0;
}
