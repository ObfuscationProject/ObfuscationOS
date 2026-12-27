/* A toplevel on /dev/windows, its frames and its poll loop. */
#include "window.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int native_request(gui_window* window, unsigned request, void* record)
{
    int result;
    do
    {
        result = ioctl(window->fd, request, record);
    } while (result < 0 && errno == EINTR);
    return result;
}

static int protocol_error(void)
{
    errno = EPROTO;
    return -1;
}

static int configure(gui_window* window, const struct ok_window_event* event)
{
    int width = event->values[0], height = event->values[1];
    if (width <= 0 || height <= 0 || width > (int)OK_WINDOW_MAX_EDGE || height > (int)OK_WINDOW_MAX_EDGE)
    {
        return protocol_error();
    }
    if (width != window->width || height != window->height)
    {
        window->retry_ms = 0; /* A smaller picture may already fit. */
    }
    window->width = width;
    window->height = height;
    window->configure = event->serial;
    window->state = event->values[2];
    window->redraw = 1;
    if (window->state & OK_WINDOW_STATE_MINIMIZED)
    {
        /* No task list yet. Wait for the service's restored configure. */
        struct ok_window_set set = {
            .size = sizeof(set),
            .window = window->number,
            .fields = OK_WINDOW_SET_STATE,
            .state = window->state & ~OK_WINDOW_STATE_MINIMIZED
        };
        return native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
    }
    return 0;
}

static int dispatch(gui_window* window, const struct ok_window_event* event)
{
    if (event->size != sizeof(*event))
    {
        return protocol_error();
    }
    if (event->type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        errno = ENXIO;
        return -1;
    }
    if (event->type == OK_WINDOW_EVENT_SYNC_LOST || event->window == window->number)
    {
        switch (event->type)
        {
            case OK_WINDOW_EVENT_CONFIGURE:
                return configure(window, event);
            case OK_WINDOW_EVENT_BUFFER_RELEASED:
                native_release(window, (uint32_t)event->values[0]);
                break;
            case OK_WINDOW_EVENT_FRAME:
                if (window->pending)
                {
                    window->pending = 0;
                    ++window->frames;
                    if (window->handlers.presented)
                    {
                        window->handlers.presented(window->user, window->frames, window->digest);
                    }
                }
                break;
            case OK_WINDOW_EVENT_CLOSE:
                if (window->handlers.close)
                {
                    window->handlers.close(window->user);
                }
                else
                {
                    gui_window_quit(window, 0);
                }
                break;
            default:
                native_input(window, event);
                break;
        }
    }
    return 0;
}

static int read_events(gui_window* window)
{
    struct ok_window_event events[16];
    ssize_t bytes;
    do
    {
        bytes = read(window->fd, events, sizeof(events));
    } while (bytes < 0 && errno == EINTR);
    if (bytes < 0)
    {
        return errno == EAGAIN ? 0 : -1;
    }
    if (!bytes || bytes % sizeof(*events))
    {
        return protocol_error();
    }
    for (size_t i = 0; i < (size_t)bytes / sizeof(*events) && !window->quit; ++i)
    {
        if (dispatch(window, &events[i]) < 0)
        {
            return -1;
        }
    }
    return (int)((size_t)bytes / sizeof(*events));
}

/* A document name may contain controls or end in the middle of a scalar. */
static void label(char* field, const char* text)
{
    size_t left = strlen(text), used = 0;
    while (left)
    {
        uint32_t code;
        size_t n = gui_utf8_next(text, left, &code);
        text += n;
        left -= n;
        if (code < 32 || (code >= 127 && code < 160))
        {
            code = ' ';
        }
        char bytes[4];
        size_t size = gui_utf8_encode(code, bytes);
        if (used + size >= OK_WINDOW_TEXT_CAPACITY)
        {
            break;
        }
        memcpy(field + used, bytes, size);
        used += size;
    }
    field[used] = 0;
}

static int create(gui_window* window, uint32_t desktop, const char* title, const char* app_id, int width, int height)
{
    struct ok_window_connect connect = {
        .size = sizeof(connect),
        .version = OK_WINDOW_UAPI_VERSION,
        .role = OK_WINDOW_ROLE_PROGRAM,
        .desktop = desktop
    };
    struct ok_window_create create =
        {.size = sizeof(create), .kind = OK_WINDOW_KIND_TOPLEVEL, .width = width, .height = height};
    if (native_request(window, OK_WINDOW_IOC_CONNECT, &connect) < 0
        || native_request(window, OK_WINDOW_IOC_CREATE_WINDOW, &create) < 0)
    {
        return -1;
    }
    window->number = create.window;
    struct ok_window_set set =
        {.size = sizeof(set), .window = window->number, .fields = OK_WINDOW_SET_TITLE | OK_WINDOW_SET_APPLICATION};
    label(set.title, title);
    label(set.application, app_id);
    if (native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set) < 0)
    {
        return -1;
    }
    strcpy(window->title, set.title);
    /* CREATE_WINDOW leaves CONFIGURE readable even with no compositor. */
    while (!window->width)
    {
        int count = read_events(window);
        if (count < 0)
        {
            return -1;
        }
        if (!count || window->quit)
        {
            return protocol_error();
        }
    }
    return 0;
}

