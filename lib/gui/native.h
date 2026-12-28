/* Client state for one /dev/windows window. The caller owns the mappings. */
#ifndef OK_GUI_NATIVE_H
#define OK_GUI_NATIVE_H

#include <ok/uapi/input.h>
#include <ok/uapi/window.h>
#include "gui.h"

#include <errno.h>
#include <sys/ioctl.h>

#include <string.h>

_Static_assert(OK_WINDOW_UAPI_VERSION == 3 && sizeof(struct ok_window_event) == 56, "window interface");

static inline struct ok_window_budget gui_native_space(int fd)
{
    struct ok_window_budget b = {.size = sizeof(b)};
    int status;
    do
    {
        status = ioctl(fd, OK_WINDOW_IOC_GET_BUDGET, &b);
    } while (status < 0 && errno == EINTR);
    return status ? (struct ok_window_budget){0} : b;
}

static inline uint32_t gui_native_budget(int fd)
{
    return gui_native_space(fd).max_pixels;
}

/* Fit the same aspect ratio without floating point or a zero edge. */
static inline void gui_native_fit(int* width, int* height, uint32_t limit)
{
    if (!limit || (uint32_t)*width * *height <= limit)
    {
        return;
    }
    int low = 0, high = 16384;
    while (low + 1 < high)
    {
        int scale = (low + high) / 2;
        int w = (*width * scale + 16383) / 16384;
        int h = (*height * scale + 16383) / 16384;
        if ((uint32_t)w * h <= limit)
        {
            low = scale;
        }
        else
        {
            high = scale;
        }
    }
    *width = (*width * low + 16383) / 16384;
    *height = (*height * low + 16383) / 16384;
}

static inline uint32_t gui_native_overflow(int fd, uint32_t pixels)
{
    uint32_t limit = gui_native_budget(fd);
    return limit && limit < pixels ? limit : pixels / 2;
}

struct gui_native
{
    uint32_t window, serial;
    int width, height, displayed_width, displayed_height;
    gui_buffer_age age[OK_WINDOW_MAX_BUFFERS];
    uint32_t busy[OK_WINDOW_MAX_BUFFERS];
    gui_damage pending;
    int waiting, retry_ms, retry_slot, failures;
    uint32_t refused_at;
    int left_down;
    uint32_t left_serial;
};

static inline void gui_native_damage(struct gui_native* client, gui_rect rect)
{
    gui_damage_add(&client->pending, client->width, client->height, rect);
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        if (client->age[i].valid)
        {
            gui_damage_add(&client->age[i].missed, client->width, client->height, rect);
        }
    }
}

static inline void gui_native_configure(struct gui_native* client, int width, int height, uint32_t serial)
{
    if (client->serial != serial || client->width != width || client->height != height)
    {
        client->failures = client->retry_ms = 0;
    }
    client->serial = serial;
    if (client->width != width || client->height != height)
    {
        client->width = width;
        client->height = height;
        client->pending.count = 0;
        for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
        {
            client->age[i] = (gui_buffer_age){0};
        }
        gui_native_damage(client, (gui_rect){0, 0, width, height});
    }
}

/* A frame and the return of a buffer are independent events. */
#define GUI_PRESSURE_LIMIT 6

static inline int gui_native_slot(const struct gui_native* client)
{
    if (!client->waiting && client->pending.count && client->failures < GUI_PRESSURE_LIMIT)
    {
        /* Reuse the painted buffer even if another was just released. */
        if (client->retry_ms && !client->busy[client->retry_slot])
        {
            return client->retry_slot;
        }
        for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
        {
            if (!client->busy[i])
            {
                return (int)i;
            }
        }
    }
    return -1;
}

static inline int gui_native_timeout(const struct gui_native* client, uint32_t now)
{
    if (!client->retry_ms || gui_native_slot(client) < 0)
    {
        return -1;
    }
    uint32_t elapsed = now - client->refused_at;
    return elapsed >= (uint32_t)client->retry_ms ? 0 : client->retry_ms - (int)elapsed;
}

static inline void gui_native_retry(struct gui_native* client, int slot, uint32_t now)
{
    client->retry_slot = slot;
    client->refused_at = now;
    client->retry_ms = client->retry_ms ? 2 * client->retry_ms : 25;
    if (client->retry_ms > 1000)
    {
        client->retry_ms = 1000;
    }
}

static inline void gui_native_pressure(struct gui_native* client, int slot, uint32_t now)
{
    if (++client->failures >= GUI_PRESSURE_LIMIT)
    {
        client->retry_ms = 0;
        return;
    }
    gui_native_retry(client, slot, now);
}

