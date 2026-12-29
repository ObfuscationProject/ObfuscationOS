/* A program and a scripted /dev/windows. Only the system calls are wrapped. */
#include <ok/uapi/window.h>
#include "gui.h"
#include "native/desktop_keys.h"
#include "native/window.h"
#include "shell.h"
#include "textinput_protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <time.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FD 41
#define WINDOW 23
#define LEFT 0x110
#define TEXT "text/plain;charset=utf-8"

static unsigned checks;
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            fprintf(stderr, "line %d: %s\n", __LINE__, #condition);                                                    \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

enum test
{
    SESSION,
    DENIED,
    WRONG_VERSION,
    BAD_SIZE,
    MAP_FAILED_TEST,
    BAD_PITCH,
    PRESSURE,
    RECYCLE,
    DAMAGE,
    RESUME,
    RESUME_MAXIMIZED,
    END,
    LOST_REQUEST,
    NO_WINDOW,
    HANGUP,
    WARNING,
    DIRECT_INPUT,
    DEFAULT_CLOSE
};

struct test_picture
{
    struct ok_window_buffer record;
    void* pixels;
    int busy;
    uint32_t digest;
};

static struct
{
    enum test test;
    gui_window* window;
    ti_event queue[OK_WINDOW_MAX_QUEUED + 8];
    unsigned head, tail;
    struct test_picture buffers[4];
    unsigned allocated, unmapped, destroyed, opened, connected, created, closed;
    unsigned draws, presents, frames, step, clock, fraction, timer, ready;
    unsigned presses, repeats, releases, clicks, ups, motion, wheel, focus_changes;
    unsigned copies, gets, pastes, cancels, restores, failures;
    int backoff;
    unsigned edits, queries;
    int focused, locked, retitled, minimized, inside_key;
    char text[32];
    const char* type;
    uint32_t serial;
} model;

static int fail(int error)
{
    errno = error;
    return -1;
}

static ti_event* send_event(unsigned type, int a, int b, int c, int d)
{
    CHECK(model.tail < OK_WINDOW_MAX_QUEUED + 8);
    ti_event* event = &model.queue[model.tail++];
    *event = (ti_event){
        .size = sizeof(*event),
        .type = type,
        .window = WINDOW,
        .values = {a, b, c, d},
        .milliseconds = model.clock
    };
    return event;
}

int __wrap_open(const char* path, int flags, ...)
{
    if (!strcmp(path, GUI_SETTINGS) || !strcmp(path, gui_settings_path()) || !strncmp(path, "/run/seat-", 10))
    {
        return fail(ENOENT);
    }
    CHECK(!strcmp(path, "/dev/windows") && flags == (O_RDWR | O_CLOEXEC | O_NONBLOCK));
    CHECK(!model.opened++);
    return FD;
}

int __wrap_close(int fd)
{
    CHECK(fd == FD && model.opened && !model.created && !model.closed++);
    CHECK(model.unmapped == model.allocated - (model.test == MAP_FAILED_TEST || model.test == BAD_PITCH));
    return 0;
}

ssize_t __wrap_read(int fd, void* out, size_t size)
{
    CHECK(fd == FD && size >= sizeof(ti_event));
    if (model.head == model.tail)
    {
        model.head = model.tail = 0;
        return fail(EAGAIN);
    }
    /* A backlog can span reads even when there is room for more. */
    size_t bytes = sizeof(ti_event);
    memcpy(out, &model.queue[model.head++], bytes);
    return bytes;
}

static struct test_picture* picture(uint32_t number)
{
    CHECK(number >= 71 && number < 71 + model.allocated);
    return &model.buffers[number - 71];
}

static uint32_t digest(struct test_picture* p)
{
    gui_canvas canvas;
    gui_canvas_init(&canvas, p->pixels, p->record.width, p->record.height, p->record.pitch / 4);
    return gui_canvas_digest(&canvas);
}

void* __wrap_mmap(void* start, size_t length, int prot, int flags, int fd, off_t offset)
{
    struct test_picture* p = &model.buffers[model.allocated - 1];
    CHECK(!start && fd == FD && flags == MAP_SHARED && prot == (PROT_READ | PROT_WRITE));
    CHECK((uint64_t)offset == p->record.offset && length == p->record.length && !p->pixels);
    if (model.test == MAP_FAILED_TEST && model.allocated == 1)
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    p->pixels = calloc(1, length);
    CHECK(p->pixels);
    return p->pixels;
}

int __wrap_munmap(void* data, size_t length)
{
    for (unsigned i = 0; i < model.allocated; ++i)
    {
        struct test_picture* p = &model.buffers[i];
        if (p->pixels == data)
        {
            CHECK(data && length == p->record.length);
            CHECK(!p->busy || p->digest == digest(p));
            free(data);
            p->pixels = NULL;
            ++model.unmapped;
            return 0;
        }
    }
    return fail(EINVAL);
}

static int clipboard(unsigned long command, struct ok_window_clipboard* item)
{
    CHECK(item->size == sizeof(*item) && !item->item && !item->reserved[0] && !item->reserved[1]);
    CHECK(!model.locked && model.focused);
    if (command == OK_WINDOW_IOC_SET_CLIPBOARD)
    {
        CHECK(!strcmp(item->type, TEXT) && item->serial == model.serial && model.serial);
        if (item->length == 7)
        {
            return fail(ENOSPC);
        }
        if (item->length == 6)
        {
            return fail(EPERM); /* A newer press raced the copy. */
        }
        CHECK(item->length < sizeof(model.text) && !!item->length == !!item->data);
        if (item->length)
        {
            memcpy(model.text, (const void*)(uintptr_t)item->data, item->length);
        }
        model.text[item->length] = 0;
        model.type = TEXT;
        ++model.copies;
    }
    else
    {
        CHECK(!item->serial && item->length == OK_WINDOW_MAX_CLIPBOARD && item->data);
        ++model.gets;
        if (model.gets == 4)
        {
            return fail(EPERM); /* A lock raced the GET. */
        }
        item->length = strlen(model.text);
        memcpy((void*)(uintptr_t)item->data, model.text, item->length);
        strcpy(item->type, model.type);
    }
    item->item = 7;
    return 0;
}

static int request(unsigned long command, void* argument)
{
    switch (command)
    {
        case OK_WINDOW_IOC_GET_BUDGET:
        {
            struct ok_window_budget* b = argument;
            CHECK(b->size == sizeof(*b));
            ++model.queries;
            b->max_pixels = model.test == PRESSURE && model.queries > 3 ? 400000 : 700000;
            b->pair_pixels = model.test == NO_WINDOW ? 230000 : b->max_pixels;
            b->available_pixels = b->max_pixels;
            return 0;
        }
        case OK_WINDOW_IOC_CONNECT:
        {
            struct ok_window_connect* r = argument;
            struct ok_window_connect wanted = {
                .size = sizeof(wanted),
                .version = OK_WINDOW_UAPI_VERSION,
                .role = OK_WINDOW_ROLE_PROGRAM,
                .desktop = 4294967295u
            };
            CHECK(!memcmp(r, &wanted, sizeof(wanted)) && !model.connected++);
            return model.test == DENIED ? fail(EPERM) : model.test == WRONG_VERSION ? fail(EOPNOTSUPP) : 0;
        }
        case OK_WINDOW_IOC_CREATE_WINDOW:
        {
            struct ok_window_create* r = argument;
            if (model.test == NO_WINDOW)
            {
                CHECK(r->width * r->height <= 230000);
                return fail(ENOSPC);
            }
            struct ok_window_create wanted =
                {.size = sizeof(wanted), .kind = OK_WINDOW_KIND_TOPLEVEL, .width = 80, .height = 60};
            CHECK(model.connected && !model.created++ && !memcmp(r, &wanted, sizeof(wanted)));
            r->window = WINDOW;
            ti_event* e = send_event(OK_WINDOW_EVENT_CONFIGURE, 80, 60, 0, 0);
            e->serial = 17;
            if (model.test == BAD_SIZE)
            {
                --e->size;
            }
            return 0;
        }
        case OK_WINDOW_IOC_SET_WINDOW:
        {
            struct ok_window_set* r = argument;
            CHECK(r->size == sizeof(*r) && r->window == WINDOW && model.created);
            if (model.test == LOST_REQUEST && r->fields == OK_WINDOW_SET_TITLE)
            {
                return fail(ENXIO);
            }
            if (r->fields == (OK_WINDOW_SET_TITLE | OK_WINDOW_SET_APPLICATION))
            {
                CHECK(!strcmp(r->title, "Editor") && !strcmp(r->application, "org.test"));
            }
            else if (r->fields == OK_WINDOW_SET_TITLE)
            {
                if (!model.retitled)
                {
                    CHECK(strlen(r->title) == 254 && r->title[0] == ' ');
                }
                else
                {
                    CHECK(!strcmp(r->title, model.retitled == 1 ? "Editor — notes.txt" : "Editor — file two"));
                }
                ++model.retitled;
            }
            else
            {
                CHECK(r->fields == OK_WINDOW_SET_STATE);
                if (model.test == SESSION)
                {
                    CHECK(r->state == (OK_WINDOW_STATE_MINIMIZED | OK_WINDOW_STATE_MAXIMIZED));
                    model.minimized = 1;
                }
                else
                {
                    CHECK(r->state == (model.test == RESUME_MAXIMIZED ? OK_WINDOW_STATE_MAXIMIZED : 0));
                    ++model.restores;
                }
            }
            return 0;
        }
        case OK_WINDOW_IOC_CREATE_BUFFER:
        {
            struct ok_window_buffer* r = argument;
            CHECK(model.allocated < 3 && model.created && r->window == WINDOW && r->size == sizeof(*r));
            CHECK(!r->flags && r->format == OK_WINDOW_FORMAT_XRGB8888);
            if (model.test == RECYCLE && model.allocated == 2)
            {
                ++model.failures;
                return fail(ENOSPC);
            }
            if (model.test == PRESSURE && r->width != 80)
            {
                unsigned pixels = r->width * r->height;
                if (model.queries == 3)
                {
                    CHECK(pixels <= 700000 && pixels > 600000);
                    return fail(EOVERFLOW);
                }
                CHECK(model.queries >= 4 && pixels <= 400000 && pixels > 300000);
                CHECK(model.allocated == 1 && picture(71)->busy && picture(71)->digest == digest(picture(71)));
                return fail(++model.failures % 2 ? ENOSPC : ENOMEM);
            }
            CHECK(r->width == (model.allocated < 2 ? 80u : 97u) && r->height == (model.allocated < 2 ? 60u : 41u));
            r->buffer = 71 + model.allocated++;
            r->pitch = model.test == BAD_PITCH ? 4 : r->width * 4 + 16;
            r->length = (r->pitch * r->height + 4095u) & ~4095u;
            r->offset = 0xf0000000u + 4096u * r->buffer;
            picture(r->buffer)->record = *r;
            return 0;
        }
        case OK_WINDOW_IOC_PRESENT:
        {
            struct ok_window_present* r = argument;
            struct test_picture* p = picture(r->buffer);
            CHECK(model.created && p->pixels && !p->busy && model.presents == model.frames);
            CHECK(r->size == sizeof(*r) && r->window == WINDOW);
            if (model.test == DAMAGE)
            {
                CHECK(r->serial == 17 && r->buffer == 71 + model.presents % 2);
                CHECK(r->damage_count == !!model.presents);
                if (model.presents)
                {
                    struct ok_window_rectangle expected = {5, 3, 8, 7};
                    CHECK(!memcmp(r->damage, &expected, sizeof(expected)));
                }
                if (model.presents == 2 && model.failures < 3)
                {
                    static const int errors[] = {EAGAIN, ENOSPC, EBUSY};
                    p->busy = model.failures == 2;
                    p->digest = digest(p);
                    return fail(errors[model.failures++]);
                }
            }
            else if (model.test == RECYCLE)
            {
                CHECK(r->serial == 17 && r->buffer == 71 + model.presents % 2);
            }
            else if (model.test == MAP_FAILED_TEST)
            {
                CHECK(r->buffer == 72 && r->serial == 17 && model.destroyed == 1);
            }
            else if (model.test == PRESSURE)
            {
                CHECK(r->serial == (model.presents ? 19u : 17u) && r->buffer == 71 + model.presents);
            }
            else if (model.test == RESUME || model.test == RESUME_MAXIMIZED)
            {
                CHECK(r->serial == (model.presents ? 19u : 17u) && r->buffer == 71 + model.presents % 2);
            }
            else
            {
                CHECK(r->serial == (model.presents < 2 ? 17u : 20u));
                CHECK(r->buffer == 71 + model.presents);
            }
            p->digest = digest(p);
            p->busy = 1;
            ++model.presents;
            return 0;
        }
        case OK_WINDOW_IOC_GET_CLIPBOARD:
        case OK_WINDOW_IOC_SET_CLIPBOARD:
            return clipboard(command, argument);
        default:
            return fail(ENOTSUP);
    }
}

int __wrap_ioctl(int fd, unsigned long command, ...)
{
    CHECK(fd == FD);
    va_list args;
    va_start(args, command);
    int result = 0;
    if (command == OK_WINDOW_IOC_DESTROY_BUFFER)
    {
        unsigned long number = va_arg(args, unsigned long);
        CHECK(number == 71 && !picture(number)->busy && !model.destroyed++);
    }
    else if (command == OK_WINDOW_IOC_DESTROY_WINDOW)
    {
        CHECK(va_arg(args, unsigned long) == WINDOW && model.created);
        model.created = 0;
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
    CHECK(clock == CLOCK_MONOTONIC);
    *now = (struct timespec){.tv_sec = model.clock / 1000, .tv_nsec = model.clock % 1000 * 1000000L + model.fraction};
    return 0;
}

static void key_event(unsigned code, int down, uint32_t serial, uint32_t mods)
{
    ti_event* event = send_event(OK_WINDOW_EVENT_KEY, code, down, 0, 0);
    event->serial = serial;
    event->modifiers = mods;
}

static void button_event(int down, uint32_t serial)
{
    send_event(OK_WINDOW_EVENT_BUTTON, LEFT, down, 13, 9)->serial = serial;
}

/* A direct key never needs an engine exchange. */
static int text_state(void* user, gui_text_state* state)
{
    CHECK(user == &model);
    state->text = model.text;
    state->length = state->caret = state->mark = strlen(model.text);
    return 1;
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    CHECK(user == &model && strlen(model.text) + edit->commit_length < sizeof(model.text));
    strcat(model.text, edit->commit);
    ++model.edits;
}

static int compose(struct pollfd* fds, nfds_t count, int timeout)
{
    CHECK(fds[0].fd == FD);
    fds[0].revents = POLLIN;
    switch (model.step++)
    {
        case 0:
            send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0);
            key_event(49, 1, 1, 0);
            key_event(49, 0, 99, 0);
            break;
        case 1:
            CHECK(!model.edits && count == 1 && timeout == 400);
            fds[0].revents = 0;
            model.clock += timeout;
            return 0;
        case 2:
            CHECK(!strcmp(model.text, "nn"));
            key_event(49, 0, 1, 0);
            send_event(OK_WINDOW_EVENT_FOCUS, 0, 0, 0, 0);
            send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
            break;
        default:
            CHECK(0);
    }
    return 1;
}

/* Each poll advances the service one step. The clock never sleeps. */
int __wrap_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    if (model.test == DIRECT_INPUT)
    {
        return compose(fds, count, timeout);
    }
    CHECK(fds[0].fd == FD && fds[0].events == POLLIN);
    fds[0].revents = POLLIN;
    if (model.test == MAP_FAILED_TEST)
    {
        if (!model.presents)
        {
            CHECK(!model.step++ && model.allocated == 1 && model.destroyed == 1 && timeout > 0);
            model.clock += timeout;
            fds[0].revents = 0;
            return 0;
        }
        send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
        return 1;
    }
    CHECK(model.presents);
    if (model.test == RECYCLE)
    {
        if (model.step++ < 2)
        {
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
        }
        else if (model.step == 3)
        {
            CHECK(model.failures == 1 && model.presents == 2 && timeout == 25);
            model.clock += timeout;
            picture(71)->busy = 0;
            send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 71, 0, 0, 0);
        }
        else
        {
            CHECK(model.failures == 1 && model.presents == 3 && model.allocated == 2);
            send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
        }
        return 1;
    }
    if (model.test == DAMAGE)
    {
        if (model.presents < 3 && !model.failures)
        {
            if (model.presents == 2)
            {
                picture(71)->busy = 0;
                send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 71, 0, 0, 0);
            }
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
            gui_damage mark = {.count = 1, .rects = {{5, 3, 8, 7}}};
            gui_window_damage(model.window, &mark);
        }
        else if (model.presents == 2)
        {
            CHECK(model.draws == 3 && timeout == 25 << (model.failures - 1));
            model.clock += timeout;
            if (model.failures == 3)
            {
                CHECK(picture(71)->busy && digest(picture(71)) == picture(71)->digest);
                picture(71)->busy = 0;
                send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 71, 0, 0, 0);
            }
        }
        else
        {
            CHECK(model.draws == 3 && model.presents == 3 && model.failures == 3 && timeout == -1);
            send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
        }
        return 1;
    }
    if (model.test == PRESSURE)
    {
        if (!model.step++)
        {
            send_event(OK_WINDOW_EVENT_CONFIGURE, 1276, 990, 0, 0)->serial = 18;
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
        }
        else if (model.step == 2)
        {
            CHECK(timeout == 1 && model.failures == 1);
            model.clock = 1;
            fds[0].revents = 0;
            return 0;
        }
        else if (model.step <= 8)
        {
            CHECK(model.timer == 1 && model.failures == model.step - 2);
            CHECK(model.draws == 1);
            if (model.step == 8)
            {
                CHECK(timeout == -1 && model.failures == 6);
                send_event(OK_WINDOW_EVENT_CONFIGURE, 80, 60, 0, 0)->serial = 19;
            }
            else
            {
                CHECK(timeout > 0 && timeout <= 1000 && timeout >= model.backoff);
                model.backoff = timeout;
                model.clock += timeout;
                fds[0].revents = 0;
                return 0;
            }
        }
        else
        {
            CHECK(model.step == 9 && model.presents == 2 && model.draws == 2);
            CHECK(picture(71)->busy && picture(71)->digest == digest(picture(71)));
            send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
        }
        return 1;
    }
    if (model.test == RESUME || model.test == RESUME_MAXIMIZED)
    {
        int state = model.test == RESUME_MAXIMIZED ? OK_WINDOW_STATE_MAXIMIZED : 0;
        switch (model.step++)
        {
            case 0:
                send_event(OK_WINDOW_EVENT_CONFIGURE, 80, 60, state | OK_WINDOW_STATE_MINIMIZED, 0)->serial = 18;
                send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
                break;
            case 1:
                CHECK(model.draws == 1 && timeout == -1 && !model.restores);
                send_event(OK_WINDOW_EVENT_CONFIGURE, 80, 60, state, 0)->serial = 19;
                break;
            case 2:
                CHECK(model.draws == 2);
                picture(71)->busy = 0;
                send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 71, 0, 0, 0);
                break;
            case 3:
                CHECK(model.draws == 2 && model.frames == 1);
                send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
                break;
            case 4:
                CHECK(model.draws == 3 && model.allocated == 2 && !model.destroyed);
                send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
                break;
            default:
                CHECK(0);
        }
        return 1;
    }
    if (model.test == LOST_REQUEST)
    {
        CHECK(!model.step++);
        send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0);
        button_event(1, 50);
        key_event(48, 1, 51, OK_WINDOW_MODIFIER_CAPS_LOCK);
        button_event(0, 50);
        return 1;
    }
    if (model.test == END)
    {
        send_event(OK_WINDOW_EVENT_DESKTOP_ENDED, 0, 0, 0, 0)->window = 0;
        fds[0].revents |= POLLHUP;
        return 1;
    }
    if (model.test == HANGUP)
    {
        fds[0].revents = POLLHUP;
        return 1;
    }
    if (model.test == WARNING)
    {
        if (model.step++ == 0)
        {
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
            send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0);
            for (unsigned i = 0; i < OK_WINDOW_MAX_QUEUED - 2; ++i)
            {
                send_event(OK_WINDOW_EVENT_CLIPBOARD, 0, 0, 0, 0)->window = 0;
            }
            key_event(16, 1, 1, OK_WINDOW_MODIFIER_CONTROL);
        }
        else if (model.head != model.tail)
        {
            CHECK(!model.frames && model.draws == 1 && !timeout);
        }
        else
        {
            CHECK(model.frames == 1 && model.presses == 1);
            key_event(16, 1, 2, OK_WINDOW_MODIFIER_CONTROL);
            send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
        }
        return 1;
    }
    if (model.test == DEFAULT_CLOSE)
    {
        CHECK(!model.step++);
        send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0);
        for (unsigned i = 0; i < 20; ++i)
        {
            key_event(32, 1, i + 1, 0);
        }
        send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
        key_event(32, 1, 21, 0);
        return 1;
    }
    CHECK(model.test == SESSION && count == (model.ready ? 1u : 3u));
    switch (model.step++)
    {
        case 0:
            CHECK(timeout == 100 && model.presents == 1);
            CHECK(fds[1].fd == 7 && fds[1].events == POLLIN);
            CHECK(fds[2].fd == 8 && fds[2].events == POLLIN);
            fds[1].revents = fds[2].revents = POLLIN;
            send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0);
            model.serial = 33;
            key_event(30, 1, 33, OK_WINDOW_MODIFIER_SHIFT);
            send_event(OK_WINDOW_EVENT_REPEAT_STOP, 0, 0, 0, 0)->serial = 32;
            key_event(30, 0, 32, 0); /* This release belongs to an older press. */
            key_event(42, 0, 32, OK_WINDOW_MODIFIER_SHIFT);
            return 3;
        case 1:
            CHECK(model.pastes == 1 && model.ready && timeout == 100 && model.draws == 1);
            model.clock = 100;
            model.fraction = 0;
            send_event(OK_WINDOW_EVENT_CLIPBOARD, 0, 0, 0, 0)->window = 0;
            break;
        case 2:
            CHECK(!model.timer && timeout == 1);
            model.fraction = 500000;
            fds[0].revents = 0;
            return 0;
        case 3:
            CHECK(model.timer == 1 && timeout == 300);
            model.clock = 400;
            fds[0].revents = 0;
            return 0;
        case 4:
            CHECK(model.repeats == 1 && timeout == 40);
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
            model.clock += 50;
            send_event(OK_WINDOW_EVENT_REPEAT_STOP, 0, 0, 0, 0)->serial = 33;
            model.step = 100;
            break;
        case 100:
            CHECK(timeout == -1 && model.repeats == 1 && !model.releases);
            model.step = 5;
            key_event(30, 0, 33, 0); /* Last keyboard unplugged after repeat was due. */
            model.queue[model.tail - 1].flags = OK_WINDOW_RELEASE_CANCELLED;
            break;
        case 5:
            CHECK(model.frames == 1 && model.presents == 2 && model.repeats == 1 && timeout == -1);
            send_event(OK_WINDOW_EVENT_CONFIGURE, 90, 70, 0, 0)->serial = 19;
            break;
        case 6:
            CHECK(model.draws == 2);
            send_event(OK_WINDOW_EVENT_CONFIGURE, 97, 41, OK_WINDOW_STATE_MAXIMIZED, 0)->serial = 20;
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
            break;
        case 7:
            CHECK(model.draws == 3 && model.frames == 2 && model.allocated == 3 && timeout == -1);
            CHECK(picture(71)->digest == digest(picture(71)));
            picture(71)->busy = 0;
            send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 71, 0, 0, 0);
            break;
        case 8:
            CHECK(model.draws == 3 && model.destroyed == 1 && model.unmapped == 1);
            send_event(OK_WINDOW_EVENT_FRAME, 0, 0, 0, 0);
            button_event(1, 39);
            button_event(0, 38); /* A stale release cannot end the press. */
            send_event(OK_WINDOW_EVENT_BUTTON, LEFT + 1, 0, -1, 12)->serial = 38;
            send_event(OK_WINDOW_EVENT_BUTTON, LEFT, 0, 25, 18)->serial = 39;
            model.serial = 40;
            button_event(1, 40);
            button_event(0, 40);
            model.queue[model.tail - 1].flags = OK_WINDOW_RELEASE_CANCELLED;
            send_event(OK_WINDOW_EVENT_WHEEL, 3, 0, 10, 17);
            break;
        case 9:
            CHECK(
                model.clicks == 2 && model.ups == 1 && model.motion == 1 && model.cancels == 1 && model.wheel
                && model.copies == 2
            );
            send_event(OK_WINDOW_EVENT_POINTER, -3, 12, 0, 0);
            button_event(0, 40);
            button_event(1, 41);
            key_event(48, 1, 42, OK_WINDOW_MODIFIER_CAPS_LOCK);
            /* LOCK is a manager request. A program observes the lost focus. */
            model.locked = 1;
            model.serial = 0;
            send_event(OK_WINDOW_EVENT_FOCUS, 0, 0, 0, 0);
            break;
        case 10:
            CHECK(
                !model.focused && model.ups == 1 && model.cancels == 2 && model.pastes == 2 && model.gets == 1
                && timeout == -1
            );
            model.clock += 500;
            button_event(0, 41);
            key_event(48, 0, 42, 0);
            break;
        case 11:
            CHECK(model.ups == 1 && model.cancels == 2 && model.repeats == 1 && model.releases == 2);
            model.locked = 0;
            gui_window_paste(model.window); /* Superseded by the focus callback. */
            send_event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0);
            send_event(OK_WINDOW_EVENT_CLIPBOARD, 0, 0, 0, 0)->window = 0;
            strcpy(model.text, "other");
            model.type = "text/plain";
            break;
        case 12:
            CHECK(model.pastes == 3 && timeout == 0);
            model.type = "image/png";
            fds[0].revents = 0;
            return 0;
        case 13:
            CHECK(model.pastes == 4 && timeout == 0);
            fds[0].revents = 0;
            return 0;
        case 14:
            CHECK(model.pastes == 5 && model.gets == 4);
            key_event(46, 1, 60, OK_WINDOW_MODIFIER_CONTROL | OK_WINDOW_MODIFIER_ALT);
            key_event(32, 1, 61, 0);
            button_event(1, 62);
            send_event(OK_WINDOW_EVENT_SYNC_LOST, 0, 0, 0, 0)->modifiers = OK_WINDOW_MODIFIER_CAPS_LOCK;
            break;
        case 15:
            CHECK(timeout == -1 && model.clicks == 4 && model.ups == 1 && model.cancels == 3);
            CHECK(gui_window_copy(model.window, "stale", 5) == -1 && errno == ENOTCONN);
            key_event(16, 1, 63, 0); /* q held across Ctrl */
            break;
        case 16:
            CHECK(timeout == 400);
            model.clock += 400;
            key_event(29, 1, 64, OK_WINDOW_MODIFIER_CONTROL);
            break;
        case 17:
            CHECK(timeout == -1 && model.repeats == 1);
            send_event(OK_WINDOW_EVENT_SYNC_LOST, 0, 0, 0, 0)->window = 0;
            break;
        case 18:
            CHECK(!model.focused && model.focus_changes == 4);
            send_event(OK_WINDOW_EVENT_CLOSE, 0, 0, 0, 0);
            break;
        default:
            CHECK(0);
    }
    return 1;
}

