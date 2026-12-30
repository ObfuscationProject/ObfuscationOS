/* A single seat shared by the production program loops, pinyin and a bridge peer.
 * The parent advances one connection at a time, up to its next poll. */
#define _GNU_SOURCE
#include "client.h"
#include "native/window.h"
#include "textinput_protocol.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int program(int, char**);
extern program session_wldesktop, session_wlgreeter, session_wledit, session_wlterm, session_wlfiles;
extern program session_wlcalc;
extern program session_wlpkg;
extern program session_wlshot;
extern program session_wllogs, session_wltasks, session_wlsettings, session_pinyin;

void wayland_start(int fd, const char* xkb, const char* client);
void wayland_event(const struct ok_window_event* event);
void wayland_dispatch(void);
void wayland_finish(void);

enum app
{
    NONE,
    DESKTOP,
    GREETER,
    EDITOR,
    TERMINAL,
    FILES,
    LOGS,
    TASKS,
    SETTINGS,
    CALC,
    PACKAGES,
    SCREENSHOT,
    BRIDGE,
    ENGINE
};

enum
{
    STREAMS = 16,
    BUFFERS = 48
};

struct client
{
    pid_t pid;
    int events[2], ready[2];
    unsigned root, popup, frames, front, candidates, panel;
    uint64_t candidate_field;
    int active, secret, filled;
    char text[256], preedit[512];
};

static struct service
{
    struct client app[ENGINE + 1];
    enum app focus;
    unsigned next, field;
    pid_t owner[STREAMS];
    int online, paste;
}* seat;

static enum app self;
static unsigned wiped_keys, wiped_batches;

void __real_gui_wipe(void* data, size_t n);

void __wrap_gui_wipe(void* data, size_t n)
{
    __real_gui_wipe(data, n);
    if (self == GREETER)
    {
        wiped_keys += n == sizeof(gui_key);
        wiped_batches += n == 16 * sizeof(ti_event);
    }
}

static int windows = -1, listener[2], control[2], streams[STREAMS][2], decisions[2];
static gui_window* root;
static int answer, session_pending;
static unsigned serial, next_window, next_buffer, buffers[BUFFERS];
static uint32_t reserved[BUFFERS]; /* pixels taken from this process's share */

#define SHARE 800000u

/* The share holds two pictures of any size that fit together. */
static uint32_t share_left(void)
{
    uint32_t left = SHARE;
    int held = 0;
    for (unsigned i = 0; i < BUFFERS; ++i)
    {
        held += reserved[i] != 0;
        left -= reserved[i];
    }
    return held < 2 ? left : 0;
}

static void give_back(unsigned window, unsigned buffer)
{
    for (unsigned i = 0; i < BUFFERS; ++i)
    {
        if (i == buffer || (window && buffers[i] == window))
        {
            reserved[i] = 0;
        }
    }
}

static off_t end;
static char* fonts;

int __real_open(const char*, int, ...);
int __real_ioctl(int, unsigned long, ...);
ssize_t __real_read(int, void*, size_t);
ssize_t __real_write(int, const void*, size_t);
int __real_poll(struct pollfd*, nfds_t, int);
int __real_gui_window_run(gui_window*);
gui_fontset* __real_gui_open_ui_fonts(const char*, int);

static void put(int fd, const void* data, size_t size)
{
    assert(__real_write(fd, data, size) == (ssize_t)size);
}

static void get(int fd, void* data, size_t size)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    assert(__real_poll(&p, 1, 10000) == 1);
    assert(__real_read(fd, data, size) == (ssize_t)size);
}

static pid_t child(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid)
    {
        assert(!prctl(PR_SET_PDEATHSIG, SIGKILL));
        alarm(45);
    }
    return pid;
}

static void joined(pid_t pid, int code)
{
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == code);
}

/* Use real connected streams. Only the listener and peer credentials are modeled. */
int ti_engine_ready(void)
{
    return 1;
}

int ti_engine_open(void)
{
    assert(self == ENGINE);
    return windows = memfd_create("engine", MFD_CLOEXEC);
}

