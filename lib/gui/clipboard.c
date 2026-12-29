/*
 * The window's clipboard: wl_data_device, its sources and offers, and the
 * pipes between clients. A peer may be slow, stopped or gone, so nothing
 * waits for it: descriptors are non-blocking, the window's loop polls them,
 * and a paste ends after GUI_CLIPBOARD_TIMEOUT_MS. What is
 * received is limited to GUI_PASTE_LIMIT.
 */
#define _GNU_SOURCE
#include "clipboard.h"

#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

/* The type every client offers and takes first (DESKTOP_CONTRACT.md); the
 * others are plain names of the same bytes. */
static const char* const text_types[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};

enum
{
    TYPE_COUNT = sizeof(text_types) / sizeof(text_types[0])
};

/* Copied text, shared by the source and the transfers it still feeds. */
struct shared_text
{
    int references;
    size_t length;
    char data[];
};

struct offer
{
    struct wl_data_offer* proxy;
    unsigned types; /* bit per text_types entry */
};

struct sending
{
    int fd; /* -1: free */
    struct shared_text* text;
    size_t done;
    int64_t deadline;
};

enum paste_state
{
    PASTE_NONE,
    PASTE_READING,
    PASTE_ANSWERED
};

struct gui_clip
{
    void (*paste)(void* context, const char* text, size_t length, int error);
    void* context;
    struct wl_data_device_manager* manager;
    struct wl_data_device* device;
    uint32_t version, serial;
    int serial_valid;
    struct wl_data_source* source; /* ours, while it is the selection */
    struct shared_text* text;
    struct offer introduced, selection;
    struct sending sends[GUI_CLIP_SENDS];
    /* the paste in progress, or its answer for the next loop pass */
    enum paste_state state;
    int fd, error;
    char* data;
    size_t length, capacity;
    int64_t deadline;
};

static int64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ? -1 : 0;
}

static void release_text(struct shared_text* text)
{
    if (text && --text->references == 0)
    {
        free(text);
    }
}

struct gui_clip* gui_clip_new(void (*paste)(void* context, const char* text, size_t length, int error), void* context)
{
    struct gui_clip* clip = calloc(1, sizeof(*clip));
    if (!clip)
    {
        return NULL;
    }
    clip->paste = paste;
    clip->context = context;
    clip->fd = -1;
    for (int index = 0; index < GUI_CLIP_SENDS; ++index)
    {
        clip->sends[index].fd = -1;
    }
    return clip;
}

/* ---- sending ------------------------------------------------------------ */

static void end_send(struct sending* sending)
{
    close(sending->fd);
    sending->fd = -1;
    release_text(sending->text);
    sending->text = NULL;
}

/* Writes what the pipe takes; the end of the text closes it (the reader's
 * end of file), and so does a reader that went away. */
static void feed(struct sending* sending)
{
    while (sending->done < sending->text->length)
    {
        ssize_t wrote = write(sending->fd, sending->text->data + sending->done, sending->text->length - sending->done);
        if (wrote < 0 && errno == EINTR)
        {
            continue;
        }
        if (wrote < 0 && errno == EAGAIN)
        {
            return;
        }
        if (wrote <= 0)
        {
            break;
        }
        sending->done += (size_t)wrote;
        sending->deadline = now_ms() + GUI_CLIPBOARD_TIMEOUT_MS;
    }
    end_send(sending);
}

static void source_target(void* data, struct wl_data_source* source, const char* type)
{
    (void)data, (void)source, (void)type;
}

static void source_send(void* data, struct wl_data_source* source, const char* type, int32_t fd)
{
    struct gui_clip* clip = data;
    int known = 0;
    for (int index = 0; index < TYPE_COUNT; ++index)
    {
        known |= !strcmp(type, text_types[index]);
    }
    if (known && source == clip->source && set_nonblocking(fd) == 0)
    {
        for (int index = 0; index < GUI_CLIP_SENDS; ++index)
        {
            struct sending* sending = &clip->sends[index];
            if (sending->fd >= 0)
            {
                continue;
            }
            sending->fd = fd;
            sending->text = clip->text;
            ++clip->text->references;
            sending->done = 0;
            sending->deadline = now_ms() + GUI_CLIPBOARD_TIMEOUT_MS;
            feed(sending);
            return;
        }
    }
    close(fd);
}

static void drop_source(struct gui_clip* clip)
{
    if (clip->source)
    {
        wl_data_source_destroy(clip->source);
    }
    clip->source = NULL;
    release_text(clip->text);
    clip->text = NULL;
}