/* Fortified libc headers may redirect even a fixed-size read. */
ssize_t __wrap___read_chk(int fd, void* out, size_t size, size_t capacity)
{
    CHECK(size <= capacity);
    return __wrap_read(fd, out, size);
}

int __wrap___poll_chk(struct pollfd* fds, nfds_t count, int timeout, size_t capacity)
{
    CHECK(count * sizeof(*fds) <= capacity);
    return __wrap_poll(fds, count, timeout);
}

static void draw(void* user, gui_canvas* canvas)
{
    CHECK(user == &model && canvas->stride == canvas->width + 4);
    ++model.draws;
    int resized = model.test == SESSION && model.draws == 3;
    CHECK(canvas->width == (resized ? 97 : 80) && canvas->height == (resized ? 41 : 60));
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, 0xabc000 + model.draws);
    CHECK(canvas->pixels[canvas->width] == 0);
    if (model.test == DAMAGE)
    {
        CHECK(canvas->bounds.width == (model.draws == 3 ? 8 : 80));
        CHECK(canvas->bounds.height == (model.draws == 3 ? 7 : 60));
    }
    else if (model.draws < 3)
    {
        gui_window_redraw(model.window);
    }
}

static void presented(void* user, unsigned frame, uint32_t sum)
{
    CHECK(user == &model && frame == ++model.frames && sum == picture(70 + frame)->digest);
    if (frame == 3)
    {
        gui_window_minimize(model.window);
    }
}

