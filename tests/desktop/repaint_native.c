/* Run each program's native event loop. Compare both the submitted picture
 * and a screen updated by PRESENT damage with a fresh drawing. */
#define _GNU_SOURCE
#include "native/window.h"
#include "repaint_driver.h"
#include "shell.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct buffer
{
    uint32_t id;
    size_t length;
    uint32_t* pixels;
    int busy;
};

struct surface
{
    uint32_t id, serial, width, height;
    int configure, frame, dismissed;
    struct buffer buffers[OK_WINDOW_MAX_BUFFERS];
    struct buffer* front;
    uint32_t *screen, *full;
};

static struct surface surfaces[OK_WINDOW_MAX_WINDOWS];
static ti_event queue[32];
static unsigned head, tail, frames, ticks, last_window, last_buffer, press, held, held_window;
static int connected, focused, desktop, editor, terminal, greeter, layers;
static int refused, raced;
static gui_window* root;
static char clipboard[OK_WINDOW_MAX_CLIPBOARD];
static size_t length;

int __real_close(int fd);
int __real_ioctl(int fd, unsigned long request, ...);
int __real_poll(struct pollfd* fds, nfds_t count, int timeout);
int __real_gui_window_run(gui_window* window);

static struct surface* lookup(uint32_t id)
{
    for (unsigned i = 0; i < OK_WINDOW_MAX_WINDOWS; ++i)
    {
        if (surfaces[i].id == id)
        {
            return &surfaces[i];
        }
    }
    return NULL;
}

static struct buffer* buffer_of(uint32_t id)
{
    for (unsigned i = 0; i < OK_WINDOW_MAX_WINDOWS; ++i)
    {
        for (unsigned j = 0; j < OK_WINDOW_MAX_BUFFERS; ++j)
        {
            if (id && surfaces[i].buffers[j].id == id)
            {
                return &surfaces[i].buffers[j];
            }
        }
    }
    return NULL;
}

static ti_event* send_event(unsigned type, unsigned window, int a, int b, int c, int d)
{
    assert(tail < sizeof(queue) / sizeof(*queue));
    ti_event* event = &queue[tail++];
    *event = (ti_event){
        .size = sizeof(*event),
        .type = type,
        .window = window,
        .milliseconds = ticks,
        .values = {a, b, c, d}
    };
    return event;
}

int repaint_open(int flags)
{
    assert(flags == (O_RDWR | O_CLOEXEC | O_NONBLOCK) && !connected);
    return REPAINT_FD;
}

int __wrap_close(int fd)
{
    if (fd != REPAINT_FD)
    {
        return __real_close(fd);
    }
    assert(!surfaces[0].id);
    connected = 0;
    return 0;
}

ssize_t repaint_read(void* data, size_t size)
{
    assert(connected && size >= sizeof(ti_event));
    ti_event* out = data;
    for (unsigned i = 0; i < OK_WINDOW_MAX_WINDOWS; ++i)
    {
        struct surface* s = &surfaces[i];
        if (s->configure)
        {
            s->configure = 0;
            *out = (ti_event){
                .size = sizeof(*out),
                .type = OK_WINDOW_EVENT_CONFIGURE,
                .window = s->id,
                .serial = s->serial,
                .values = {
                    s->width,
                    s->height,
                    i && !layers    ? 603
                    : s->serial > 1 ? OK_WINDOW_STATE_MAXIMIZED
                                    : 0
                }
            };
            return sizeof(*out);
        }
    }
    while (head < tail)
    {
        *out = queue[head++];
        if (editor && repaint_step == 4 && out->type == OK_WINDOW_EVENT_BUTTON)
        {
            if (out->values[1])
            {
                assert(root->handlers.widgets->menu_open >= 0);
            }
            else
            {
                assert(!root->buttons && !root->repeat.held);
                assert(root->handlers.widgets->menu_open < 0 && !root->menu);
            }
        }
        if (lookup(out->window))
        {
            return sizeof(*out);
        }
    }
    head = tail = 0;
    errno = EAGAIN;
    return -1;
}