static void source_cancelled(void* data, struct wl_data_source* source)
{
    struct gui_clip* clip = data;
    if (source == clip->source)
    {
        drop_source(clip); /* another client copied, or the copy was refused */
    }
    else
    {
        wl_data_source_destroy(source);
    }
}

static void source_unused(void* data, struct wl_data_source* source)
{
    (void)data, (void)source;
}

static void source_action(void* data, struct wl_data_source* source, uint32_t action)
{
    (void)data, (void)source, (void)action;
}

static const struct wl_data_source_listener source_listener = {
    .target = source_target,
    .send = source_send,
    .cancelled = source_cancelled,
    .dnd_drop_performed = source_unused,
    .dnd_finished = source_unused,
    .action = source_action,
};

void gui_clip_serial(struct gui_clip* clip, uint32_t serial)
{
    clip->serial = serial;
    clip->serial_valid = 1;
}

int gui_clip_copy(struct gui_clip* clip, const char* text, size_t length)
{
    if (!clip->device || !clip->serial_valid)
    {
        errno = ENOTCONN;
        return -1;
    }
    if (length > GUI_PASTE_LIMIT)
    {
        errno = EFBIG;
        return -1;
    }
    struct shared_text* shared = malloc(sizeof(*shared) + length);
    struct wl_data_source* source = shared ? wl_data_device_manager_create_data_source(clip->manager) : NULL;
    if (!source)
    {
        free(shared);
        errno = ENOMEM;
        return -1;
    }
    shared->references = 1;
    shared->length = length;
    memcpy(shared->data, text, length);
    wl_data_source_add_listener(source, &source_listener, clip);
    for (int index = 0; index < TYPE_COUNT; ++index)
    {
        wl_data_source_offer(source, text_types[index]);
    }
    wl_data_device_set_selection(clip->device, source, clip->serial);
    /* The compositor cancels the previous source; its event finds it gone. */
    drop_source(clip);
    clip->source = source;
    clip->text = shared;
    return 0;
}

/* ---- offers --------------------------------------------------------------- */

static void offer_type(void* data, struct wl_data_offer* proxy, const char* type)
{
    struct gui_clip* clip = data;
    struct offer* offer = proxy == clip->introduced.proxy ? &clip->introduced : &clip->selection;
    if (proxy != offer->proxy)
    {
        return;
    }
    for (int index = 0; index < TYPE_COUNT; ++index)
    {
        if (!strcmp(type, text_types[index]))
        {
            offer->types |= 1u << index;
        }
    }
}

static void offer_actions(void* data, struct wl_data_offer* proxy, uint32_t actions)
{
    (void)data, (void)proxy, (void)actions;
}

static const struct wl_data_offer_listener offer_listener = {
    .offer = offer_type,
    .source_actions = offer_actions,
    .action = offer_actions,
};

static void drop_offer(struct offer* offer)
{
    if (offer->proxy)
    {
        wl_data_offer_destroy(offer->proxy);
    }
    offer->proxy = NULL;
    offer->types = 0;
}

static void device_offer(void* data, struct wl_data_device* device, struct wl_data_offer* proxy)
{
    (void)device;
    struct gui_clip* clip = data;
    drop_offer(&clip->introduced);
    clip->introduced.proxy = proxy;
    wl_data_offer_add_listener(proxy, &offer_listener, clip);
}

static void device_selection(void* data, struct wl_data_device* device, struct wl_data_offer* proxy)
{
    (void)device;
    struct gui_clip* clip = data;
    drop_offer(&clip->selection);
    if (proxy && proxy == clip->introduced.proxy)
    {
        clip->selection = clip->introduced;
        clip->introduced.proxy = NULL;
        clip->introduced.types = 0;
    }
}

/* Drag and drop: an offer that enters is dropped, never accepted. */
static void device_enter(
    void* data,
    struct wl_data_device* device,
    uint32_t serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y,
    struct wl_data_offer* proxy
)
{
    (void)device, (void)serial, (void)surface, (void)x, (void)y, (void)proxy;
    drop_offer(&((struct gui_clip*)data)->introduced);
}

static void device_leave(void* data, struct wl_data_device* device)
{
    (void)data, (void)device;
}

static void device_motion(void* data, struct wl_data_device* device, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)data, (void)device, (void)time, (void)x, (void)y;
}

static const struct wl_data_device_listener device_listener = {
    .data_offer = device_offer,
    .enter = device_enter,
    .leave = device_leave,
    .motion = device_motion,
    .drop = device_leave,
    .selection = device_selection,
};

void gui_clip_bind(struct gui_clip* clip, struct wl_registry* registry, uint32_t name, uint32_t version)
{
    clip->version = version < 3 ? version : 3;
    clip->manager = wl_registry_bind(registry, name, &wl_data_device_manager_interface, clip->version);
}