static void focus(void* user, int focused)
{
    CHECK(user == &model && focused != model.focused);
    model.focused = focused;
    ++model.focus_changes;
    CHECK(gui_window_copy(model.window, "stale", 5) == -1 && errno == ENOTCONN);
    if (model.focus_changes == 3 && model.test != DIRECT_INPUT)
    {
        gui_window_paste(model.window);
    }
}

static void key(void* user, const gui_key* key)
{
    CHECK(user == &model);
    if (model.test == DIRECT_INPUT)
    {
        if (key->pressed)
        {
            strcat(model.text, key->utf8);
        }
        return;
    }
    model.inside_key = 1;
    if (key->pressed == 2)
    {
        CHECK(key->code == 30 && key->mods == GUI_MOD_SHIFT && !strcmp(key->utf8, "A"));
        ++model.repeats;
    }
    else if (!key->pressed)
    {
        if (key->code == 42)
        {
            CHECK(model.pastes == 1);
        }
        else
        {
            ++model.releases;
        }
    }
    else
    {
        ++model.presses;
        if (model.test == WARNING)
        {
            CHECK(model.frames == model.presses - 1);
        }
        if (key->code == 30)
        {
            CHECK(key->mods == GUI_MOD_SHIFT && !strcmp(key->utf8, "A"));
            CHECK(gui_window_copy(model.window, NULL, 1) == -1 && errno == EINVAL);
            CHECK(gui_window_copy(model.window, "x", GUI_PASTE_LIMIT + 1u) == -1 && errno == EFBIG);
            gui_clipboard clip = gui_window_clipboard(model.window);
            CHECK(clip.copy(clip.context, "bytes", 5) == 0);
            CHECK(clip.copy(clip.context, "denied", 6) == -1 && errno == EPERM);
            CHECK(clip.copy(clip.context, "no room", 7) == -1 && errno == ENOSPC);
            clip.paste(clip.context);
            clip.paste(clip.context);
        }
        else if (key->code == 48)
        {
            CHECK(key->mods == GUI_MOD_CAPS && !strcmp(key->utf8, "B"));
            gui_window_paste(model.window);
            if (model.test == LOST_REQUEST)
            {
                gui_window_set_title(model.window, "gone");
            }
        }
        else if (key->code == 46)
        {
            CHECK(key->mods == (GUI_MOD_CTRL | GUI_MOD_ALT));
        }
    }
    model.inside_key = 0;
}

