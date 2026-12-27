#include "seat_transport.h"

#include <ok/syscall.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

int st_clock(uint64_t* milliseconds)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
    {
        return -1;
    }
    if (now.tv_sec < 0 || now.tv_nsec < 0 || now.tv_nsec >= 1000000000)
    {
        errno = EOVERFLOW;
        return -1;
    }
    *milliseconds = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
    return 0;
}

int st_socket(void)
{
    return ok_socket(OK_AF_UNIX, OK_SOCK_STREAM | OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC, 0);
}

static struct ok_sockaddr_un address(const char* path, ok_socklen_t* length)
{
    struct ok_sockaddr_un a = {.family = OK_AF_UNIX};
    size_t n = strlen(path) + 1;
    if (n > sizeof(a.path))
    {
        n = sizeof(a.path);
    }
    memcpy(a.path, path, n);
    a.path[sizeof(a.path) - 1] = 0;
    *length = (ok_socklen_t)(2 + n);
    return a;
}

static int protected_directory(const char* path)
{
    struct stat s;
    if (stat(path, &s) < 0)
    {
        return -1;
    }
    if (!S_ISDIR(s.st_mode) || s.st_uid || s.st_gid || (s.st_mode & 07022))
    {
        errno = EACCES;
        return -1;
    }
    return 0;
}

int st_listen(void)
{
    return st_listen_at(SP_PATH);
}

int st_listen_at(const char* path)
{
    ok_socklen_t length;
    struct stat s;
    int fd = -1, error;
    if (protected_directory("/") < 0 || protected_directory("/run") < 0)
    {
        return -1;
    }
    if (!lstat(path, &s))
    {
        if ((s.st_mode & 0170000) != 0140000 || s.st_uid)
        {
            errno = EEXIST;
            return -1;
        }
        int probe = st_socket();
        if (probe < 0)
        {
            return -1;
        }
        struct ok_sockaddr_un a = address(path, &length);
        int connected = ok_connect(probe, &a, length);
        error = errno;
        close(probe);
        if (connected >= 0 || error != ECONNREFUSED)
        {
            errno = connected >= 0 ? EADDRINUSE : error;
            return -1;
        }
        if (unlink(path) < 0)
        {
            return -1;
        }
    }
    else if (errno != ENOENT)
    {
        return -1;
    }
    fd = st_socket();
    if (fd < 0)
    {
        return -1;
    }
    struct ok_sockaddr_un a = address(path, &length);
    long mask = ok_syscall_ret(ok_syscall1(OK_SYS_UMASK, 0111));
    if (mask < 0)
    {
        goto fail;
    }
    int bound = ok_bind(fd, &a, length);
    error = errno;
    long restored = ok_syscall_ret(ok_syscall1(OK_SYS_UMASK, mask));
    if (bound < 0 || restored < 0)
    {
        if (restored >= 0)
        {
            errno = error;
        }
        goto fail;
    }
    if (lstat(path, &s) < 0)
    {
        goto fail;
    }
    if ((s.st_mode & 0170000) != 0140000 || (s.st_mode & 07777) != 0666 || s.st_uid || s.st_gid)
    {
        errno = EACCES;
        goto fail;
    }
    if (ok_listen(fd, 4) < 0)
    {
        goto fail;
    }
    return fd;
fail:
    error = errno;
    close(fd);
    errno = error;
    return -1;
}