gui_window* gui_window_open(
    const char* title,
    const char* app_id,
    int width,
    int height,
    const gui_window_handlers* handlers,
    void* user
)
{
    const char* number = getenv("OK_DESKTOP");
    if (!number || !*number || strspn(number, "0123456789") != strlen(number) || !title || !app_id || !handlers
        || width < 16 || height < 16 || width > 4096 || height > 4096)
    {
        errno = EINVAL;
        return NULL;
    }
    errno = 0;
    unsigned long long desktop = strtoull(number, NULL, 10);
    if (errno || !desktop || desktop > UINT32_MAX)
    {
        errno = EINVAL;
        return NULL;
    }
    gui_window* window = calloc(1, sizeof(*window));
    if (!window)
    {
        return NULL;
    }
    window->handlers = *handlers;
    window->user = user;
    gui_repeat_configure(&window->repeat, 25, 400);
    window->fd = open("/dev/windows", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (window->fd < 0 || create(window, (uint32_t)desktop, title, app_id, width, height) < 0)
    {
        int saved = errno;
        gui_window_close(window);
        errno = saved;
        return NULL;
    }
    struct sigaction action;
    if (!sigaction(SIGPIPE, NULL, &action) && action.sa_handler == SIG_DFL)
    {
        signal(SIGPIPE, SIG_IGN);
    }
    return window;
}

void gui_window_close(gui_window* window)
{
    if (!window)
    {
        return;
    }
    native_unmap(window);
    if (window->number)
    {
        ioctl(window->fd, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)window->number);
    }
    if (window->fd >= 0)
    {
        close(window->fd);
    }
    free(window);
}

void gui_window_set_title(gui_window* window, const char* title)
{
    struct ok_window_set set = {.size = sizeof(set), .window = window->number, .fields = OK_WINDOW_SET_TITLE};
    label(set.title, title);
    if (strcmp(window->title, set.title) && native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set) == 0)
    {
        strcpy(window->title, set.title);
    }
}

void gui_window_set_document(gui_window* window, const char* name, const char* document)
{
    char title[OK_WINDOW_TEXT_CAPACITY + 4];
    if (document && *document)
    {
        snprintf(title, sizeof(title), "%s — %s", name, document);
        gui_window_set_title(window, title);
    }
    else
    {
        gui_window_set_title(window, name);
    }
}

void gui_window_minimize(gui_window* window)
{
    struct ok_window_set set = {
        .size = sizeof(set),
        .window = window->number,
        .fields = OK_WINDOW_SET_STATE,
        .state = window->state | OK_WINDOW_STATE_MINIMIZED
    };
    native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    if (window->count == MAX_WATCHED)
    {
        errno = ENOSPC;
        return -1;
    }
    window->watched[window->count++] = (struct pollfd){.fd = fd, .events = events};
    return 0;
}

void gui_window_unwatch(gui_window* window, int fd)
{
    for (int i = 0; i < window->count; ++i)
    {
        if (window->watched[i].fd == fd)
        {
            window->watched[i] = window->watched[--window->count];
            return;
        }
    }
}

void gui_window_redraw(gui_window* window)
{
    window->redraw = 1;
}

void gui_window_quit(gui_window* window, int status)
{
    window->status = status;
    window->quit = 1;
}

static uint64_t now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

uint64_t gui_now_ms(void)
{
    return now_ns() / 1000000;
}

void gui_window_set_timer(gui_window* window, int interval_ms)
{
    window->interval = interval_ms;
    if (interval_ms > 0)
    {
        window->deadline = now_ns() + (uint64_t)interval_ms * 1000000;
    }
}

static int timeout(gui_window* window)
{
    if (window->paste_pending)
    {
        return 0;
    }
    uint64_t now = now_ns();
    int wait = gui_repeat_timeout(&window->repeat, now / 1000000);
    if (window->retry_ms && !(window->state & OK_WINDOW_STATE_MINIMIZED))
    {
        uint64_t ms = now / 1000000;
        int retry = ms >= window->retry_at ? 0 : (int)(window->retry_at - ms);
        if (wait < 0 || retry < wait)
        {
            wait = retry;
        }
    }
    if (window->interval > 0)
    {
        int timer = now >= window->deadline ? 0 : (int)((window->deadline - now + 999999) / 1000000);
        if (wait < 0 || timer < wait)
        {
            wait = timer;
        }
    }
    return wait;
}

int gui_window_run(gui_window* window)
{
    while (!window->quit)
    {
        if (window->redraw && !window->pending && !(window->state & OK_WINDOW_STATE_MINIMIZED)
            && native_draw(window) < 0)
        {
            return 1;
        }
        if (window->quit)
        {
            break;
        }
        struct pollfd fds[1 + MAX_WATCHED] = {{.fd = window->fd, .events = POLLIN}};
        int count = window->count;
        memcpy(fds + 1, window->watched, count * sizeof(*fds));
        if (poll(fds, 1 + count, timeout(window)) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return 1;
        }
        /* Drain queued releases before repeating, even after a slow draw. */
        int received = 0;
        if (fds[0].revents & POLLIN)
        {
            while (!window->quit && received < (int)OK_WINDOW_MAX_QUEUED)
            {
                int n = read_events(window);
                if (n < 0)
                {
                    return 1;
                }
                if (!n)
                {
                    break;
                }
                received += n;
            }
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))
        {
            errno = ENXIO;
            return 1;
        }
        if (!window->quit && received < (int)OK_WINDOW_MAX_QUEUED)
        {
            gui_key key;
            if (gui_repeat_fire(&window->repeat, window->mods, gui_now_ms(), &key) && window->handlers.key)
            {
                window->handlers.key(window->user, &key);
            }
            if (!window->quit && window->paste_pending)
            {
                native_paste(window);
            }
        }
        for (int i = 1; i <= count && !window->quit; ++i)
        {
            if (fds[i].revents && window->handlers.ready)
            {
                window->handlers.ready(window->user, fds[i].fd, fds[i].revents);
            }
        }
        if (!window->quit && window->interval > 0 && now_ns() >= window->deadline)
        {
            gui_window_set_timer(window, window->interval);
            if (window->handlers.timer)
            {
                window->handlers.timer(window->user);
            }
        }
    }
    return window->status;
}