static void paste(void* user, const char* text, size_t length, int error)
{
    CHECK(user == &model && !model.inside_key && text[length] == 0);
    ++model.pastes;
    if (model.test == LOST_REQUEST)
    {
        CHECK(error == ENXIO && !length);
        return;
    }
    if (model.pastes == 1 || model.pastes == 3)
    {
        CHECK(!error && length == 5 && !memcmp(text, model.pastes == 1 ? "bytes" : "other", 5));
    }
    else
    {
        CHECK(length == 0 && error == (model.pastes == 4 ? ENOENT : EPERM));
    }
    if (model.pastes == 3 || model.pastes == 4)
    {
        gui_window_paste(model.window);
    }
}

static void button(void* user, int x, int y, uint32_t code, int pressed)
{
    CHECK(user == &model && code == LEFT);
    if (pressed)
    {
        ++model.clicks;
        CHECK(x == 13 && y == 9 && pressed == (model.clicks == 2 ? 2 : 1));
        if (pressed == 2)
        {
            CHECK(gui_window_copy(model.window, NULL, 0) == 0);
        }
    }
    else
    {
        CHECK(model.motion == 1 && x == 25 && y == 18);
        ++model.ups;
    }
}

static void cancel(void* user)
{
    CHECK(user == &model && model.ups == (model.test != LOST_REQUEST));
    ++model.cancels;
}

