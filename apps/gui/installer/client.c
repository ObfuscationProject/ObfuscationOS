#define _GNU_SOURCE
#include "setup.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int save_log(struct setup* a)
{
    char path[256];
    const char* home = getenv("HOME");
    if (!home || snprintf(path, sizeof(path), "%s/install.log", home) >= (int)sizeof(path))
    {
        return 0;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return 0;
    }
    int ok = 1;
    for (unsigned i = 0; i < a->lines && ok; ++i)
    {
        size_t size = strlen(a->log[i]);
        ok = write(fd, a->log[i], size) == (ssize_t)size && write(fd, "\n", 1) == 1;
    }
    ok = ok && !fsync(fd);
    return !close(fd) && ok;
}

static void finish(struct setup* a)
{
    if (a->fd >= 0)
    {
        close(a->fd);
    }
    a->fd = -1;
    a->used = 0;
    memset(&a->request, 0, sizeof(a->request));
}

static int unavailable(struct setup* a)
{
    finish(a);
    setup_reply(a, &(struct setup_reply){.event = READ_FAILED});
    return 1;
}

int setup_open(struct setup* a)
{
    int changed = 0;
    if (a->saved == 1)
    {
        a->saved = save_log(a) ? 2 : -1;
        changed = 1;
    }
    if (!a->request.kind || a->fd >= 0)
    {
        return changed;
    }
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = SETUP_SOCKET};
    struct ucred peer;
    socklen_t length = sizeof(peer);
    a->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (a->fd < 0 || connect(a->fd, (struct sockaddr*)&address, sizeof(address))
        || getsockopt(a->fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof(peer) || peer.uid
        || send(a->fd, &a->request, sizeof(a->request), MSG_NOSIGNAL) != (ssize_t)sizeof(a->request))
    {
        return unavailable(a);
    }
    return 1;
}

int setup_poll(struct setup* a)
{
    int changed = setup_open(a);
    for (unsigned i = 0; a->fd >= 0 && i < 64; ++i)
    {
        ssize_t n = recv(a->fd, (char*)&a->reply + a->used, sizeof(a->reply) - a->used, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
        {
            break;
        }
        if (n <= 0)
        {
            return unavailable(a);
        }
        a->used += n;
        if (a->used != sizeof(a->reply))
        {
            continue;
        }
        a->used = 0;
        unsigned event = a->reply.event;
        if (event != TARGET && (event < CHECKING || event > VERIFYING))
        {
            finish(a);
        }
        setup_reply(a, &a->reply);
        if (a->page == FAILED)
        {
            finish(a);
        }
        changed = 1;
    }
    return changed;
}

void setup_free(struct setup* a)
{
    finish(a);
    gui_fontset_close(a->heading);
    gui_fontset_close(a->text[0]);
    gui_fontset_close(a->text[1]);
    free(a->rows);
}