int st_peer(int fd, struct ok_ucred* peer)
{
    ok_socklen_t length = sizeof(*peer);
    if (ok_getsockopt(fd, OK_SOL_SOCKET, OK_SO_PEERCRED, peer, &length) < 0)
    {
        return -1;
    }
    if (length != sizeof(*peer) || peer->pid <= 0)
    {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

int st_connect(void)
{
    return st_connect_to(SP_PATH);
}

int st_connect_to(const char* path)
{
    ok_socklen_t length;
    struct stat s;
    struct ok_ucred peer;
    int error;
    if (protected_directory("/run") < 0)
    {
        return -1;
    }
    if (lstat(path, &s) < 0)
    {
        return -1;
    }
    if ((s.st_mode & 0170000) != 0140000 || s.st_uid || s.st_gid)
    {
        errno = EACCES;
        return -1;
    }
    int fd = st_socket();
    if (fd < 0)
    {
        return -1;
    }
    struct ok_sockaddr_un a = address(path, &length);
    if (ok_connect(fd, &a, length) < 0 || st_peer(fd, &peer) < 0)
    {
        goto fail;
    }
    /* Only a root seatd is the broker; a client claim never supplies authority. */
    if (peer.uid || peer.gid)
    {
        errno = EACCES;
        goto fail;
    }
    return fd;
fail:
    error = errno;
    close(fd);
    errno = error;
    return -1;
}

ssize_t st_receive(int fd, void* bytes, size_t size)
{
    struct ok_iovec vector = {(uintptr_t)bytes, size};
    struct ok_msghdr message = {0};
    message.vectors = (uintptr_t)&vector;
    message.vector_count = 1;
    ssize_t count = ok_recvmsg(fd, &message, OK_MSG_DONTWAIT);
    if (count < 0 && errno == EBUSY)
    {
        errno = EINTR; /* The peer sent more meanwhile; nothing was taken. */
    }
    /* No ancillary data or truncation is part of this protocol. */
    if (count >= 0 && (message.flags || message.control_length || (size_t)count > size))
    {
        errno = EPROTO;
        return -1;
    }
    return count;
}

ssize_t st_send(int fd, const void* bytes, size_t size)
{
    struct ok_iovec vector = {(uintptr_t)bytes, size};
    struct ok_msghdr message = {0};
    message.vectors = (uintptr_t)&vector;
    message.vector_count = 1;
    return ok_sendmsg(fd, &message, OK_MSG_DONTWAIT | OK_MSG_NOSIGNAL);
}

static int wait_for(int fd, short events, uint64_t deadline)
{
    uint64_t now;
    if (st_clock(&now) < 0)
    {
        return -1;
    }
    if (now >= deadline)
    {
        errno = ETIMEDOUT;
        return -1;
    }
    struct pollfd wait = {.fd = fd, .events = events};
    uint64_t left = deadline - now;
    if (poll(&wait, 1, (int)(left > 50 ? 50 : left)) < 0 && errno != EINTR)
    {
        return -1;
    }
    return 0;
}

int st_send_all(int fd, const char* bytes, size_t size, uint64_t deadline)
{
    size_t sent = 0;
    while (sent < size)
    {
        ssize_t count = st_send(fd, bytes + sent, size - sent);
        if (count > 0)
        {
            sent += (size_t)count;
            continue;
        }
        if (count == 0)
        {
            errno = EIO;
            return -1;
        }
        if (errno != EAGAIN && errno != EINTR)
        {
            return -1;
        }
        if (wait_for(fd, POLLOUT, deadline) < 0)
        {
            return -1;
        }
    }
    return 0;
}

int st_send_message(int fd, const struct sp_message* message, uint64_t deadline)
{
    char line[SP_LINE + 1];
    size_t size = sp_encode(message, line, sizeof(line));
    if (!size)
    {
        errno = EINVAL;
        return -1;
    }
    return st_send_all(fd, line, size, deadline);
}

int st_read_line(int fd, char* buffer, size_t* used, char* line, uint64_t deadline)
{
    for (;;)
    {
        int length = sp_line(buffer, *used);
        if (length < 0)
        {
            errno = EPROTO;
            return -1;
        }
        if (length > 0)
        {
            memcpy(line, buffer, (size_t)length);
            memmove(buffer, buffer + length, *used - (size_t)length);
            *used -= (size_t)length;
            return length;
        }
        ssize_t count = st_receive(fd, buffer + *used, 2 * SP_LINE - *used);
        if (count > 0)
        {
            *used += (size_t)count;
            continue;
        }
        if (count == 0)
        {
            return 0;
        }
        if (errno != EAGAIN && errno != EINTR)
        {
            return -1;
        }
        if (wait_for(fd, POLLIN, deadline) < 0)
        {
            return -1;
        }
    }
}