static void motion(void* user, int x, int y)
{
    CHECK(user == &model);
    CHECK(model.motion ? x == -3 && y == 12 : x == 25 && y == 18 && !model.ups);
    ++model.motion;
}

static void wheel(void* user, int x, int y, int steps)
{
    CHECK(user == &model && x == 10 && y == 17 && steps == -3);
    ++model.wheel;
}

static void ready(void* user, int fd, short revents)
{
    CHECK(user == &model && fd == 7 && revents == POLLIN);
    gui_window_unwatch(model.window, fd);
    gui_window_unwatch(model.window, 8);
    ++model.ready;
}

static void timer(void* user)
{
    CHECK(user == &model && model.clock == (model.test == PRESSURE ? 1u : 100u));
    gui_window_set_timer(model.window, 0);
    ++model.timer;
}

static void close_request(void* user)
{
    CHECK(user == &model);
    if (model.test == DIRECT_INPUT)
    {
        CHECK(!strcmp(model.text, "nn") && !model.edits);
        gui_window_quit(model.window, 0);
        return;
    }
    gui_window_quit(model.window, 9);
}

static gui_window_handlers handlers = {
    .resizable = 1,
    .draw = draw,
    .key = key,
    .pointer_button = button,
    .pointer_cancel = cancel,
    .pointer_motion = motion,
    .wheel = wheel,
    .presented = presented,
    .focus = focus,
    .paste = paste,
    .ready = ready,
    .timer = timer,
    .close = close_request
};