void* __wrap_mmap(void* address, size_t size, int prot, int flags, int fd, off_t offset)
{
    assert(fd == REPAINT_FD && !address && prot == (PROT_READ | PROT_WRITE) && flags == MAP_SHARED);
    struct buffer* b = buffer_of(offset / 4096);
    assert(b && !b->pixels && offset == (off_t)b->id * 4096 && size == b->length);
    b->pixels = calloc(1, size);
    assert(b->pixels);
    return b->pixels;
}

int __wrap_munmap(void* address, size_t size)
{
    for (unsigned i = 0; i < OK_WINDOW_MAX_WINDOWS; ++i)
    {
        for (unsigned j = 0; j < OK_WINDOW_MAX_BUFFERS; ++j)
        {
            struct buffer* b = &surfaces[i].buffers[j];
            if (b->pixels == address)
            {
                assert(address && size == b->length);
                free(address);
                b->pixels = NULL;
                return 0;
            }
        }
    }
    abort();
}

static gui_window* owner(struct surface* s)
{
    gui_window* w = root;
    if (s->id != root->client.window)
    {
        w = root->popups;
        while (w && w->client.window != s->id)
        {
            w = w->sibling;
        }
    }
    assert(w && !w->closing && w->handlers.draw);
    return w;
}

static void compare(struct surface* s)
{
    gui_window* w = owner(s);
    gui_canvas canvas;
    gui_canvas_init(&canvas, s->full, s->width, s->height, s->width);
    gui_fill(&canvas, 0, 0, s->width, s->height, GUI_CANVAS_BG);
    w->handlers.draw(w->user, &canvas);
    for (unsigned i = 0; i < s->width * s->height; ++i)
    {
        uint32_t pixel = s->full[i];
        if (w->transparent)
        {
            pixel = pixel == GUI_TRANSPARENT ? 0 : pixel | 0xff000000u;
        }
        if (pixel != s->screen[i] || pixel != s->front->pixels[i])
        {
            fprintf(
                stderr,
                "step %u window %u stale %s at %u,%u after %s\n",
                repaint_step,
                s->id,
                pixel != s->front->pixels[i] ? "buffer" : "screen",
                i % s->width,
                i / s->width,
                repaint_what
            );
            ++repaint_stale;
            repaint_end(frames);
        }
    }
}

static int present(struct ok_window_present* r)
{
    struct surface* s = lookup(r->window);
    struct buffer* b = buffer_of(r->buffer);
    assert(s && !s->dismissed && !s->frame && r->size == sizeof(*r) && r->serial == s->serial);
    assert(b && b->pixels && !b->busy && r->damage_count <= OK_WINDOW_MAX_DAMAGE);
    int own = 0;
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        own |= b == &s->buffers[i];
    }
    assert(own && !r->reserved[0] && !r->reserved[1] && !r->reserved[2]);
    size_t bytes = (size_t)s->width * s->height * 4;
    if (!s->front)
    {
        assert(!r->damage_count);
        s->screen = malloc(bytes);
        s->full = malloc(bytes);
        assert(s->screen && s->full);
    }
    else
    {
        assert(s->front->busy && !memcmp(s->front->pixels, s->screen, bytes));
    }
    if (!r->damage_count)
    {
        memcpy(s->screen, b->pixels, bytes);
    }
    for (unsigned i = 0; i < r->damage_count; ++i)
    {
        struct ok_window_rectangle d = r->damage[i];
        assert(d.width && d.height && d.width <= s->width && d.height <= s->height);
        assert(d.x <= s->width - d.width && d.y <= s->height - d.height);
        for (unsigned y = d.y; y < d.y + d.height; ++y)
        {
            size_t at = y * s->width + d.x;
            memcpy(s->screen + at, b->pixels + at, d.width * 4);
        }
    }
    if (!s->front && s == surfaces)
    {
        focused = 1;
        send_event(OK_WINDOW_EVENT_FOCUS, s->id, 1, 0, 0, 0);
    }
    s->front = b;
    b->busy = s->frame = 1;
    ++frames;
    return 0;
}

