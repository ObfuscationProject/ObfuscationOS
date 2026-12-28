#include "indicator.h"

#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#define RETRY_MS 2000

void ime_indicator_open(ime_indicator* panel, const char* runtime)
{
    *panel = (ime_indicator){.fd = -1, .label = -1};
    if (!runtime || snprintf(panel->path, sizeof(panel->path), "%s/panel.sock", runtime) >= (int)sizeof(panel->path))
    {
        panel->path[0] = 0;
    }
}

void ime_indicator_close(ime_indicator* panel)
{
    if (panel->fd >= 0)
    {
        close(panel->fd);
    }
    panel->fd = -1;
    panel->label = -1;
    panel->used = 0;
}

static void drop(ime_indicator* panel, uint64_t now)
{
    ime_indicator_close(panel);
    panel->retry = now + RETRY_MS;
}

void ime_indicator_sync(ime_indicator* panel, int chinese, uint64_t now)
{
    static const char* const labels[] = {"OKPANEL1 IM label=e88bb1\n", "OKPANEL1 IM label=e4b8ad\n"}; /* 英, 中 */
    if (panel->fd < 0)
    {
        if (!panel->path[0] || now < panel->retry)
        {
            return;
        }
        struct sockaddr_un address = {.sun_family = AF_UNIX};
        memcpy(address.sun_path, panel->path, sizeof(address.sun_path));
        panel->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (panel->fd < 0 || connect(panel->fd, (struct sockaddr*)&address, sizeof(address)) != 0)
        {
            drop(panel, now);
            return;
        }
    }
    if (panel->label == chinese)
    {
        return;
    }
    const char* line = labels[!!chinese];
    if (send(panel->fd, line, strlen(line), MSG_NOSIGNAL) != (ssize_t)strlen(line))
    {
        drop(panel, now);
    }
    else
    {
        panel->label = chinese;
    }
}

int ime_indicator_read(ime_indicator* panel, uint64_t now)
{
    ssize_t got = recv(panel->fd, panel->line + panel->used, sizeof(panel->line) - panel->used, 0);
    if (got < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return 0;
    }
    if (got <= 0)
    {
        drop(panel, now);
        return 0;
    }
    panel->used += (size_t)got;
    char* end;
    int asked = 0;
    while ((end = memchr(panel->line, '\n', panel->used)))
    {
        *end = 0;
        asked += !strcmp(panel->line, "OKPANEL1 TOGGLE");
        panel->used -= (size_t)(end + 1 - panel->line);
        memmove(panel->line, end + 1, panel->used);
    }
    if (panel->used == sizeof(panel->line))
    {
        drop(panel, now);
    }
    return asked;
}