void gui_clip_seat(struct gui_clip* clip, struct wl_seat* seat)
{
    if (!clip->manager || clip->device)
    {
        return;
    }
    clip->device = wl_data_device_manager_get_data_device(clip->manager, seat);
    wl_data_device_add_listener(clip->device, &device_listener, clip);
}

/* ---- pasting ---------------------------------------------------------------- */

static void end_read(struct gui_clip* clip)
{
    if (clip->fd >= 0)
    {
        close(clip->fd);
    }
    clip->fd = -1;
    free(clip->data);
    clip->data = NULL;
    clip->length = clip->capacity = 0;
    clip->state = PASTE_NONE;
}

static void answer(struct gui_clip* clip, int error)
{
    if (clip->fd >= 0)
    {
        close(clip->fd);
    }
    clip->fd = -1;
    clip->error = error;
    clip->state = PASTE_ANSWERED;
}

void gui_clip_paste(struct gui_clip* clip)
{
    end_read(clip); /* a new request replaces one still unanswered */
    if (clip->text)
    {
        /* Our own copy: no detour through a pipe to ourselves. */
        clip->data = malloc(clip->text->length + 1);
        if (clip->data)
        {
            memcpy(clip->data, clip->text->data, clip->text->length);
            clip->length = clip->text->length;
        }
        answer(clip, clip->data ? 0 : ENOMEM);
        return;
    }
    int type = 0;
    while (type < TYPE_COUNT && !(clip->selection.types & (1u << type)))
    {
        ++type;
    }
    if (!clip->selection.proxy || type == TYPE_COUNT)
    {
        answer(clip, ENOENT);
        return;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0)
    {
        answer(clip, errno);
        return;
    }
    if (set_nonblocking(fds[0]) != 0)
    { /* the owner's end stays blocking: it may be any program */
        int error = errno;
        close(fds[0]);
        close(fds[1]);
        answer(clip, error);
        return;
    }
    wl_data_offer_receive(clip->selection.proxy, text_types[type], fds[1]);
    close(fds[1]);
    clip->fd = fds[0];
    clip->state = PASTE_READING;
    clip->deadline = now_ms() + GUI_CLIPBOARD_TIMEOUT_MS;
}

static void read_some(struct gui_clip* clip)
{
    for (int round = 0; round < 16; ++round)
    { /* then the window gets its turn */
        if (clip->length == clip->capacity)
        {
            size_t grown = clip->capacity ? clip->capacity * 2 : 4096;
            char* next = realloc(clip->data, grown);
            if (!next)
            {
                answer(clip, ENOMEM);
                return;
            }
            clip->data = next;
            clip->capacity = grown;
        }
        ssize_t got = read(clip->fd, clip->data + clip->length, clip->capacity - clip->length);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got < 0 && errno == EAGAIN)
        {
            return;
        }
        if (got < 0)
        {
            answer(clip, errno);
            return;
        }
        if (got == 0)
        {
            answer(clip, 0);
            return;
        }
        clip->length += (size_t)got;
        if (clip->length > GUI_PASTE_LIMIT)
        {
            answer(clip, EFBIG);
            return;
        }
    }
}

/* ---- the loop ------------------------------------------------------------- */

static void lower(int* timeout_ms, int64_t deadline, int64_t now)
{
    int left = deadline <= now ? 0 : (int)(deadline - now);
    if (*timeout_ms < 0 || left < *timeout_ms)
    {
        *timeout_ms = left;
    }
}

int gui_clip_prepare(struct gui_clip* clip, struct pollfd fds[GUI_CLIP_POLLS], int* timeout_ms)
{
    int count = 0;
    int64_t now = now_ms();
    if (clip->state == PASTE_ANSWERED)
    {
        *timeout_ms = 0;
    }
    if (clip->state == PASTE_READING)
    {
        fds[count++] = (struct pollfd){.fd = clip->fd, .events = POLLIN};
        lower(timeout_ms, clip->deadline, now);
    }
    for (int index = 0; index < GUI_CLIP_SENDS; ++index)
    {
        if (clip->sends[index].fd < 0)
        {
            continue;
        }
        fds[count++] = (struct pollfd){.fd = clip->sends[index].fd, .events = POLLOUT};
        lower(timeout_ms, clip->sends[index].deadline, now);
    }
    return count;
}

static int ready(const struct pollfd* fds, int count, int fd)
{
    for (int index = 0; index < count; ++index)
    {
        if (fds[index].fd == fd)
        {
            return fds[index].revents != 0;
        }
    }
    return 0;
}