static int request(unsigned long command, void* data)
{
    if (command == OK_WINDOW_IOC_CONNECT)
    {
        struct ok_window_connect* r = data;
        assert(!connected && r->size == sizeof(*r) && r->version == OK_WINDOW_UAPI_VERSION);
        layers = desktop = r->role == OK_WINDOW_ROLE_SHELL;
        assert((layers || r->role == OK_WINDOW_ROLE_PROGRAM) && r->desktop == 7);
        connected = 1;
        return 0;
    }
    assert(connected);
    if (command == OK_WINDOW_IOC_GET_BUDGET)
    {
        struct ok_window_budget* b = data;
        b->pair_pixels = b->available_pixels = b->max_pixels = b->service_pixels = 1022 * 1024;
        return 0;
    }
    if (command == OK_WINDOW_IOC_GET_OUTPUT)
    {
        struct ok_window_output* o = data;
        assert(layers);
        o->width = 1024;
        o->height = 700;
        return 0;
    }
    if (command == OK_WINDOW_IOC_GET_TOPLEVEL)
    {
        assert(layers);
        return 0;
    }
    if (command == OK_WINDOW_IOC_SET_LAYER)
    {
        struct ok_window_layer* layer = data;
        struct surface* s = lookup(layer->window);
        assert(layers && s && layer->size == sizeof(*layer));
        greeter |= layer->layer == OK_WINDOW_LAYER_LOCK;
        s->width = layer->width ? layer->width : 1024;
        s->height = layer->height ? layer->height : 700;
        ++s->serial;
        s->configure = 1;
        return 0;
    }
    if (command == OK_WINDOW_IOC_CREATE_WINDOW)
    {
        struct ok_window_create* r = data;
        struct surface* s = lookup(0);
        if (!s)
        {
            ++refused;
            errno = ENOSPC;
            return -1;
        }
        if (layers)
        {
            assert(r->kind == OK_WINDOW_KIND_LAYER && !r->width && !r->height);
            r->window = s->id = ++last_window;
            return 0;
        }
        assert(
            r->size == sizeof(*r) && r->width && r->height && r->width <= OK_WINDOW_MAX_EDGE
            && r->height <= OK_WINDOW_MAX_EDGE
        );
        if (s == surfaces)
        {
            assert(r->kind == OK_WINDOW_KIND_TOPLEVEL && !r->parent && !r->x && !r->y);
        }
        else
        {
            assert(r->kind == OK_WINDOW_KIND_POPUP && r->parent == surfaces[0].id);
            assert(abs(r->x) <= (int)OK_WINDOW_MAX_EDGE && abs(r->y) <= (int)OK_WINDOW_MAX_EDGE);
        }
        r->window = ++last_window;
        *s = (struct surface){.id = r->window, .configure = 1, .serial = 1, .width = r->width, .height = r->height};
        return 0;
    }
    if (command == OK_WINDOW_IOC_SET_WINDOW)
    {
        struct ok_window_set* r = data;
        struct surface* s = lookup(r->window);
        assert(s && r->size == sizeof(*r) && r->fields && !(r->fields & ~31u) && r->cursor <= OK_WINDOW_CURSOR_HIDDEN);
        if (r->fields & OK_WINDOW_SET_APPLICATION)
        {
            assert(s == surfaces && *r->application && memchr(r->application, 0, sizeof(r->application)));
            desktop = !strcmp(r->application, "org.obfuscationos.desktop");
            editor = !strcmp(r->application, "org.obfuscationos.editor");
            terminal = !strcmp(r->application, "org.obfuscationos.terminal");
            if (terminal)
            {
                assert(!(r->fields & OK_WINDOW_SET_LIMITS));
                assert((r->fields & OK_WINDOW_SET_CURSOR) && r->cursor == OK_WINDOW_CURSOR_TEXT);
            }
            else if (!desktop)
            {
                assert(
                    (r->fields & OK_WINDOW_SET_LIMITS) && r->minimum_width == s->width && r->minimum_height == s->height
                );
            }
        }
        if (r->fields & OK_WINDOW_SET_TITLE)
        {
            assert(memchr(r->title, 0, sizeof(r->title)));
            greeter |= desktop && !strcmp(r->title, "Greeter");
        }
        if (r->fields & OK_WINDOW_SET_STATE)
        {
            assert(s == surfaces && desktop && r->state == OK_WINDOW_STATE_MAXIMIZED);
            s->width = 1024;
            s->height = 700;
            ++s->serial;
            s->configure = 1;
        }
        return 0;
    }
    if (command == OK_WINDOW_IOC_CREATE_BUFFER)
    {
        struct ok_window_buffer* r = data;
        struct surface* s = lookup(r->window);
        assert(
            s && !s->configure && !s->dismissed && r->size == sizeof(*r) && r->width == s->width
            && r->height == s->height
        );
        if (editor && s != surfaces && repaint_step == 1)
        {
            ++refused;
            errno = ENOSPC;
            return -1;
        }
        assert(
            r->flags == (layers && owner(s)->reserved ? OK_WINDOW_BUFFER_SERVICE : 0)
            && r->format
                   == ((layers ? owner(s)->transparent : s != surfaces) ? OK_WINDOW_FORMAT_ARGB8888
                                                                        : OK_WINDOW_FORMAT_XRGB8888)
        );
        for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
        {
            if (!s->buffers[i].id)
            {
                r->buffer = ++last_buffer;
                r->offset = 4096u * r->buffer;
                r->pitch = r->width * 4;
                r->length = (r->height * r->pitch + 4095u) & ~4095u;
                s->buffers[i] = (struct buffer){.id = r->buffer, .length = r->length};
                return 0;
            }
        }
        abort();
    }
    if (command == OK_WINDOW_IOC_PRESENT)
    {
        struct ok_window_present* r = data;
        if (editor && r->window != 1 && repaint_step == 3 && r->serial == 1)
        {
            struct surface* popup = lookup(r->window);
            ++popup->serial;
            popup->configure = 1;
            errno = EAGAIN;
            return -1;
        }
        if (editor && r->window != 1 && repaint_step == 5)
        {
            /* Dismissal between drawing and presentation. */
            lookup(r->window)->dismissed = 1;
            send_event(OK_WINDOW_EVENT_DISMISSED, r->window, 0, 0, 0, 0)->serial = ++press;
            ++raced;
            errno = ENXIO;
            return -1;
        }
        return present(data);
    }
    struct ok_window_clipboard* r = data;
    assert(r->size == sizeof(*r) && r->length <= sizeof(clipboard) && !!r->data == !!r->length);
    if (command == OK_WINDOW_IOC_SET_CLIPBOARD)
    {
        if (!press || r->serial != press)
        {
            errno = EPERM;
            return -1;
        }
        length = r->length;
        if (length)
        {
            memcpy(clipboard, (void*)(uintptr_t)r->data, length);
        }
    }
    else
    {
        assert(command == OK_WINDOW_IOC_GET_CLIPBOARD && !r->serial);
        if (!focused)
        {
            errno = EPERM;
            return -1;
        }
        memcpy((void*)(uintptr_t)r->data, clipboard, length < r->length ? length : r->length);
        r->length = length;
        strcpy(r->type, "text/plain");
    }
    return 0;
}