static int binding;

uint64_t ti_begin(int fd, uint32_t window)
{
    assert(fd == windows && window == seat->app[self].root && seat->focus == self);
    assert(self == EDITOR || self == FILES || self == CALC || self == PACKAGES || self == TERMINAL);
    if (!seat->online)
    {
        return 0;
    }
    assert(!seat->field && seat->next < STREAMS);
    assert(binding);
    binding = 0;
    seat->field = ++seat->next;
    ti_event active =
        {.size = sizeof(active), .type = OK_WINDOW_EVENT_TEXT_FIELD, .window = window, .field = seat->field};
    put(control[1], &active, sizeof(active));
    return seat->field;
}

void ti_end(int fd, uint32_t window, uint64_t field)
{
    assert(fd == windows && window == seat->app[self].root);
    if (seat->field == field)
    {
        seat->field = 0;
    }
}

int ti_current(int fd, uint32_t window, uint64_t field, pid_t peer)
{
    struct client* c = &seat->app[seat->focus];
    if (!seat->online || !field || seat->field != field || c->root != window)
    {
        return 0;
    }
    return self == ENGINE ? fd == windows && peer == c->pid
                          : self == seat->focus && fd == windows && peer == seat->app[ENGINE].pid;
}

int ti_update(int fd, uint32_t window, uint64_t field, struct ok_window_rectangle caret)
{
    return caret.height && ti_current(fd, window, field, seat->app[ENGINE].pid);
}

int ti_return(int fd, uint64_t field, uint32_t number, uint32_t action)
{
    assert(fd == windows && number);
    if (!seat->online || field != seat->field)
    {
        return 0;
    }
    if (self == ENGINE)
    {
        struct ok_window_return_key decision =
            {.size = sizeof(decision), .field = field, .serial = number, .action = action};
        put(decisions[1], &decision, sizeof(decision));
    }
    else
    {
        assert(!seat->paste && action == OK_WINDOW_KEY_DISPATCHED && seat->focus == self);
    }
    return 1;
}

int __wrap_ti_socket(int listening)
{
    if (listening)
    {
        assert(self == ENGINE);
        put(seat->app[ENGINE].ready[1], "r", 1);
        return listener[0];
    }
    if (!seat->online || self == GREETER)
    {
        return -1;
    }
    unsigned i = seat->next;
    assert(i < STREAMS && self == seat->focus);
    binding = 1;
    seat->owner[i] = getpid();
    put(listener[1], &i, sizeof(i));
    return streams[i][0];
}

int __wrap_accept4(int fd, struct sockaddr* address, socklen_t* length, int flags)
{
    unsigned i;
    assert(fd == listener[0] && (flags & SOCK_NONBLOCK));
    get(fd, &i, sizeof(i));
    return streams[i][1];
}

int __wrap_ti_peer(int fd, pid_t* pid)
{
    for (int i = 0; i < STREAMS; ++i)
    {
        if (fd == streams[i][self == ENGINE])
        {
            *pid = self == ENGINE ? seat->owner[i] : seat->app[ENGINE].pid;
            return 1;
        }
    }
    abort();
}

/* The client maps its pictures on a memfd. Reads and poll see the event pipe. */
int __wrap_open(const char* path, int flags, ...)
{
    if (!strcmp(path, "/dev/windows"))
    {
        assert(windows < 0 && (flags & O_NONBLOCK));
        return windows = memfd_create("windows", MFD_CLOEXEC);
    }
    va_list args;
    va_start(args, flags);
    int mode = flags & O_CREAT ? va_arg(args, int) : 0;
    va_end(args);
    return __real_open(path, flags, mode);
}