static gui_window* open_window(void)
{
    return gui_window_open("Editor", "org.test", 80, 60, &handlers, &model);
}

static int chosen;

static void choose_shot(void* user, int action)
{
    chosen = action + 1;
}

static void zoom(void* user, int x, int y, int steps)
{
    CHECK(*(unsigned*)user == GUI_MOD_CTRL && steps == 6);
}

static void desktop_keys(void)
{
    struct ok_window_output output = {.work = {.width = 1024, .height = 720}};
    int width, height;
    CHECK(gui_tile_size(&output, GUI_SC_LEFT_HALF, &width, &height) && width == 508 && height == 686);
    CHECK(gui_tile_size(&output, GUI_SC_TOP_RIGHT, &width, &height) && width == 508 && height == 326);
    unsigned mods = 0;
    gui_window w =
        {.focused = 1, .handlers = {.screenshot = choose_shot, .pointer_mods = &mods, .wheel = zoom}, .user = &mods};
    w.repeat.wheel = -2;
    native_input(
        &w,
        &(
            struct ok_window_event
        ){.type = OK_WINDOW_EVENT_WHEEL, .values = {3}, .modifiers = OK_WINDOW_MODIFIER_CONTROL},
        GUI_NATIVE_NONE
    );
    CHECK(mods == GUI_MOD_CTRL);
    gui_shortcuts_parse(&w.shortcuts, "");
    gui_key tab = {.code = 15, .pressed = 1, .mods = GUI_MOD_ALT};
    CHECK(gui_desktop_key(&w.shortcuts, &w.switch_key, &tab) == GUI_SC_NEXT);
    tab.mods |= GUI_MOD_SHIFT;
    CHECK(gui_desktop_key(&w.shortcuts, &w.switch_key, &tab) == GUI_SC_PREVIOUS);
    CHECK(gui_desktop_key(&w.shortcuts, &w.switch_key, &(gui_key){.code = 42, .mods = GUI_MOD_ALT}) < 0);
    CHECK(gui_desktop_key(&w.shortcuts, &w.switch_key, &(gui_key){.code = 56}) == GUI_SC_ACCEPT);
    CHECK(gui_desktop_key(&w.shortcuts, &w.switch_key, &tab) == GUI_SC_PREVIOUS);
    CHECK(gui_desktop_key(&w.shortcuts, &w.switch_key, &(gui_key){.code = 1, .pressed = 1}) == GUI_SC_CANCEL);
    CHECK(!w.switch_key);
    struct ok_window_event e =
        {.type = OK_WINDOW_EVENT_KEY, .serial = 1, .values = {125, 1}, .modifiers = OK_WINDOW_MODIFIER_SUPER};
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(w.shortcuts.super_down == 125);
    e.values[1] = 0;
    e.flags = OK_WINDOW_RELEASE_CANCELLED;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(!w.shortcuts.super_down);
    e = (struct ok_window_event){
        .type = OK_WINDOW_EVENT_KEY,
        .serial = 2,
        .values = {210, 1},
        .modifiers = OK_WINDOW_MODIFIER_SHIFT
    };
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(chosen == GUI_SC_AREA + 1 && !w.repeat.held);
    w.shortcuts.chord[GUI_SC_WINDOW] = gui_chord(33, GUI_MOD_CTRL);
    e.values[0] = 33;
    e.modifiers = OK_WINDOW_MODIFIER_CONTROL;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(chosen == GUI_SC_WINDOW + 1);
    w.repeat.qwertz = 1;
    w.shortcuts.chord[GUI_SC_SCREEN] = gui_chord(44, GUI_MOD_CTRL);
    e.values[0] = 21;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(chosen == GUI_SC_SCREEN + 1 && !w.repeat.held);
    e.values[0] = 62;
    e.modifiers = OK_WINDOW_MODIFIER_ALT;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(w.quit);
}

