/* Each peer can have one incoming and one outgoing pipe in flight. */
#define _GNU_SOURCE
#include "bridge.h"

#include <fcntl.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#define TRANSFER_MS 5000
#define CHUNK 4096

static void stop(struct transfer* t)
{
    if (t->watch)
    {
        wl_event_source_remove(t->watch);
        close(t->fd);
        bridge_refund(t->owner, OK_WINDOW_MAX_CLIPBOARD + 1);
        free(t->data);
        *t = (struct transfer){0};
    }
}

static void cancel(struct clipboard* clip)
{
    stop(&clip->read);
    if (clip->source)
    {
        wl_list_remove(&clip->destroyed.link);
        wl_data_source_send_cancelled(clip->source);
        clip->source = NULL;
    }
}

static void source_gone(struct wl_listener* listener, void* data)
{
    struct clipboard* clip = wl_container_of(listener, clip, destroyed);
    clip->source = NULL;
    stop(&clip->read);
}

void clipboard_finish(struct bridge_peer* peer)
{
    struct clipboard* clip = &peer->clipboard;
    stop(&clip->write);
    cancel(clip);
    peer->session.selection.focus = NULL;
    comp_selection_native(&peer->session.selection, NULL);
}

void clipboard_refresh(struct bridge_peer* peer)
{
    struct comp_selection* selection = &peer->session.selection;
    if (!selection->focus)
    {
        return;
    }
    struct clipboard* clip = &peer->clipboard;
    struct ok_window_clipboard get = {.size = sizeof(get)};
    if (ioctl(peer->fd, OK_WINDOW_IOC_GET_CLIPBOARD, &get))
    {
        get.item = get.length = 0;
    }
    if (clip->item == get.item && selection->source)
    {
        return;
    }
    if (clip->source && !clip->read.watch && clip->put.item != get.item)
    {
        cancel(clip);
    }
    stop(&clip->write);
    clip->item = get.item;
    comp_selection_native(selection, get.length ? get.type : NULL);
}

void bridge_clipboard_focus(struct wl_client* client, int focused)
{
    struct bridge_peer* peer = wl_client_get_user_data(client);
    if (focused)
    {
        clipboard_refresh(peer);
    }
    else
    {
        clipboard_finish(peer);
        peer->press = 0;
    }
}

static int watch(struct bridge_peer* peer, struct transfer* t, int fd, uint32_t mask, wl_event_loop_fd_func_t function)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        return -1;
    }
    if (!bridge_reserve(peer, OK_WINDOW_MAX_CLIPBOARD + 1))
    {
        return -1;
    }
    t->owner = peer;
    t->data = malloc(OK_WINDOW_MAX_CLIPBOARD + 1);
    if (!t->data)
    {
        bridge_refund(peer, OK_WINDOW_MAX_CLIPBOARD + 1);
        return -1;
    }
    t->watch = wl_event_loop_add_fd(peer->server.loop, fd, mask, function, peer);
    if (!t->watch)
    {
        bridge_refund(peer, OK_WINDOW_MAX_CLIPBOARD + 1);
        free(t->data);
        t->data = NULL;
        return -1;
    }
    t->fd = fd;
    t->started = comp_now_ms();
    return 0;
}

static int blocked(void)
{
    return errno == EINTR || errno == EAGAIN;
}

static int send_bytes(int fd, uint32_t mask, void* data)
{
    struct bridge_peer* peer = data;
    struct transfer* t = &peer->clipboard.write;
    if (comp_now_ms() - t->started >= TRANSFER_MS)
    {
        stop(t);
        return 0;
    }
    unsigned left = t->length - t->used;
    ssize_t n = write(fd, t->data + t->used, left < CHUNK ? left : CHUNK);
    if (n > 0)
    {
        t->used += (unsigned)n;
    }
    if (t->used == t->length || !n || (n < 0 && !blocked()))
    {
        stop(t);
    }
    return 0;
}