static void configure(struct client* c, unsigned width, unsigned height, unsigned state)
{
    ti_event event = {
        .size = sizeof(event),
        .type = OK_WINDOW_EVENT_CONFIGURE,
        .window = c->root,
        .serial = 1,
        .values = {width, height, state}
    };
    put(c->events[1], &event, sizeof(event));
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list args;
    va_start(args, op);
    if (fd != windows)
    {
        unsigned long arg =
            op == TIOCSWINSZ ? (uintptr_t)va_arg(args, struct winsize*) : (unsigned long)va_arg(args, int);
        va_end(args);
        return __real_ioctl(fd, op, arg);
    }
    struct client* c = &seat->app[self];
    switch (op)
    {
        case OK_WINDOW_IOC_GET_BUDGET:
        {
            struct ok_window_budget* b = va_arg(args, struct ok_window_budget*);
            assert(b->size == sizeof(*b));
            b->pair_pixels = b->available_pixels = b->max_pixels = 800000;
            b->service_pixels = share_left();
            break;
        }
        case OK_WINDOW_IOC_CONNECT:
        {
            struct ok_window_connect* r = va_arg(args, struct ok_window_connect*);
            unsigned role = OK_WINDOW_ROLE_PROGRAM;
            if (self == DESKTOP || self == GREETER)
            {
                role = OK_WINDOW_ROLE_SHELL;
            }
            assert(r->version == OK_WINDOW_UAPI_VERSION && r->role == role && r->desktop == 7);
            break;
        }
        case OK_WINDOW_IOC_GET_OUTPUT:
        {
            struct ok_window_output* o = va_arg(args, struct ok_window_output*);
            o->width = 1024;
            o->height = 700;
            break;
        }
        case OK_WINDOW_IOC_GET_TOPLEVEL:
            break;
        case OK_WINDOW_IOC_SET_LAYER:
        {
            struct ok_window_layer* r = va_arg(args, struct ok_window_layer*);
            if (!c->root)
            {
                c->root = r->window;
            }
            else
            {
                c->panel = r->window;
            }
            ti_event e = {
                .size = sizeof(e),
                .type = OK_WINDOW_EVENT_CONFIGURE,
                .window = r->window,
                .serial = 1,
                .values = {1024, r->height ? r->height : 700}
            };
            put(c->events[1], &e, sizeof(e));
            break;
        }
        case OK_WINDOW_IOC_CREATE_WINDOW:
        {
            struct ok_window_create* r = va_arg(args, struct ok_window_create*);
            r->window = ++next_window;
            if (r->kind == OK_WINDOW_KIND_LAYER)
            {
                break;
            }
            if (self == ENGINE)
            {
                assert(r->kind == OK_WINDOW_KIND_CANDIDATE && r->field && !r->parent);
                if (c->popup)
                {
                    assert(c->candidate_field != r->field && c->front);
                    ti_event released = {
                        .size = sizeof(released),
                        .window = c->popup,
                        .type = OK_WINDOW_EVENT_BUFFER_RELEASED,
                        .values = {c->front}
                    };
                    put(control[1], &released, sizeof(released));
                    c->front = 0;
                }
                c->candidate_field = r->field;
                c->popup = r->window;
                ti_event configure = {
                    .size = sizeof(configure),
                    .type = OK_WINDOW_EVENT_CONFIGURE,
                    .window = c->popup,
                    .serial = 12,
                    .values = {r->width, r->height}
                };
                put(control[1], &configure, sizeof(configure));
            }
            else if (r->kind == OK_WINDOW_KIND_TOPLEVEL)
            {
                assert(!c->root);
                c->root = r->window;
                if (self != BRIDGE)
                {
                    configure(c, r->width, r->height, 0);
                }
            }
            else
            {
                assert(r->kind == OK_WINDOW_KIND_POPUP && r->parent == c->root && !c->popup);
                assert(self == seat->focus && seat->field && r->x >= 0 && r->y >= 0);
                c->popup = r->window;
            }
            break;
        }
        case OK_WINDOW_IOC_SET_WINDOW:
        {
            struct ok_window_set* r = va_arg(args, struct ok_window_set*);
            assert(r->window == c->root);
            if (r->fields & OK_WINDOW_SET_STATE && self != BRIDGE)
            {
                configure(c, 1024, 700, r->state);
            }
            break;
        }
        case OK_WINDOW_IOC_CREATE_BUFFER:
        {
            struct ok_window_buffer* b = va_arg(args, struct ok_window_buffer*);
            assert(b->window && (b->window == c->root || b->window == c->popup || b->window == c->panel));
            /* The desktop's first layer is its background, which waits for ordinary memory. */
            int essential = self == GREETER || self == ENGINE || (self == DESKTOP && b->window == c->panel);
            uint32_t area = b->width * b->height;
            assert(b->flags == (essential && share_left() >= area ? OK_WINDOW_BUFFER_SERVICE : 0));
            b->buffer = ++next_buffer;
            assert(b->buffer < BUFFERS);
            reserved[b->buffer] = b->flags ? area : 0;
            buffers[b->buffer] = b->window;
            b->pitch = b->width * 4;
            b->length = (b->pitch * b->height + 4095u) & ~4095u;
            b->offset = end;
            end += b->length;
            assert(!ftruncate(fd, end));
            break;
        }
        case OK_WINDOW_IOC_PRESENT:
        {
            struct ok_window_present* p = va_arg(args, struct ok_window_present*);
            assert(p->buffer < BUFFERS && buffers[p->buffer] == p->window);
            if (p->window == c->panel)
            {
                break;
            }
            if (p->window == c->root)
            {
                assert(!c->front);
                c->front = p->buffer;
                ++c->frames;
            }
            else
            {
                assert(p->window && p->window == c->popup);
                ++c->candidates;
                c->front = p->buffer;
            }
            break;
        }
        case OK_WINDOW_IOC_DESTROY_BUFFER:
            give_back(0, va_arg(args, unsigned long));
            break;
        case OK_WINDOW_IOC_DESTROY_WINDOW:
        {
            unsigned id = va_arg(args, unsigned long);
            give_back(id, 0);
            if (id == c->panel)
            {
                c->panel = 0;
                break;
            }
            if (id == c->root)
            {
                assert(!c->popup);
                c->root = 0;
            }
            else
            {
                assert(id == c->popup || (self == ENGINE && id < c->popup));
                if (id == c->popup)
                {
                    c->popup = 0;
                    if (self == ENGINE)
                    {
                        c->front = 0;
                    }
                }
            }
            break;
        }
        case OK_WINDOW_IOC_BEGIN_PTY_FIELD:
        {
            struct ok_window_pty_field* field = va_arg(args, struct ok_window_pty_field*);
            assert(self == TERMINAL && root->count && field->master_fd == root->watched[0].fd);
            field->field = ti_begin(fd, field->window);
            break;
        }
        case OK_WINDOW_IOC_WRITE_PTY_TEXT:
        {
            struct ok_window_pty_text* text = va_arg(args, struct ok_window_pty_text*);
            assert(self == TERMINAL && text->master_fd == root->watched[0].fd);
            assert(text->field && text->field == seat->field && text->length <= sizeof(text->text));
            assert(write(text->master_fd, text->text, text->length) == (ssize_t)text->length);
            break;
        }
        case OK_WINDOW_IOC_GET_CLIPBOARD:
            if (self == EDITOR && seat->paste)
            {
                struct ok_window_clipboard* item = va_arg(args, struct ok_window_clipboard*);
                strcpy(item->type, "text/plain");
                item->length = 1;
                *(char*)(uintptr_t)item->data = 'p';
                seat->paste = 0;
                break;
            }
            errno = ENOENT;
            va_end(args);
            return -1;
        default:
            abort();
    }
    va_end(args);
    return 0;
}

