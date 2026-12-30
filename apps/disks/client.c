#define _GNU_SOURCE
#include "client.h"

#include "../admind/protocol.h"
#include "../lib/poll_deadline.h"

#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

uint64_t disk_now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
    {
        return UINT64_MAX;
    }
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int disk_connect(const char* path)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(address.sun_path))
    {
        return -1;
    }
    strcpy(address.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct ucred peer;
    socklen_t length = sizeof(peer);
    if (fd < 0)
    {
        return -1;
    }
    if (connect(fd, (struct sockaddr*)&address, sizeof(address))
        || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof(peer) || peer.uid)
    {
        close(fd);
        return -1;
    }
    return fd;
}

int disk_transfer(int fd, void* data, size_t length, int writing, uint64_t deadline)
{
    char* p = data;
    while (length)
    {
        int wait = poll_until(-1, disk_now(), deadline);
        struct pollfd socket = {fd, writing ? POLLOUT : POLLIN, 0};
        if (!wait || poll(&socket, 1, wait) <= 0)
        {
            return 0;
        }
        ssize_t n = writing ? send(fd, p, length, MSG_NOSIGNAL) : recv(fd, p, length, 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
        {
            continue;
        }
        if (n <= 0)
        {
            return 0;
        }
        length -= n;
        p += n;
    }
    return 1;
}

void disk_close(struct disk_client* c)
{
    if (c->fd >= 0)
    {
        close(c->fd);
    }
    c->fd = -1;
}

/* Client frames fit in a fresh local socket. Never wait inside an AppKit callback. */
static int emit(int fd, const void* data, size_t length)
{
    return send(fd, data, length, MSG_NOSIGNAL) == (ssize_t)length;
}

int disk_start(struct disk_client* c, const struct disk_request* request)
{
    *c = (struct disk_client){.request = *request, .fd = disk_connect(AD_PATH), .deadline = disk_now() + 10000};
    if (c->fd < 0 || !emit(c->fd, DISK_HELLO, sizeof(DISK_HELLO) - 1))
    {
        disk_close(c);
        return DISK_OFFLINE;
    }
    return DISK_OK;
}

int disk_commit(struct disk_client* c)
{
    char yes = 'Y';
    return emit(c->fd, &yes, 1);
}

/* -1 means a partial frame. Progress and rows precede exactly one result. */
int disk_next(struct disk_client* c)
{
    if (disk_now() >= c->deadline)
    {
        return DISK_OFFLINE;
    }
    struct disk_reply* r = &c->reply;
    ssize_t n = recv(c->fd, (char*)r + c->used, sizeof(*r) - c->used, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
    {
        return -1;
    }
    if (n <= 0)
    {
        return DISK_OFFLINE;
    }
    c->used += n;
    if (c->used < sizeof(*r))
    {
        return -1;
    }
    c->used = 0;
    if (memcmp(r->magic, DISK_MAGIC, 4) || r->result > DISK_SYNCING || r->row.name[27] || r->row.model[43]
        || r->row.mount[63])
    {
        return DISK_OFFLINE;
    }
    c->deadline = disk_now() + ((r->result == DISK_WRITING || r->result == DISK_SYNCING) ? 300000 : 15000);
    if (r->result == DISK_READY && !emit(c->fd, &c->request, sizeof(c->request)))
    {
        return DISK_OFFLINE;
    }
    return (int)r->result;
}