void bridge_receive(struct wl_client* client, const char* type, int fd)
{
    struct bridge_peer* peer = wl_client_get_user_data(client);
    struct clipboard* clip = &peer->clipboard;
    struct transfer* t = &clip->write;
    if (t->watch || watch(peer, t, fd, WL_EVENT_WRITABLE, send_bytes))
    {
        close(fd);
        return;
    }
    struct ok_window_clipboard get =
        {.size = sizeof(get), .length = OK_WINDOW_MAX_CLIPBOARD, .data = (uintptr_t)t->data};
    if (ioctl(peer->fd, OK_WINDOW_IOC_GET_CLIPBOARD, &get) || get.item != clip->item || strcmp(type, get.type)
        || !get.length || get.length > OK_WINDOW_MAX_CLIPBOARD)
    {
        stop(t);
        return;
    }
    t->length = get.length;
}

static void publish(struct bridge_peer* peer)
{
    struct clipboard* clip = &peer->clipboard;
    clip->put.length = clip->read.used;
    clip->put.data = clip->put.length ? (uintptr_t)clip->read.data : 0;
    if ((clip->read.watch && comp_now_ms() - clip->read.started >= TRANSFER_MS) || !peer->press
        || peer->press != clip->put.serial || ioctl(peer->fd, OK_WINDOW_IOC_SET_CLIPBOARD, &clip->put))
    {
        cancel(clip);
        return;
    }
    stop(&clip->read);
    clipboard_refresh(peer);
}

static int collect(int fd, uint32_t mask, void* data)
{
    struct bridge_peer* peer = data;
    struct clipboard* clip = &peer->clipboard;
    struct transfer* t = &clip->read;
    if (comp_now_ms() - t->started >= TRANSFER_MS)
    {
        cancel(clip);
        return 0;
    }
    unsigned room = OK_WINDOW_MAX_CLIPBOARD + 1 - t->used;
    ssize_t n = read(fd, t->data + t->used, room < CHUNK ? room : CHUNK);
    if (n > 0)
    {
        t->used += (unsigned)n;
        if (t->used > OK_WINDOW_MAX_CLIPBOARD)
        {
            cancel(clip);
        }
    }
    else if (!n)
    {
        publish(peer);
    }
    else if (!blocked())
    {
        cancel(clip);
    }
    return 0;
}

static int usable(const char* type)
{
    if (!*type || strlen(type) >= OK_WINDOW_TYPE_CAPACITY)
    {
        return 0;
    }
    for (; *type; ++type)
    {
        if (*type <= ' ' || *type > '~')
        {
            return 0;
        }
    }
    return 1;
}

void bridge_select(struct wl_client* client, uint32_t serial, struct wl_resource* source, char** types, int count)
{
    struct bridge_peer* peer = wl_client_get_user_data(client);
    struct clipboard* clip = &peer->clipboard;
    const char* type = source ? NULL : "text/plain";
    for (int i = 0; i < count; ++i)
    {
        if (usable(types[i]))
        {
            type = types[i];
            break;
        }
    }
    if (!type || !peer->press || serial != peer->serial || !peer->session.selection.focus)
    {
        if (source)
        {
            wl_data_source_send_cancelled(source);
        }
        return;
    }
    cancel(clip);
    clip->put = (struct ok_window_clipboard){.size = sizeof(clip->put), .serial = peer->press};
    strcpy(clip->put.type, type);
    if (!source)
    {
        publish(peer);
        return;
    }
    clip->source = source;
    clip->destroyed.notify = source_gone;
    wl_resource_add_destroy_listener(source, &clip->destroyed);
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC))
    {
        cancel(clip);
        return;
    }
    if (watch(peer, &clip->read, pipefd[0], WL_EVENT_READABLE, collect))
    {
        close(pipefd[0]);
        cancel(clip);
    }
    else
    {
        wl_data_source_send_send(source, type, pipefd[1]);
    }
    close(pipefd[1]);
}

int clipboard_timeout(struct bridge_peer* peer, uint32_t now)
{
    struct clipboard* clip = &peer->clipboard;
    int delay = -1;
    struct transfer* transfers[] = {&clip->read, &clip->write};
    for (unsigned i = 0; i < 2; ++i)
    {
        struct transfer* t = transfers[i];
        if (!t->watch)
        {
            continue;
        }
        uint32_t elapsed = now - t->started;
        if (elapsed >= TRANSFER_MS)
        {
            if (i == 0)
            {
                cancel(clip);
            }
            else
            {
                stop(t);
            }
            continue;
        }
        int left = TRANSFER_MS - (int)elapsed;
        if (delay < 0 || left < delay)
        {
            delay = left;
        }
    }
    return delay;
}