int __wrap_ioctl(int fd, unsigned long command, ...)
{
    va_list args;
    va_start(args, command);
    int result = 0;
    if (fd != REPAINT_FD)
    {
        result = command == TIOCSCTTY ? __real_ioctl(fd, command, 0) : __real_ioctl(fd, command, va_arg(args, void*));
    }
    else if (command == OK_WINDOW_IOC_DESTROY_BUFFER)
    {
        struct buffer* b = buffer_of(va_arg(args, unsigned long));
        assert(b && !b->busy);
        b->id = 0;
    }
    else if (command == OK_WINDOW_IOC_DESTROY_WINDOW)
    {
        struct surface* s = lookup(va_arg(args, unsigned long));
        assert(s);
        for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
        {
            assert(!s->buffers[i].pixels);
        }
        if (held_window == s->id)
        {
            held = held_window = 0;
        }
        free(s->screen);
        free(s->full);
        *s = (struct surface){0};
    }
    else
    {
        result = request(command, va_arg(args, void*));
    }
    va_end(args);
    return result;
}

int __wrap_clock_gettime(clockid_t clock, struct timespec* now)
{
    assert(clock == CLOCK_MONOTONIC);
    *now = (struct timespec){.tv_sec = ticks / 1000, .tv_nsec = ticks % 1000 * 1000000L};
    return 0;
}