ssize_t __wrap_read(int fd, void* data, size_t size)
{
    if (fd != windows)
    {
        return __real_read(fd, data, size);
    }
    if (self == ENGINE)
    {
        return __real_read(control[0], data, size);
    }
    ssize_t n = __real_read(seat->app[self].events[0], data, size);
    if (n > 0)
    {
        answer = 1;
    }
    return n;
}

ssize_t __wrap___read_chk(int fd, void* data, size_t size, size_t room)
{
    assert(size <= room);
    return __wrap_read(fd, data, size);
}

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    if (self == TERMINAL && root && root->count && root->watched[0].fd == fd)
    {
        char* text = seat->app[self].text;
        assert(strlen(text) + size < sizeof(seat->app[self].text));
        strncat(text, data, size);
        return size;
    }
    return __real_write(fd, data, size);
}

int __wrap_gui_window_run(gui_window* window)
{
    root = window;
    int result = __real_gui_window_run(window);
    root = NULL;
    return result;
}

gui_fontset* __wrap_gui_open_ui_fonts(const char* dir, int size)
{
    return __real_gui_open_ui_fonts(dir ? dir : fonts, size);
}

/* Enrollment allows the name field even under a permissive modeled authority. */
int __wrap_sc_start(
    struct sc_call* call,
    const char* path,
    enum sc_request request,
    const char* user,
    unsigned id,
    const void* secret,
    size_t length
)
{
    if (request != SC_USERS)
    {
        return ENOENT;
    }
    call->request = request;
    call->fd = eventfd(1, EFD_CLOEXEC);
    session_pending = 1;
    return 0;
}