void gui_clip_dispatch(struct gui_clip* clip, const struct pollfd* fds, int count)
{
    int64_t now = now_ms();
    for (int index = 0; index < GUI_CLIP_SENDS; ++index)
    {
        struct sending* sending = &clip->sends[index];
        if (sending->fd < 0)
        {
            continue;
        }
        if (ready(fds, count, sending->fd))
        {
            feed(sending);
        }
        else if (now >= sending->deadline)
        {
            end_send(sending); /* the reader stopped reading */
        }
    }
    if (clip->state == PASTE_READING)
    {
        if (now >= clip->deadline)
        {
            answer(clip, ETIMEDOUT);
        }
        else if (ready(fds, count, clip->fd))
        {
            read_some(clip);
        }
    }
    if (clip->state != PASTE_ANSWERED)
    {
        return;
    }
    /* A program that ended before it wrote its text looks like one that wrote none. */
    int error = clip->error ? clip->error : clip->length ? 0 : ENOENT;
    char* data = clip->data;
    size_t length = error ? 0 : clip->length;
    clip->data = NULL;
    end_read(clip);
    if (clip->paste) /* may ask again */
    {
        clip->paste(clip->context, data && !error ? data : "", length, error);
    }
    free(data);
}

/* Leave later input on the default queue. Flush receive and keep both
 * directions of the display and all existing transfers moving. */
void gui_clip_wait(struct gui_clip* clip, struct wl_display* display)
{
    struct wl_event_queue* queue = NULL;
    if (clip->state == PASTE_READING && !(queue = wl_display_create_queue(display)))
    {
        answer(clip, ENOMEM);
    }
    while (clip->state == PASTE_READING)
    {
        if (wl_display_prepare_read_queue(display, queue) < 0)
        {
            answer(clip, EIO);
            break;
        }
        struct pollfd fds[1 + GUI_CLIP_POLLS] = {{.fd = wl_display_get_fd(display), .events = POLLIN}};
        if (wl_display_flush(display) < 0)
        {
            if (errno != EAGAIN)
            {
                wl_display_cancel_read(display);
                answer(clip, EIO);
                break;
            }
            fds[0].events |= POLLOUT;
        }
        int timeout = -1;
        int count = gui_clip_prepare(clip, fds + 1, &timeout);
        int result = poll(fds, count + 1, timeout);
        if (result > 0 && fds[0].revents & (POLLIN | POLLERR | POLLHUP))
        {
            if (wl_display_read_events(display) < 0)
            {
                answer(clip, EIO);
                break;
            }
        }
        else
        {
            int error = errno;
            wl_display_cancel_read(display);
            if (result < 0)
            {
                if (error == EINTR)
                {
                    continue;
                }
                answer(clip, error);
                break;
            }
        }
        gui_clip_dispatch(clip, fds + 1, count);
        if (clip->state == PASTE_NONE)
        {
            break;
        }
    }
    if (queue)
    {
        wl_event_queue_destroy(queue);
    }
    if (clip->state == PASTE_ANSWERED)
    {
        gui_clip_dispatch(clip, NULL, 0);
    }
}

/* Copy and Close may be in the same dispatch. Give the compositor its send request
 * after the input proxies are gone, then drain large copies with a fixed deadline. */
void gui_clip_finish_copy(struct gui_clip* clip, struct wl_display* display)
{
    if (!clip || !clip->source || wl_display_roundtrip(display) < 0)
    {
        return;
    }
    int64_t deadline = now_ms() + GUI_CLIPBOARD_TIMEOUT_MS;
    for (int i = 0; i < GUI_CLIP_SENDS; ++i)
    {
        struct sending* sending = &clip->sends[i];
        while (sending->fd >= 0)
        {
            struct pollfd fd = {.fd = sending->fd, .events = POLLOUT};
            int timeout = -1;
            lower(&timeout, deadline, now_ms());
            if (!timeout || poll(&fd, 1, timeout) <= 0)
            {
                return;
            }
            feed(sending);
        }
    }
}

void gui_clip_free(struct gui_clip* clip)
{
    if (!clip)
    {
        return;
    }
    end_read(clip);
    for (int index = 0; index < GUI_CLIP_SENDS; ++index)
    {
        if (clip->sends[index].fd >= 0)
        {
            end_send(&clip->sends[index]);
        }
    }
    drop_source(clip);
    drop_offer(&clip->introduced);
    drop_offer(&clip->selection);
    if (clip->device)
    {
        clip->version >= 2 ? wl_data_device_release(clip->device) : wl_data_device_destroy(clip->device);
    }
    if (clip->manager)
    {
        wl_data_device_manager_destroy(clip->manager);
    }
    free(clip);
}