/* Send only what changed since acceptance, even after a full buffer repair. */
static inline int gui_native_present(struct gui_native* client, int fd, int slot, uint32_t buffer, uint32_t now)
{
    struct ok_window_present record = {.size = sizeof(record), .window = client->window, .buffer = buffer};
    _Static_assert(sizeof(client->pending.rects) / sizeof(gui_rect) <= OK_WINDOW_MAX_DAMAGE, "window damage limit");
    record.serial = client->serial;
    for (int i = 0; i < client->pending.count; ++i)
    {
        gui_rect r = client->pending.rects[i];
        if (r.width == client->width && r.height == client->height)
        {
            break; /* Zero rectangles means everything. */
        }
        record.damage[record.damage_count++] = (struct ok_window_rectangle){r.x, r.y, r.width, r.height};
    }
    int result;
    do
    {
        result = ioctl(fd, OK_WINDOW_IOC_PRESENT, &record);
    } while (result < 0 && errno == EINTR);
    if (result != 0)
    {
        if (errno != EAGAIN && errno != EBUSY && errno != ENOSPC && errno != ENOMEM)
        {
            return -1;
        }
        if (errno == EBUSY)
        {
            client->busy[slot] = buffer; /* The service still owns it. */
        }
        if (errno == ENOSPC || errno == ENOMEM)
        {
            gui_native_pressure(client, slot, now);
        }
        else
        {
            gui_native_retry(client, slot, now);
        }
        return 0;
    }
    client->retry_ms = 0;
    client->failures = 0;
    client->busy[slot] = buffer;
    client->waiting = 1;
    client->displayed_width = client->width;
    client->displayed_height = client->height;
    client->pending.count = 0;
    return 1;
}

enum gui_native_action
{
    GUI_NATIVE_NONE,
    GUI_NATIVE_PRESS,
    GUI_NATIVE_RELEASE,
    GUI_NATIVE_CANCEL,
    GUI_NATIVE_FRAME
};

static inline int gui_native_cancelled_release(const struct gui_native* client, const struct ok_window_event* event)
{
    if (event->values[1])
    {
        return 0;
    }
    if (event->flags & OK_WINDOW_RELEASE_CANCELLED)
    {
        return 1;
    }
    /* The coalesced leave can arrive after this edge. */
    int x = event->values[2], y = event->values[3];
    return x < 0 || y < 0 || x >= client->displayed_width || y >= client->displayed_height;
}

static inline enum gui_native_action gui_native_event(struct gui_native* client, const struct ok_window_event* event)
{
    /* Loss concerns the whole connection, even when another window has focus. */
    if (event->type != OK_WINDOW_EVENT_SYNC_LOST && event->window != client->window)
    {
        return GUI_NATIVE_NONE;
    }
    switch (event->type)
    {
        case OK_WINDOW_EVENT_CONFIGURE:
            gui_native_configure(client, event->values[0], event->values[1], event->serial);
            break;
        case OK_WINDOW_EVENT_BUFFER_RELEASED:
            for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
            {
                if (client->busy[i] == (uint32_t)event->values[0])
                {
                    client->busy[i] = 0;
                    client->failures = 0;
                }
            }
            break;
        case OK_WINDOW_EVENT_FRAME:
            if (client->waiting)
            {
                client->waiting = 0;
                return GUI_NATIVE_FRAME;
            }
            break;
        case OK_WINDOW_EVENT_BUTTON:
            if (event->values[0] != OK_INPUT_BTN_LEFT)
            {
                break;
            }
            if (event->values[1] == 1)
            {
                client->left_serial = event->serial;
                client->left_down = 1;
                return GUI_NATIVE_PRESS;
            }
            if (client->left_down && event->serial == client->left_serial)
            {
                client->left_down = 0;
                return event->values[1] || gui_native_cancelled_release(client, event) ? GUI_NATIVE_CANCEL
                                                                                       : GUI_NATIVE_RELEASE;
            }
            break;
        case OK_WINDOW_EVENT_SYNC_LOST:
        case OK_WINDOW_EVENT_FOCUS:
        case OK_WINDOW_EVENT_POINTER:
            if (client->left_down
                && (event->type == OK_WINDOW_EVENT_SYNC_LOST
                    || (event->type == OK_WINDOW_EVENT_FOCUS && !event->values[0])
                    || (event->type == OK_WINDOW_EVENT_POINTER && !event->values[2])))
            {
                client->left_down = 0;
                return GUI_NATIVE_CANCEL;
            }
            break;
    }
    return GUI_NATIVE_NONE;
}

#endif