int __wrap_sc_read(struct sc_call* call, struct sc_reply* reply)
{
    assert(session_pending && call->request == SC_USERS);
    *reply = (struct sc_reply){.kind = SC_END};
    session_pending = 0;
    return 1;
}

static void snapshot(void)
{
    struct client* c = &seat->app[self];
    gui_text_state state = {0};
    c->active = root->handlers.text_state && root->handlers.text_state(root->user, &state);
    if (c->active && self != TERMINAL)
    {
        assert(state.length < sizeof(c->text));
        snprintf(c->text, sizeof(c->text), "%.*s", (int)state.length, state.text ? state.text : "");
    }
    gui_window* target = root->shell && root->popups ? root->popups : root;
    gui_ui* ui = target->handlers.widgets;
    if (ui && self == GREETER && target != root)
    {
        c->active = gui_ui_text_state(ui, &state);
    }
    if (ui)
    {
        gui_widget* widget = gui_focused(ui);
        c->secret = widget && widget->kind == GUI_SECRET;
        if (c->secret)
        {
            assert(!target->repeat.held);
        }
        c->filled = c->secret && widget->password->length;
        assert(!c->secret || !c->active);
        if (self == GREETER && c->secret)
        {
            assert(ui->widgets[0].kind == GUI_ENTRY);
            snprintf(c->text, sizeof(c->text), "%s", ui->widgets[0].text);
        }
        strcpy(c->preedit, ui->preedit.text);
    }
    put(c->ready[1], "r", 1);
}

int __wrap_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    if (self == ENGINE && count && fds[count - 1].fd == windows)
    {
        fds[count - 1].fd = control[0];
        int n = __real_poll(fds, count, timeout);
        fds[count - 1].fd = windows;
        return n;
    }
    if (!root || !count || fds[0].fd != windows)
    {
        return __real_poll(fds, count, timeout);
    }
    if (answer && !session_pending && !binding)
    {
        if (self == GREETER && root->press)
        {
            assert(wiped_keys && wiped_batches);
        }
        snapshot();
        answer = 0;
    }
    fds[0].fd = seat->app[self].events[0];
    /* The last terminal tab reaps its child on a timer after closing the PTY. */
    int n = __real_poll(fds, count, self == TERMINAL ? timeout : -1);
    fds[0].fd = windows;
    return n;
}

int __wrap___poll_chk(struct pollfd* fds, nfds_t count, int timeout, size_t room)
{
    assert(count * sizeof(*fds) <= room);
    return __wrap_poll(fds, count, timeout);
}

static void ready(enum app id)
{
    char byte;
    get(seat->app[id].ready[0], &byte, 1);
    assert(byte == 'r');
}

