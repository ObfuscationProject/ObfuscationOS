/* A fixed reply over a pipe, fragmented even when the client reads it all. */
#define _GNU_SOURCE
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>

static int writer;

uid_t __wrap_geteuid(void)
{
    return getenv("TEST_ROOT") ? 0 : 1000;
}

int __wrap_socket(int domain, int type, int protocol)
{
    int fds[2];
    assert(domain == AF_UNIX && ((type & SOCK_NONBLOCK) || getenv("TEST_RELAY")));
    assert(!pipe(fds));
    writer = fds[1];
    return fds[0];
}

int __wrap_connect(int fd, const struct sockaddr* address, socklen_t length)
{
    return 0;
}

int __wrap_getsockopt(int fd, int level, int option, void* value, socklen_t* size)
{
    assert(level == SOL_SOCKET && option == SO_PEERCRED && *size == sizeof(struct ucred));
    *(struct ucred*)value = (struct ucred){.pid = 7, .uid = getenv("TEST_USER_SERVER") ? 1000 : 0};
    return 0;
}

ssize_t __wrap_send(int fd, const void* data, size_t size, int flags)
{
    if (getenv("TEST_RELAY"))
    {
        static int part;
        if (++part == 1)
        {
            assert(write(writer, "OKADMIN1 OK\n", 12) == 12);
        }
        else if (part == 2)
        {
            struct termios outer;
            assert(!tcgetattr(STDIN_FILENO, &outer));
            assert((outer.c_lflag & (ICANON | ECHO)) == ICANON);
        }
        else
        {
            assert(write(writer, "OKADMIN1 EXIT status=0\n", 23) == 23);
            close(writer);
        }
        return (ssize_t)size;
    }
    const char* expected =
        getenv("TEST_ROOT") ? "OKADMIN1 RESET name=bob new=6e6577\n" : "OKADMIN1 PASSWD current=6f6c64 new=6e6577\n";
    assert(!getenv("TEST_USER_SERVER") && size == strlen(expected) && !memcmp(data, expected, size));
    const char* reply = getenv("TEST_REPLY");
    reply = reply ? reply : "OKADMIN1 OK\n";
    assert(write(writer, reply, strlen(reply)) == (ssize_t)strlen(reply));
    close(writer);
    return (ssize_t)size;
}

ssize_t __wrap_recv(int fd, void* data, size_t size, int flags)
{
    return read(fd, data, size < 4 ? size : 4);
}