static void input(void)
{
    struct surface* s = surfaces;
    for (unsigned i = 1; i < OK_WINDOW_MAX_WINDOWS; ++i)
    {
        if (surfaces[i].front && !surfaces[i].dismissed)
        {
            s = &surfaces[i];
        }
    }
    if (held)
    {
        s = lookup(held_window);
    }
    int x = repaint_below(s->width), y = repaint_below(s->height);
    int choice = repaint_below(100);
    if (!focused)
    {
        focused = 1;
        send_event(OK_WINDOW_EVENT_FOCUS, 1, 1, 0, 0, 0);
        return;
    }
    if (greeter)
    {
        static int field;
        gui_window* lock = owner(surfaces);
        gui_ui* ui = lock->handlers.widgets;
        assert(ui);
        if (field == 1)
        {
            assert(lock->cursor == OK_WINDOW_CURSOR_TEXT);
            field = 2;
        }
        for (int i = 0; !field && i < ui->count; ++i)
        {
            gui_widget* w = &ui->widgets[i];
            if (w->kind == GUI_SECRET && w->visible && !w->disabled)
            {
                field = 1;
                send_event(OK_WINDOW_EVENT_POINTER, 1, w->x + 1, w->y + 1, 1, 0);
                return;
            }
        }
    }
    if (editor && repaint_step <= 11)
    {
        gui_ui* ui = root->handlers.widgets;
        assert(ui);
        switch (repaint_step)
        {
            case 2:
                assert(refused == GUI_PRESSURE_LIMIT && !ui->menu_popup && ui->menu_open >= 0);
                break;
            case 4:
                assert(s != surfaces && ui->menu_popup);
                send_event(OK_WINDOW_EVENT_DISMISSED, s->id, 0, 0, 0, 0)->serial = ++press;
                s->dismissed = 1;
                send_event(OK_WINDOW_EVENT_KEY, 1, 14, 1, 0, 0)->serial = press - 1;
                send_event(OK_WINDOW_EVENT_BUTTON, 1, OK_INPUT_BTN_LEFT, 1, 510, 12)->serial = press;
                send_event(OK_WINDOW_EVENT_BUTTON, 1, OK_INPUT_BTN_LEFT, 0, 510, 12)->serial = press;
                return;
            case 5:
                assert(!root->popups && ui->menu_open < 0);
                break;
            case 6:
                assert(raced);
                return;
            case 7:
                assert(!root->popups && ui->menu_open < 0);
                send_event(OK_WINDOW_EVENT_POINTER, 1, 14, 12, 1, 0);
                return;
            case 8:
                assert(root->cursor == OK_WINDOW_CURSOR_HAND);
                send_event(OK_WINDOW_EVENT_POINTER, 1, 100, 12, 1, 0);
                return;
            case 9:
                assert(root->cursor == OK_WINDOW_CURSOR_TEXT);
                break;
            case 10:
                assert(s != surfaces && ui->menu_popup);
                send_event(OK_WINDOW_EVENT_BUTTON, s->id, OK_INPUT_BTN_LEFT, 1, 10, 10)->serial = ++press;
                return;
            case 11:
                assert(!root->popups && ui->menu_open < 0);
                return;
        }
        ++press;
        send_event(OK_WINDOW_EVENT_KEY, 1, 68, 1, 0, 0)->serial = press;
        send_event(OK_WINDOW_EVENT_KEY, 1, 68, 0, 0, 0)->serial = press;
        return;
    }
    if (desktop && !greeter && s == surfaces + layers && !held && (repaint_step == 2 || choice < 12))
    {
        x = repaint_below(2) ? 15 : s->width - 15;
        y = 14;
        choice = 55;
    }
    if (choice < 45)
    {
        static const int keys[] = {14, 28, 103, 105, 106, 108, 102, 107, 104, 109, 111, 15, 57,  30, 46, 47,
                                   45, 44, 21,  31,  24,  17,  18,  19,  20,  22,  23,  25, 2,   3,  4,  12,
                                   13, 26, 27,  39,  40,  51,  52,  53,  1,   59,  42,  58, 110, 68};
        int code = keys[repaint_below(sizeof(keys) / sizeof(*keys))];
        uint32_t mods = repaint_below(4) == 0   ? OK_WINDOW_MODIFIER_CONTROL
                        : repaint_below(4) == 0 ? OK_WINDOW_MODIFIER_SHIFT
                                                : 0;
        repaint_say("key %d", code);
        ++press;
        for (int down = 1; down >= 0; --down)
        {
            ti_event* e = send_event(OK_WINDOW_EVENT_KEY, 1, code, down, 0, 0);
            e->serial = press;
            e->modifiers = mods;
        }
    }
    else if (choice < 70)
    {
        if (!held)
        {
            held = ++press;
            if (s > surfaces + layers && !repaint_below(3))
            {
                send_event(layers ? OK_WINDOW_EVENT_CLOSE : OK_WINDOW_EVENT_DISMISSED, s->id, 0, 0, 0, 0)->serial =
                    press;
                s->dismissed = 1;
                s = surfaces + layers;
                x = 14;
                y = 12;
            }
            held_window = s->id;
            send_event(OK_WINDOW_EVENT_BUTTON, s->id, OK_INPUT_BTN_LEFT, 1, x, y)->serial = held;
        }
        else
        {
            send_event(OK_WINDOW_EVENT_BUTTON, s->id, OK_INPUT_BTN_LEFT, 0, x, y)->serial = held;
            held = held_window = 0;
        }
        repaint_say("button %u at %d,%d", held, x, y);
    }
    else if (choice < 80)
    {
        send_event(OK_WINDOW_EVENT_POINTER, s->id, x, y, 1, 0);
    }
    else if (choice < 89)
    {
        send_event(OK_WINDOW_EVENT_WHEEL, s->id, repaint_below(2) ? 1 : -1, 0, x, y);
    }
    else if (choice < 92)
    {
        send_event(OK_WINDOW_EVENT_SYNC_LOST, 1, 0, 0, 0, 0);
        held = held_window = 0;
    }
    else if (choice < 95 && !held && s == surfaces)
    {
        send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0, 0);
        focused = 0;
    }
    else
    {
        ticks += 2100;
        repaint_world();
        if (desktop)
        {
            repaint_tick();
        }
    }
}