static void start(enum app id, program* main, char* a, char* b)
{
    struct client* c = &seat->app[id];
    assert(!pipe2(c->ready, O_CLOEXEC) && !pipe2(c->events, O_CLOEXEC | O_NONBLOCK));
    int pair[2];
    int shell = id == DESKTOP || id == GREETER;
    if (shell)
    {
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    }
    pid_t pid = child();
    if (!pid)
    {
        self = id;
        if (shell)
        {
            close(pair[0]);
            char number[24];
            snprintf(number, sizeof(number), "%d", pair[1]);
            assert(!setenv("OK_SHELL_START_FD", number, 1));
        }
        char* argv[] = {"program", "--font-dir", fonts, a, b, id == LOGS ? "log" : NULL, NULL};
        int result = main(3 + !!a + !!b + (id == LOGS), argv);
        assert(!c->root && !c->popup);
        _exit(result);
    }
    if (shell)
    {
        close(pair[1]);
        char byte;
        get(pair[0], &byte, 1);
        assert(byte == 'R' && write(pair[0], "G", 1) == 1);
        get(pair[0], &byte, 1);
        assert(byte == 'S');
    }
    c->pid = pid;
    ready(id);
    assert(c->frames && c->root);
}

static void engine(char* dict)
{
    assert(!pipe2(listener, O_CLOEXEC) && !pipe2(control, O_CLOEXEC | O_NONBLOCK) && !pipe2(decisions, O_CLOEXEC));
    for (int i = 0; i < STREAMS; ++i)
    {
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, streams[i]));
    }
    struct client* c = &seat->app[ENGINE];
    assert(!pipe2(c->ready, O_CLOEXEC));
    pid_t pid = child();
    if (!pid)
    {
        self = ENGINE;
        /* Persistence has a separate test. */
        unsetenv("HOME");
        for (int i = 0; i < STREAMS; ++i)
        {
            close(streams[i][0]);
        }
        char* argv[] = {"pinyin", "--dict", dict, NULL};
        _exit(session_pinyin(3, argv));
    }
    for (int i = 0; i < STREAMS; ++i)
    {
        close(streams[i][1]);
    }
    c->pid = pid;
    ready(ENGINE);
    seat->online = 1;
}

static ti_event event(unsigned type, int a, int b)
{
    return (ti_event){.size = sizeof(ti_event), .type = type, .values = {a, b}};
}

static void deliver(enum app id, ti_event e, int closing)
{
    struct client* c = &seat->app[id];
    assert(c->root);
    if (!e.window)
    {
        e.window = c->root;
    }
    ti_event batch[4];
    int count = 0;
    if (c->front)
    {
        batch[count++] = event(OK_WINDOW_EVENT_FRAME, 0, 0);
        batch[count++] = event(OK_WINDOW_EVENT_BUFFER_RELEASED, c->front, 0);
        batch[0].window = batch[1].window = c->root;
        c->front = 0;
    }
    batch[count++] = e;
    /* Inspect the focus and repeat state between Tab and its release. */
    if (e.type == OK_WINDOW_EVENT_KEY && e.values[1] && e.values[0] != 15)
    {
        assert(id == seat->focus);
        e.values[1] = 0;
        e.field = 0;
        e.values[2] = 0;
        batch[count++] = e;
    }
    if (id == BRIDGE)
    {
        for (int i = 0; i < count; ++i)
        {
            wayland_event(&batch[i]);
        }
        return;
    }
    put(c->events[1], batch, count * sizeof(*batch));
    if (closing)
    {
        joined(c->pid, id == GREETER || id == DESKTOP);
        assert(!c->root && !c->popup);
    }
    else
    {
        ready(id);
    }
}

static void focus(enum app id)
{
    enum app old = seat->focus;
    if (seat->field && seat->online)
    {
        ti_event reset = event(OK_WINDOW_EVENT_TEXT_FIELD, 0, 0);
        put(control[1], &reset, sizeof(reset));
    }
    seat->field = 0;
    seat->focus = id;
    if (old)
    {
        deliver(old, event(OK_WINDOW_EVENT_FOCUS, 0, 0), 0);
        assert(!seat->app[old].popup);
    }
    if (id)
    {
        deliver(id, event(OK_WINDOW_EVENT_FOCUS, 1, 0), 0);
    }
}