static void collect_key(void* user, const gui_key* key)
{
    int* count = user;
    ++count[key->pressed];
}

static void shortcut_release(void)
{
    int count[3] = {0};
    gui_window w = {.focused = 1, .handlers = {.key = collect_key, .screenshot = choose_shot}, .user = count};
    gui_shortcuts_parse(&w.shortcuts, "");
    struct ok_window_event e = {.type = OK_WINDOW_EVENT_KEY, .serial = 8, .values = {99, 1}};
    native_input(&w, &e, GUI_NATIVE_NONE);
    e.values[1] = 0;
    e.serial = 7;
    native_input(&w, &e, GUI_NATIVE_NONE);
    e.serial = 8;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(!count[1] && !count[0]);
    e.values[1] = 1;
    e.serial = 9;
    native_input(&w, &e, GUI_NATIVE_NONE);
    e.values[1] = 0;
    e.flags = OK_WINDOW_RELEASE_CANCELLED;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(!count[0]);
    int learning = 1;
    w.handlers.capture_shortcut = &learning;
    e = (struct ok_window_event){
        .type = OK_WINDOW_EVENT_KEY,
        .serial = 10,
        .values = {49, 1},
        .modifiers = OK_WINDOW_MODIFIER_CONTROL | OK_WINDOW_MODIFIER_ALT
    };
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(count[1] == 1 && !w.consumed[49]);
    learning = 0;
    e.serial++;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(count[1] == 1 && w.consumed[49] == e.serial && !w.repeat.held);
    e.values[1] = e.modifiers = 0;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(!count[0]);
    e.values[0] = 99;
    for (int i = 0; i < 2; ++i)
    {
        e.flags = 0;
        e.values[1] = 1;
        native_input(&w, &e, GUI_NATIVE_NONE);
        struct ok_window_event reset = {.type = i ? OK_WINDOW_EVENT_SYNC_LOST : OK_WINDOW_EVENT_FOCUS};
        native_input(&w, &reset, GUI_NATIVE_NONE);
        CHECK(!w.consumed[99]);
        w.focused = 1;
    }
}

static void count_cancel(void* user)
{
    ++*(int*)user;
}

static void cancel_keys(void)
{
    int cancelled = 0;
    gui_window w = {.focused = 1, .handlers.key_cancel = count_cancel, .user = &cancelled};
    w.client.window = WINDOW;
    struct ok_window_event e = {.type = OK_WINDOW_EVENT_SYNC_LOST, .window = WINDOW};
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(cancelled == 1 && w.focused);
    e = (struct ok_window_event){.type = OK_WINDOW_EVENT_KEY, .values = {56, 0}, .flags = OK_WINDOW_RELEASE_CANCELLED};
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(cancelled == 2);
    e = (struct ok_window_event){.type = OK_WINDOW_EVENT_FOCUS};
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(cancelled == 3 && !w.focused);
}