int __wrap_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(root && count && fds[0].fd == REPAINT_FD);
    if (editor && repaint_step == 1 && root->inline_menu && root->popups)
    {
        assert(!timeout);
        return 0;
    }
    for (unsigned i = 0; i < OK_WINDOW_MAX_WINDOWS; ++i)
    {
        struct surface* s = &surfaces[i];
        if (!s->front)
        {
            continue;
        }
        compare(s);
        if (s->frame)
        {
            for (unsigned j = 0; j < OK_WINDOW_MAX_BUFFERS; ++j)
            {
                struct buffer* b = &s->buffers[j];
                if (b->busy && b != s->front)
                {
                    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, s->id, b->id, 0, 0, 0);
                    b->busy = 0;
                }
            }
            send_event(OK_WINDOW_EVENT_FRAME, s->id, 0, 0, 0, 0);
            s->frame = 0;
        }
    }
    if (editor && repaint_step == 1 && root->menu && root->menu->client.retry_ms)
    {
        assert(timeout > 0);
        ticks += timeout;
        fds[0].revents = head < tail ? POLLIN : 0;
        return !!fds[0].revents;
    }
    if (editor && root->menu && lookup(root->menu->client.window)->configure)
    {
        fds[0].revents = POLLIN;
        return 1;
    }
    if (repaint_step >= repaint_steps())
    {
        assert(frames && (repaint_step < 4 || !(editor || (desktop && !greeter)) || last_window > 1));
        repaint_end(frames);
    }
    ++repaint_step;
    ticks += 30;
    input();
    if (repaint_tracing())
    {
        printf("step %u: %s\n", repaint_step, repaint_what);
    }
    fds[0].revents = POLLIN;
    int ready = 1;
    for (nfds_t i = 1; i < count; ++i)
    {
        if (terminal && repaint_terminal(fds[i].fd))
        {
            fds[i].revents = repaint_below(3) ? fds[i].events : 0;
        }
        else
        {
            __real_poll(&fds[i], 1, 0);
        }
        ready += !!fds[i].revents;
    }
    return ready;
}

int __wrap___poll_chk(struct pollfd* fds, nfds_t count, int timeout, size_t room)
{
    assert(count * sizeof(*fds) <= room);
    return __wrap_poll(fds, count, timeout);
}

int __wrap_gui_window_run(gui_window* window)
{
    root = window;
    repaint_start();
    repaint_world();
    int status = __real_gui_window_run(window);
    assert(!status && frames);
    repaint_end(frames);
}