static void key(int code, unsigned modifiers)
{
    ti_event e = event(OK_WINDOW_EVENT_KEY, code, 1);
    e.modifiers = modifiers;
    e.serial = ++serial;
    if (seat->field && code != 15)
    {
        e.window = seat->app[seat->focus].root;
        e.field = seat->field;
        put(control[1], &e, sizeof(e));
        struct ok_window_return_key decision;
        get(decisions[0], &decision, sizeof(decision));
        assert(decision.field == e.field && decision.serial == e.serial);
        e.values[2] = decision.action;
        if (decision.action == OK_WINDOW_KEY_CONSUME)
        {
            e.type = OK_WINDOW_EVENT_KEY_CONSUMED;
            e.values[0] = e.values[1] = 0;
        }
    }
    deliver(seat->focus, e, 0);
    if (code == 15)
    {
        e.values[1] = 0;
        deliver(seat->focus, e, 0);
    }
}

static void ni(void)
{
    key(49, 0);
    key(23, 0);
    assert(!seat->app[seat->focus].popup);
}

static void bridge_frame(unsigned frame)
{
    struct client* c = &seat->app[BRIDGE];
    for (int i = 0; i < 200 && c->frames < frame; ++i)
    {
        wayland_dispatch();
    }
    assert(c->frames == frame && c->front);
}