static void modifier_release(void)
{
    int count[3] = {0};
    gui_window w = {.focused = 1, .handlers = {.key = collect_key}, .user = count};
    gui_shortcuts_parse(&w.shortcuts, "");
    struct ok_window_event e =
        {.type = OK_WINDOW_EVENT_KEY, .serial = 1, .values = {56, 1}, .modifiers = OK_WINDOW_MODIFIER_ALT};
    native_input(&w, &e, GUI_NATIVE_NONE);
    e.values[0] = 15;
    e.serial = 2;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(w.switch_key && count[1] == 1);
    e.values[0] = 56;
    e.values[1] = 0;
    e.serial = 1;
    e.modifiers = 0;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(!w.switch_key && count[0] == 1);
    e.values[0] = 15;
    e.serial = 2;
    native_input(&w, &e, GUI_NATIVE_NONE);
    CHECK(count[0] == 1);
}

int main(void)
{
    unsetenv("XDG_RUNTIME_DIR");
    shortcut_release();
    modifier_release();
    cancel_keys();
    desktop_keys();
    setenv("OKGUI_TRACE", "1", 1);
    CHECK(GUI_CONTENT_Y == 0 && gui_chrome_hit(80, 10, 10) == GUI_CHROME_NONE);
    CHECK(!gui_shell_open(NULL, NULL) && errno == EINVAL);
    gui_layer_options options = {.layer = GUI_LAYER_LOCK};
    CHECK(!gui_layer_open(NULL, &options, NULL, NULL) && errno == EINVAL);
    unsetenv("OK_DESKTOP");
    CHECK(!open_window());
    const char* invalid[] = {"", "0", "-1", " 1", "2z", "4294967296", "99999999999999999999999", NULL};
    for (int i = 0; invalid[i]; ++i)
    {
        setenv("OK_DESKTOP", invalid[i], 1);
        CHECK(!open_window() && errno == EINVAL && !model.opened);
    }
    setenv("OK_DESKTOP", "4294967295", 1);
    model.test = NO_WINDOW;
    CHECK(!gui_window_open("Huge", "test", 2048, 1024, &handlers, &model) && errno == ENOSPC && model.closed);
    for (enum test test = SESSION; test <= DEFAULT_CLOSE; ++test)
    {
        memset(&model, 0, sizeof(model));
        model.test = test;
        int closes = test == WARNING || test == DEFAULT_CLOSE || test == RESUME || test == RESUME_MAXIMIZED
                     || test == MAP_FAILED_TEST || test == PRESSURE || test == DAMAGE || test == RECYCLE;
        handlers.close = closes ? NULL : close_request;
        handlers.text_state = test == SESSION ? text_state : NULL;
        handlers.text_edit = test == SESSION ? text_edit : NULL;
        model.window = open_window();
        if (test == WRONG_VERSION)
        {
            CHECK(!model.window && errno == EOPNOTSUPP && model.connected == 1 && model.closed);
        }
        else if (test == DENIED || test == BAD_SIZE || test == NO_WINDOW)
        {
            CHECK(!model.window && errno == (test == DENIED ? EPERM : test == NO_WINDOW ? ENOSPC : EPROTO));
        }
        else
        {
            CHECK(model.window && model.head == model.tail);
            if (test == SESSION || test == DIRECT_INPUT)
            {
                gui_window child = {.parent = model.window, .requested = {7, 9, 30, 40}};
                child.client.window = WINDOW + 1;
                model.window->popups = &child;
                ti_event* cfg = send_event(OK_WINDOW_EVENT_CONFIGURE, 27, 38, 603, -4);
                cfg->window = child.client.window;
                cfg->serial = 21;
                CHECK(native_read_events(model.window) > 0);
                CHECK(child.popup_x == 603 && child.popup_y == -4);
                CHECK(child.client.serial == 21 && child.client.width == 27 && child.state == 0 && !model.restores);
                model.window->popups = NULL;
                {
                    int width = 4096, height = 240;
                    gui_window fixed = {.max_pixels = 700000, .minimum_width = 400, .minimum_height = 240};
                    native_fit(&fixed, &width, &height);
                    CHECK(height == 240 && width == 700000 / 240);
                    fixed.shell = &fixed;
                    fixed.whole = 1;
                    width = 1024;
                    height = 768;
                    native_fit(&fixed, &width, &height);
                    CHECK(width == 1024 && height == 768);
                }
            }
            if (test == SESSION)
            {
                char title[260];
                memset(title, 't', 254);
                title[0] = '\n';
                strcpy(title + 254, "\xe4\xb8\xad");
                gui_window_set_title(model.window, title);
                gui_chrome chrome = {.window = model.window, .name = "Editor"};
                gui_chrome_draw(&chrome, NULL, 80, 60, "notes.txt");
                gui_chrome_draw(&chrome, NULL, 80, 60, "notes.txt");
                gui_chrome_draw(&chrome, NULL, 80, 60, "file\ntwo");
                CHECK(model.retitled == 3);
                CHECK(gui_window_watch(model.window, 7, POLLOUT) == 0);
                CHECK(gui_window_watch(model.window, 7, POLLIN) == 0);
                CHECK(gui_window_watch(model.window, 8, POLLIN) == 0);
                model.fraction = 500000;
                gui_window_set_timer(model.window, 100);
                CHECK(gui_window_run(model.window) == 9);
                CHECK(model.retitled && model.minimized && model.frames == 3 && model.presses == 6);
            }
            else
            {
                if (test == PRESSURE)
                {
                    gui_window_set_timer(model.window, 1);
                }
                CHECK(gui_window_run(model.window) == (closes || test == DIRECT_INPUT ? 0 : 1));
                if (test == DEFAULT_CLOSE)
                {
                    CHECK(model.presses == 20);
                }
                if (test == LOST_REQUEST)
                {
                    CHECK(errno == ENXIO && model.cancels == 1 && !model.focused && !model.ups);
                    CHECK(!model.gets && model.pastes == 1);
                }
                if (test == BAD_PITCH)
                {
                    CHECK(errno == EPROTO && model.destroyed == 1);
                }
            }
            gui_window_close(model.window);
        }
        CHECK(model.closed == 1);
    }
    printf("PASS native GUI model, %u checks\n", checks);
    return 0;
}
