/* Native transport for gui_display. Requests are one byte, replies are
 * complete snapshots with fixed-width fields on all profiles. */
#ifndef OK_GUI_DISPLAY_CLIENT_H
#define OK_GUI_DISPLAY_CLIENT_H

#include "gui.h"

#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <string.h>

#ifndef GUI_DISPLAY_SOCKET
#define GUI_DISPLAY_SOCKET "/run/wayland/display"
#endif

enum
{
    GUI_DISPLAY_KEEP = 8,
    GUI_DISPLAY_REVERT = 9
};

struct gui_display_reply
{
    uint32_t count, active, seconds, status;
    int32_t suggested;
    uint32_t width[8], height[8];
};

struct gui_display_client
{
    int fd;
    size_t used;
    struct gui_display_reply reply;
};

static inline int gui_display_connect(void)
{
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, GUI_DISPLAY_SOCKET);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr*)&address, sizeof(address)))
    {
        close(fd);
        return -1;
    }
    return fd;
}

static inline void gui_display_request(void* context, unsigned index)
{
    struct gui_display_client* client = (struct gui_display_client*)context;
    unsigned char byte = (unsigned char)index;
    if (send(client->fd, &byte, 1, MSG_DONTWAIT | MSG_NOSIGNAL) != 1)
    {
        shutdown(client->fd, SHUT_RDWR);
    }
}

static inline void gui_display_finish(void* context, int keep)
{
    gui_display_request(context, keep ? GUI_DISPLAY_KEEP : GUI_DISPLAY_REVERT);
}

/* One snapshot, an incomplete read or a lost connection. */
static inline int gui_display_receive(struct gui_display_client* client, gui_display* output)
{
    struct gui_display_reply* reply = &client->reply;
    ssize_t n = recv(client->fd, (char*)reply + client->used, sizeof(*reply) - client->used, MSG_DONTWAIT);
    if (n <= 0)
    {
        return n < 0 && (errno == EINTR || errno == EAGAIN) ? 0 : -1;
    }
    client->used += (size_t)n;
    if (client->used != sizeof(*reply))
    {
        return 0;
    }
    client->used = 0;
    if (reply->count > 8 || reply->active >= reply->count || reply->status > GUI_DISPLAY_UNSAVED)
    {
        return -1;
    }
    output->count = reply->count;
    output->active = reply->active;
    output->seconds = reply->seconds;
    output->status = (enum gui_display_status)reply->status;
    output->suggested = reply->suggested;
    for (unsigned i = 0; i < output->count; ++i)
    {
        output->modes[i].width = reply->width[i];
        output->modes[i].height = reply->height[i];
    }
    output->context = client;
    output->try_mode = gui_display_request;
    output->finish = gui_display_finish;
    return 1;
}
#endif