int main(int argc, char** argv)
{
    assert(argc == 5);
    alarm(60);
    fonts = argv[1];
    seat = mmap(NULL, sizeof(*seat), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(seat != MAP_FAILED);
    engine(argv[2]);
    start(DESKTOP, session_wldesktop, "--entries", "entries");
    start(GREETER, session_wlgreeter, NULL, NULL);
    start(EDITOR, session_wledit, "document", NULL);
    start(TERMINAL, session_wlterm, "--", "/bin/cat");
    start(FILES, session_wlfiles, "files", NULL);
    start(LOGS, session_wllogs, "--source", "3");
    start(TASKS, session_wltasks, "--proc", "proc");
    start(PACKAGES, session_wlpkg, NULL, NULL);
    start(CALC, session_wlcalc, NULL, NULL);
    start(SCREENSHOT, session_wlshot, NULL, NULL);
    start(SETTINGS, session_wlsettings, NULL, NULL);
    self = BRIDGE;
    windows = memfd_create("bridge", MFD_CLOEXEC);
    wayland_start(windows, argv[3], argv[4]);
    bridge_frame(1);

    struct client* ed = &seat->app[EDITOR];
    struct client* gr = &seat->app[GREETER];
    struct client* files = &seat->app[FILES];
    focus(CALC);
    key(3, 0);
    key(28, 0);
    assert(!strcmp(seat->app[CALC].text, "2"));
    focus(EDITOR);
    seat->paste = 1;
    key(47, OK_WINDOW_MODIFIER_CONTROL);
    assert(!seat->paste && !strcmp(ed->text, "p"));
    key(44, OK_WINDOW_MODIFIER_CONTROL);
    assert(!ed->text[0]);
    key(57, OK_WINDOW_MODIFIER_CONTROL);
    ni();
    assert(!ed->text[0] && ed->preedit[0]);
    key(57, 0);
    assert(!strcmp(ed->text, "你") && !ed->preedit[0]);
    key(49, 0);
    focus(BRIDGE);
    assert(!strcmp(ed->text, "你") && !ed->preedit[0]);
    key(57, 0);
    bridge_frame(2);

    focus(TERMINAL);
    ni();
    key(57, 0);
    assert(seat->field && !strcmp(seat->app[TERMINAL].text, "你"));
    key(25, OK_WINDOW_MODIFIER_CONTROL | OK_WINDOW_MODIFIER_SHIFT);
    ni();
    key(57, 0);
    assert(!seat->field && !strcmp(seat->app[TERMINAL].text, "你ni "));
    focus(FILES);
    key(49, OK_WINDOW_MODIFIER_CONTROL);
    assert(files->active);
    ni();
    key(57, 0);
    assert(!strcmp(files->text, "你"));
    focus(GREETER);
    assert(gr->active);
    key(49, 0);
    key(15, 0);
    assert(!strcmp(gr->text, "n") && gr->secret && !gr->active && !gr->popup);
    unsigned before = seat->next;
    key(57, OK_WINDOW_MODIFIER_CONTROL);
    key(30, 0);
    assert(gr->filled);
    key(15, 0);
    assert(gr->secret && !gr->filled);
    key(23, 0);
    assert(gr->filled && seat->next == before);
    focus(SETTINGS);
    key(15, 0);
    key(106, 0);
    assert(!seat->app[SETTINGS].active && seat->next == before);

    focus(EDITOR);
    key(49, 0);
    assert(ed->preedit[0] && seat->field);
    pid_t pid = seat->app[ENGINE].pid;
    assert(!kill(pid, SIGSTOP));
    int status;
    assert(waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status));
    ti_event held = event(OK_WINDOW_EVENT_KEY, 23, 1);
    held.serial = ++serial;
    held.window = ed->root;
    held.field = seat->field;
    put(control[1], &held, sizeof(held));
    seat->field = 0;
    ti_event reset = event(OK_WINDOW_EVENT_TEXT_FIELD, 0, 0);
    put(control[1], &reset, sizeof(reset));
    deliver(EDITOR, held, 0);
    deliver(EDITOR, reset, 0);
    assert(!strcmp(ed->text, "你i") && !ed->preedit[0]);
    assert(!kill(pid, SIGCONT));
    focus(BRIDGE);
    key(57, 0);
    bridge_frame(3);
    focus(FILES);
    ni();
    seat->online = 0;
    seat->field = 0;
    ti_event ended = event(OK_WINDOW_EVENT_DESKTOP_ENDED, 0, 0);
    put(control[1], &ended, sizeof(ended));
    joined(pid, 0);
    deliver(FILES, reset, 0);
    assert(!strcmp(files->text, "你") && !files->preedit[0]);
    key(30, 0);
    assert(!strcmp(files->text, "你a"));
    focus(BRIDGE);
    key(1, 0);
    wayland_finish();
    assert(!seat->app[BRIDGE].root);
    seat->focus = NONE;
    focus(EDITOR);
    deliver(EDITOR, event(OK_WINDOW_EVENT_CLOSE, 0, 0), 0);
    assert(ed->root && !strcmp(ed->text, "你i"));
    deliver(EDITOR, event(OK_WINDOW_EVENT_CLOSE, 0, 0), 0);
    assert(ed->root);
    for (enum app id = DESKTOP; id < BRIDGE; ++id)
    {
        if (id == DESKTOP || id == GREETER)
        {
            deliver(id, event(OK_WINDOW_EVENT_CLOSE, 0, 0), 0);
            assert(seat->app[id].root && ed->root);
            deliver(id, event(OK_WINDOW_EVENT_DESKTOP_ENDED, 0, 0), 1);
        }
        else if (id == EDITOR || id == TERMINAL)
        {
            if (id == TERMINAL)
            {
                focus(id);
                deliver(id, event(OK_WINDOW_EVENT_CLOSE, 0, 0), 0);
                assert(seat->app[id].root);
            }
            /* Complete the warning before a fresh confirmation. */
            deliver(id, event(OK_WINDOW_EVENT_POINTER, 0, 0), 0);
            ti_event discard = event(OK_WINDOW_EVENT_KEY, 16, 1);
            discard.modifiers = OK_WINDOW_MODIFIER_CONTROL | (id == TERMINAL ? OK_WINDOW_MODIFIER_SHIFT : 0);
            discard.serial = ++serial;
            deliver(id, discard, 1);
            seat->focus = NONE;
        }
        else
        {
            deliver(id, event(OK_WINDOW_EVENT_CLOSE, 0, 0), 1);
        }
    }
    puts("PASS native session with pinyin, Wayland, recovery and close");
}
