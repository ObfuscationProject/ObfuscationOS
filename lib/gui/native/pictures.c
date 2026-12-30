/* FRAME paces drawing. Only BUFFER_RELEASED returns a picture for writing. */
#include "access.h"
#include "shell.h"
#include "window.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

static int retire(gui_window* window, struct picture* picture)
{
    int result;
    do
    {
        result = ioctl(window->fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)picture->number);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
    {
        return -1;
    }
    if (picture->length)
    {
        munmap(picture->canvas.pixels, picture->length);
    }
    *picture = (struct picture){0};
    return 0;
}

static int allocate(gui_window* window, struct picture* picture)
{
    struct gui_native* client = &window->client;
    struct ok_window_budget space = gui_native_space(window->fd);
    uint32_t area = client->width * client->height;
    int service = window->reserved && space.service_pixels >= area;
    /* The snapshot includes all other connections opened by this PID. */
    uint32_t room = client->displayed_width ? space.available_pixels : space.pair_pixels;
    if (!service && (!room || (window->whole && room < area)))
    {
        errno = ENOSPC;
        return -1;
    }
    if (!service && area > room)
    {
        int width = client->width, height = client->height;
        gui_native_fit(&width, &height, room);
        gui_native_configure(client, width, height, client->serial);
    }
    struct ok_window_buffer request = {
        .flags = service ? OK_WINDOW_BUFFER_SERVICE : 0,
        .size = sizeof(request),
        .window = window->client.window,
        .width = window->client.width,
        .height = window->client.height,
        .format = window->transparent ? OK_WINDOW_FORMAT_ARGB8888 : OK_WINDOW_FORMAT_XRGB8888
    };
    while (native_request(window, OK_WINDOW_IOC_CREATE_BUFFER, &request) < 0)
    {
        gui_window* root = window->parent ? window->parent : window;
        uint32_t pixels = request.width * request.height;
        if (errno == EOVERFLOW && window->whole)
        {
            errno = ENOSPC;
        }
        if (errno != EOVERFLOW || pixels <= 1)
        {
            return -1;
        }
        root->max_pixels = gui_native_overflow(window->fd, pixels);
        int width = request.width, height = request.height;
        native_fit(window, &width, &height);
        gui_native_configure(&window->client, width, height, window->client.serial);
        request.width = width;
        request.height = height;
    }
    picture->number = request.buffer;
    if (!request.buffer || request.pitch % 4 || request.pitch < request.width * 4
        || request.length < (uint64_t)request.pitch * request.height || request.length > SIZE_MAX
        || request.offset > UINT32_MAX)
    {
        errno = EPROTO;
        return -1;
    }
    void* pixels =
        mmap(NULL, (size_t)request.length, PROT_READ | PROT_WRITE, MAP_SHARED, window->fd, (off_t)request.offset);
    if (pixels == MAP_FAILED)
    {
        return -1;
    }
    picture->length = (size_t)request.length;
    gui_canvas_init(&picture->canvas, pixels, window->client.width, window->client.height, request.pitch / 4);
    return 0;
}

static void paint(void* user, gui_canvas* canvas)
{
    gui_window* window = user;
    unsigned access = (window->parent ? window->parent : window)->access;
    canvas->contrast = (access & GUI_CONTRAST) != 0;
    canvas->reduced_motion = (access & GUI_LESS_MOTION) != 0;
    if (!window->paints_background)
    {
        gui_fill(canvas, 0, 0, canvas->width, canvas->height, GUI_CANVAS_BG);
    }
    if (window->handlers.draw && !window->quit)
    {
        window->handlers.draw(window->user, canvas);
    }
    if (window->transparent)
    {
        gui_rect r = canvas->bounds;
        for (int y = r.y; y < r.y + r.height; ++y)
        {
            uint32_t* row = canvas->pixels + (size_t)y * canvas->stride;
            for (int x = r.x; x < r.x + r.width; ++x)
            {
                row[x] = row[x] == GUI_TRANSPARENT ? 0 : row[x] | 0xff000000u;
            }
        }
    }
}

int native_trim(gui_window* window, int pressure)
{
    struct gui_native* client = &window->client;
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        struct picture* old = &window->pictures[i];
        /* Wallpaper is repainted in full and changes rarely. */
        if (old->number && !client->busy[i]
            && (((pressure || (window->whole && !window->reserved))
                 && (!client->retry_ms || client->retry_slot != (int)i))
                || (window->state & OK_WINDOW_STATE_MINIMIZED) || old->canvas.width != client->width
                || old->canvas.height != client->height))
        {
            if (retire(window, old) < 0)
            {
                return -1;
            }
            client->age[i] = (gui_buffer_age){0};
        }
    }
    return 0;
}

static void reclaim(gui_window* window)
{
    gui_window* root = window->parent ? window->parent : window;
    native_trim(root, 1);
    for (gui_window* child = root->popups; child; child = child->sibling)
    {
        native_trim(child, 1);
    }
}

static void fallback(gui_window* window)
{
    gui_window* parent = window->parent;
    if (window->client.failures >= GUI_PRESSURE_LIMIT && parent && parent->menu == window)
    {
        window->closing = 1;
        parent->menu = NULL;
        parent->handlers.widgets->menu_popup = 0;
        parent->inline_menu = 1;
        gui_window_redraw(parent);
    }
}

int native_draw(gui_window* window)
{
    struct gui_native* client = &window->client;
    int slot = gui_native_slot(client);
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        struct picture* old = &window->pictures[i];
        /* A release can make another allocation unnecessary during backoff. */
        if (slot >= 0 && !window->pictures[slot].number && old->number && !client->busy[i])
        {
            slot = (int)i;
        }
    }
    if (slot < 0 || gui_native_timeout(client, gui_now_ms()) > 0)
    {
        return 0;
    }
    struct picture* picture = &window->pictures[slot];
    if (!picture->number && allocate(window, picture) < 0)
    {
        int error = errno;
        if (picture->number && retire(window, picture) < 0)
        {
            return -1;
        }
        if (error != ENOMEM && error != ENOSPC)
        {
            errno = error;
            return -1;
        }
        reclaim(window);
        gui_native_pressure(client, slot, gui_now_ms());
        fallback(window);
        return 0;
    }
    window->painting = 1;
    gui_paint_buffer(&picture->canvas, &client->age[slot], paint, window);
    window->painting = 0;
    if (window->quit || window->closing || (window->parent && window->parent->quit))
    {
        return 0;
    }
    window->digest = gui_frame_digest(&picture->canvas, window->secret && window->secret(window->user));
    int result = gui_native_present(client, window->fd, slot, picture->number, gui_now_ms());
    gui_window* owner = window->parent ? window->parent : window;
    if (result > 0 && owner->handlers.widgets && (owner->menu == window || (owner == window && owner->inline_menu)))
    {
        owner->handlers.widgets->menu_pending = 0;
    }
    if (!result && (errno == ENOMEM || errno == ENOSPC))
    {
        reclaim(window);
        fallback(window);
    }
    gui_window_damage(window, &window->next);
    window->next.count = 0;
    return result;
}

void native_unmap(gui_window* window)
{
    /* DESTROY_WINDOW retires even the picture still on screen. */
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        struct picture* picture = &window->pictures[i];
        if (picture->length)
        {
            munmap(picture->canvas.pixels, picture->length);
        }
    }
}
