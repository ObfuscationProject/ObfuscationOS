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
    if (result < 0 && errno == ENXIO && !window->parent)
    {
        window->lost = 1;
    }
    return result;
}

static int protocol_error(void)
{
    errno = EPROTO;
    return -1;
}

void native_fit(gui_window* window, int* width, int* height)
{
    gui_window* root = window->parent ? window->parent : window;
    uint32_t limit = root->max_pixels;
    if (!limit)
    {
        return;
    }
    /* Leave a quarter for the shell's panel and overlays. */
    if (root->shell)
    {
        limit -= limit / 4;
    }
    gui_native_fit(width, height, limit);
    if ((uint32_t)window->minimum_width * window->minimum_height > limit)
    {
        return;
    }
    if (*width < window->minimum_width)
    {
        *width = window->minimum_width;
        if ((uint32_t)*width * *height > limit)
        {
            *height = limit / *width;
        }
    }
    if (*height < window->minimum_height)
    {
        *height = window->minimum_height;
        if ((uint32_t)*width * *height > limit)
        {
            *width = limit / *height;
        }
    }
}

static int configure(gui_window* window, const struct ok_window_event* event)
{
    int width = event->values[0], height = event->values[1];
    if (width <= 0 || height <= 0 || width > (int)OK_WINDOW_MAX_EDGE || height > (int)OK_WINDOW_MAX_EDGE)
    {
        return protocol_error();
    }
    gui_window* root = window->parent ? window->parent : window;
    if (root->max_pixels)
    {
        native_fit(window, &width, &height);
    }
    /* Leave room for tables and menus on the old 64 MiB profile. */
    else if ((!window->parent || window->parent->shell) && width * height > 1024 * 768)
    {
        width = width > 1024 ? 1024 : width;
        height = height > 768 ? 768 : height;
        if (width < window->minimum_width)
        {
            width = window->minimum_width;
        }
        if (height < window->minimum_height)
        {
            height = window->minimum_height;
        }
        if (width * height > 1024 * 768)
        {
            if (width > window->minimum_width)
            {
                width = 1024 * 768 / height;
            }
            else
            {
                height = 1024 * 768 / width;
            }
        }
    }
    gui_native_configure(&window->client, width, height, event->serial);
    if (window->parent)
    {
        window->popup_x = window->parent->basic_events ? window->requested.x : event->values[2];
        window->popup_y = window->parent->basic_events ? window->requested.y : event->values[3];
        window->positioning = 0;
        window->stale = 0;
        return native_trim(window, 0);
    }
    window->state = event->values[2];
    if (native_trim(window, 0) < 0)
    {
        return -1;
    }
    if (window->basic_events && (window->state & OK_WINDOW_STATE_MINIMIZED))
    {
        /* No task list yet. Wait for the service's restored configure. */
        struct ok_window_set set = {
            .size = sizeof(set),
            .window = window->client.window,
            .fields = OK_WINDOW_SET_STATE,
            .state = window->state & ~OK_WINDOW_STATE_MINIMIZED
        };
        return native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
    }
    return 0;
}

static void sync_input(gui_window* window)
{
    gui_repeat_sync(&window->repeat, window->handlers.widgets);
    if (window->input)
    {
        gui_text_input_sync(window->input);
    }
}

static void dismiss_pending(gui_window* root, uint32_t serial)
{
    for (gui_window* child = root->popups; child; child = child->sibling)
    {
        if (!child->closing && child->dismiss_pending && (!serial || child->dismissed == serial))
        {
            child->closing = 1;
            if (child->dismiss)
            {
                child->dismiss(child->user);
            }
        }
    }
    native_menu(root);
}

static int dispatch(gui_window* root, const ti_event* record)
{
    if (record->type == OK_WINDOW_EVENT_BUTTON && record->values[1])
    {
        dismiss_pending(root, record->serial);
    }
    if (root->paste.pending
        && (record->type == OK_WINDOW_EVENT_KEY || record->type == OK_WINDOW_EVENT_BUTTON
            || record->type == OK_WINDOW_EVENT_WHEEL))
    {
        gui_paste_before_input(root, &root->paste, native_paste);
        if (root->quit || root->lost)
        {
            return 0;
        }
    }
#if TI_ENABLED
    if (record->type == OK_WINDOW_EVENT_REPEAT_STOP)
    {
        if (record->serial == root->repeat_serial)
        {
            gui_repeat_stop(&root->repeat);
        }
        return 0;
    }
#endif
    if (root->input && gui_text_input_event(root->input, record))
    {
        if (record->type != OK_WINDOW_EVENT_KEY)
        {
            gui_repeat_stop(&root->repeat);
        }
        return 0;
    }
    /* Only text input uses the extended tail. */
    struct ok_window_event base;
    memcpy(&base, record, sizeof(base));
    base.size = sizeof(base);
    const struct ok_window_event* event = &base;
    if (event->type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        errno = ENXIO;
        return -1;
    }
    if (!event->window && root->global && event->type != OK_WINDOW_EVENT_SYNC_LOST)
    {
        return root->global(root->shell, event->type);
    }
    if (event->type == OK_WINDOW_EVENT_SYNC_LOST
        || (event->type == OK_WINDOW_EVENT_FOCUS && event->window == root->client.window && !event->values[0]))
    {
        root->dismissed = 0;
        struct ok_window_event cancel = {.type = OK_WINDOW_EVENT_SYNC_LOST};
        for (gui_window* child = root->popups; child; child = child->sibling)
        {
            if (!child->closing)
            {
                const struct ok_window_event* reset = event->type == OK_WINDOW_EVENT_SYNC_LOST ? event : &cancel;
                native_input(child, reset, gui_native_event(&child->client, reset));
            }
        }
    }
    gui_window* window = root;
    if (event->type != OK_WINDOW_EVENT_SYNC_LOST && event->window != root->client.window)
    {
        window = root->popups;
        while (window && window->client.window != event->window)
        {
            window = window->sibling;
        }
    }
    if (window && !window->closing)
    {
        if (event->type == OK_WINDOW_EVENT_CONFIGURE)
        {
            return configure(window, event);
        }
        enum gui_native_action action = gui_native_event(&window->client, event);
        switch (event->type)
        {
            case OK_WINDOW_EVENT_BUFFER_RELEASED:
                return native_trim(window, 0);
            case OK_WINDOW_EVENT_FRAME:
                if (action == GUI_NATIVE_FRAME)
                {
                    ++window->frames;
                    if (window->handlers.presented)
                    {
                        window->handlers.presented(window->user, window->frames, window->digest);
                    }
                }
                break;
            case OK_WINDOW_EVENT_DISMISSED:
                if (window->parent)
                {
                    root->dismissed = event->serial;
                    window->dismissed = event->serial;
                    window->dismiss_pending = 1;
                }
                break;
            case OK_WINDOW_EVENT_CLOSE:
                if (window->parent)
                {
                    if (window->dismiss)
                    {
                        root->dismissed = window->dismissed = event->serial;
                        window->dismiss_pending = 1;
                    }
                }
                else if (window->client.window)
                {
                    window->close_pending = 1;
                }
                break;
            default:
                if (event->type == OK_WINDOW_EVENT_BUTTON && event->values[1])
                {
                    root->press = event->serial;
                }
                native_input(window, event, action);
                if (window->parent && !window->closing)
                {
                    sync_input(window);
                }
                if (event->type == OK_WINDOW_EVENT_BUTTON && event->values[1])
                {
                    if (event->serial == root->dismissed)
                    {
                        root->dismissed = 0;
                    }
                }
                break;
        }
    }
    return 0;
}

int native_read_events(gui_window* window)
{
    size_t stride = window->basic_events ? sizeof(struct ok_window_event) : sizeof(ti_event);
    ti_event events[16];
    ssize_t bytes;
    do
    {
        bytes = read(window->fd, events, 16 * stride);
    } while (bytes < 0 && errno == EINTR);
    if (bytes < 0)
    {
        return errno == EAGAIN ? 0 : -1;
    }
    if (!bytes || bytes % stride)
    {
        gui_wipe(events, sizeof(events));
        return protocol_error();
    }
    for (size_t i = 0; i < (size_t)bytes / stride && !window->quit && !window->lost; ++i)
    {
        ti_event record = {0};
        memcpy(&record, (unsigned char*)events + i * stride, stride);
        int status = record.size == stride ? dispatch(window, &record) : protocol_error();
#if TI_ENABLED
        /* A successful paste ends interception while this dispatch still protects later keys. */
        if (!status && !window->lost && !window->quit && record.field && record.type == OK_WINDOW_EVENT_KEY
            && record.values[1] && window->paste.pending)
        {
            gui_paste_before_input(window, &window->paste, native_paste);
        }
#endif
        gui_wipe(&record, sizeof(record));
        if (status < 0)
        {
            gui_wipe(events, sizeof(events));
            return -1;
        }
        native_menu(window);
        native_collect(window);
        gui_repeat_sync(&window->repeat, window->handlers.widgets);
        if (window->input)
        {
            gui_text_input_dispatched(window->input);
        }
    }
    gui_wipe(events, sizeof(events));
    return (int)((size_t)bytes / stride);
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

gui_window* native_connect(uint32_t role)
{
    const char* number = getenv("OK_DESKTOP");
    if (!number || !*number || strspn(number, "0123456789") != strlen(number))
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
    window->basic_events = GUI_NATIVE_VERSION == OK_WINDOW_UAPI_VERSION;
    window->fd = open("/dev/windows", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    struct ok_window_connect connect =
        {.size = sizeof(connect), .version = GUI_NATIVE_VERSION, .role = role, .desktop = (uint32_t)desktop};
    int status = window->fd < 0 ? -1 : native_request(window, OK_WINDOW_IOC_CONNECT, &connect);
    if (status < 0 && window->fd >= 0 && TI_ENABLED && role == OK_WINDOW_ROLE_PROGRAM && errno == EINVAL)
    {
        connect.version = OK_WINDOW_UAPI_VERSION;
        status = native_request(window, OK_WINDOW_IOC_CONNECT, &connect);
        window->basic_events = 1;
    }
    if (status < 0)
    {
        int saved = errno;
        gui_window_close(window);
        errno = saved;
        return NULL;
    }
    if (!window->basic_events)
    {
        window->max_pixels = gui_native_budget(window->fd);
    }
    struct sigaction action;
    if (!sigaction(SIGPIPE, NULL, &action) && action.sa_handler == SIG_DFL)
    {
        signal(SIGPIPE, SIG_IGN);
    }
    return window;
}

static int create(gui_window* window, const char* title, const char* app_id, int width, int height)
{
    struct ok_window_create create =
        {.size = sizeof(create), .kind = OK_WINDOW_KIND_TOPLEVEL, .width = width, .height = height};
    if (native_request(window, OK_WINDOW_IOC_CREATE_WINDOW, &create) < 0)
    {
        return -1;
    }
    window->client.window = create.window;
    if (!window->basic_events && window->handlers.text_state && window->handlers.text_edit)
    {
        window->input = gui_text_input_new(window->handlers.text_state, window->handlers.text_edit, window->user);
        if (window->input)
        {
            gui_text_input_attach(window->input, window->fd, create.window, window->handlers.widgets);
            gui_text_input_recipient(window->input, window->handlers.recipient);
        }
    }
    struct ok_window_set set = {
        .size = sizeof(set),
        .window = window->client.window,
        .fields = OK_WINDOW_SET_TITLE | OK_WINDOW_SET_APPLICATION
    };
    if (window->handlers.widgets || window->handlers.text_cursor)
    {
        /* These clients lay out their controls once at startup. */
        set.fields |= OK_WINDOW_SET_LIMITS;
        set.minimum_width = window->minimum_width = width;
        set.minimum_height = window->minimum_height = height;
    }
    if (window->handlers.text_cursor)
    {
        set.fields |= OK_WINDOW_SET_CURSOR;
        set.cursor = window->cursor = OK_WINDOW_CURSOR_TEXT;
    }
    label(set.title, title);
    label(set.application, app_id);
    if (native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set) < 0)
    {
        return -1;
    }
    strcpy(window->title, set.title);
    /* CREATE_WINDOW leaves CONFIGURE readable even with no compositor. */
    while (!window->client.width)
    {
        int count = native_read_events(window);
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
    if (!title || !app_id || !handlers || width < 16 || height < 16 || width > 4096 || height > 4096)
    {
        errno = EINVAL;
        return NULL;
    }
    if (width * height > 1024 * 768)
    {
        errno = E2BIG;
        return NULL;
    }
    gui_window* window = native_connect(OK_WINDOW_ROLE_PROGRAM);
    if (!window)
    {
        return NULL;
    }
    gui_native_fit(&width, &height, window->max_pixels);
    window->handlers = *handlers;
    if (handlers->widgets)
    {
        handlers->widgets->menu_managed = 1;
    }
    window->user = user;
    gui_repeat_configure(&window->repeat, 25, 400);
    if (create(window, title, app_id, width, height) < 0)
    {
        int saved = errno;
        gui_window_close(window);
        errno = saved;
        return NULL;
    }
    return window;
}

void gui_window_close(gui_window* window)
{
    if (!window)
    {
        return;
    }
    for (gui_window* child = window->popups; child; child = child->sibling)
    {
        child->closing = 1;
    }
    native_collect(window);
    gui_text_input_free(window->input);
    native_unmap(window);
    if (window->client.window)
    {
        ioctl(window->fd, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)window->client.window);
    }
    if (window->fd >= 0)
    {
        close(window->fd);
    }
    free(window);
}

void gui_window_set_title(gui_window* window, const char* title)
{
    struct ok_window_set set = {.size = sizeof(set), .window = window->client.window, .fields = OK_WINDOW_SET_TITLE};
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

int native_cursor(gui_window* window, uint32_t cursor)
{
    if (window->cursor != cursor)
    {
        struct ok_window_set set =
            {.size = sizeof(set), .window = window->client.window, .fields = OK_WINDOW_SET_CURSOR, .cursor = cursor};
        if (native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set) < 0)
        {
            return -1;
        }
        window->cursor = cursor;
    }
    return 0;
}

int native_maximize(gui_window* window)
{
    struct ok_window_set set = {
        .size = sizeof(set),
        .window = window->client.window,
        .fields = OK_WINDOW_SET_STATE,
        .state = OK_WINDOW_STATE_MAXIMIZED
    };
    if (native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set) < 0)
    {
        return -1;
    }
    return native_read_events(window) > 0 ? 0 : -1;
}

void gui_window_minimize(gui_window* window)
{
    struct ok_window_set set = {
        .size = sizeof(set),
        .window = window->client.window,
        .fields = OK_WINDOW_SET_STATE,
        .state = window->state | OK_WINDOW_STATE_MINIMIZED
    };
    native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    for (int i = 0; i < window->count; ++i)
    {
        if (window->watched[i].fd == fd)
        {
            window->watched[i].events = events;
            return 0;
        }
    }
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
    gui_damage all = {.count = 1, .rects = {{0, 0, window->client.width, window->client.height}}};
    gui_window_damage(window, &all);
}

void gui_window_damage(gui_window* window, const gui_damage* changed)
{
    struct gui_native* client = &window->client;
    for (int i = 0; i < changed->count; ++i)
    {
        if (window->painting)
        {
            /* The next frame may be requested from inside draw. */
            gui_damage_add(&window->next, client->width, client->height, changed->rects[i]);
        }
        else
        {
            gui_native_damage(client, changed->rects[i]);
        }
    }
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
    for (gui_window* popup = window->popups; popup; popup = popup->sibling)
    {
        if (popup->stale || popup->dismiss_pending)
        {
            return 0;
        }
    }
    if (window->paste.pending || window->close_pending)
    {
        return 0;
    }
    uint64_t now = now_ns();
    int wait = gui_repeat_timeout(&window->repeat, now / 1000000);
    int method = gui_text_input_timeout(window->input);
    if (method >= 0 && (wait < 0 || method < wait))
    {
        wait = method;
    }
    int retry = gui_native_timeout(&window->client, (uint32_t)(now / 1000000));
    if (!(window->state & OK_WINDOW_STATE_MINIMIZED) && retry >= 0 && (wait < 0 || retry < wait))
    {
        wait = retry;
    }
    for (gui_window* child = window->popups; child; child = child->sibling)
    {
        int repeat = gui_repeat_timeout(&child->repeat, now / 1000000);
        if (repeat >= 0 && (wait < 0 || repeat < wait))
        {
            wait = repeat;
        }
        retry = gui_native_timeout(&child->client, (uint32_t)(now / 1000000));
        if (retry >= 0 && (wait < 0 || retry < wait))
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

static int run(gui_window* window)
{
    while (!window->quit && !window->lost)
    {
        native_menu(window);
        native_collect(window);
        if (!(window->state & OK_WINDOW_STATE_MINIMIZED) && native_draw(window) < 0)
        {
            return 1;
        }
        for (gui_window* child = window->popups; child && !window->quit; child = child->sibling)
        {
            if (!child->closing && !child->dismiss_pending && child->client.serial && !child->stale
                && native_draw(child) < 0)
            {
                /* A dismissal may race the last paint. Its event carries the serial. */
                if (errno == EINVAL && child->stale)
                {
                    continue;
                }
                if (errno != ENXIO)
                {
                    return 1;
                }
                child->client.retry_ms = 0;
                child->client.pending.count = 0;
            }
        }
        if (window->lost)
        {
            errno = ENXIO;
            return 1;
        }
        if (window->quit)
        {
            break;
        }
        sync_input(window);
        struct pollfd fds[2 + MAX_WATCHED] = {{.fd = window->fd, .events = POLLIN}};
        int count = window->count;
        memcpy(fds + 1, window->watched, count * sizeof(*fds));
        int peer = window->input ? gui_text_input_fd(window->input) : -1;
        if (peer >= 0)
        {
            fds[1 + count] = (struct pollfd){.fd = peer, .events = POLLIN};
        }
        if (poll(fds, 1 + count + (peer >= 0), timeout(window)) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return 1;
        }
        /* Drain queued releases before repeating, even after a slow draw. */
        int received = 0;
        if ((fds[0].revents & POLLIN) || window->close_pending)
        {
            while (!window->quit && !window->lost && received < (int)OK_WINDOW_MAX_QUEUED)
            {
                int n = native_read_events(window);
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
        if (window->lost || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)))
        {
            errno = ENXIO;
            return 1;
        }
        if (!window->quit && received < (int)OK_WINDOW_MAX_QUEUED)
        {
            dismiss_pending(window, 0);
            sync_input(window);
            native_collect(window);
            for (gui_window* child = window->popups; child; child = child->sibling)
            {
                if (child->stale && !child->closing)
                {
                    /* EINVAL without a superseding configure is a protocol error. */
                    errno = EINVAL;
                    return 1;
                }
            }
            gui_key key;
            for (gui_window* target = window; target && !window->quit;
                 target = target == window ? window->popups : target->sibling)
            {
                gui_repeat_sync(&target->repeat, target->handlers.widgets);
                if (!target->closing && !window->paste.pending
                    && gui_repeat_fire(&target->repeat, target->mods, gui_now_ms(), &key))
                {
                    if (gui_text_input_can_repeat(target->input))
                    {
                        native_key(target, &key);
                        gui_text_input_repeated(target->input);
                    }
                    gui_wipe(&key, sizeof(key));
                }
            }
            if (!window->quit && window->paste.pending)
            {
                native_paste(window);
            }
            /* CLOSE can overtake an entire queue of older edits. */
            if (window->close_pending && !window->lost && !window->quit && !window->paste.pending)
            {
                window->close_pending = 0;
                if (window->handlers.close)
                {
                    window->handlers.close(window->user);
                }
                else
                {
                    gui_window_quit(window, 0);
                }
            }
        }
        for (int i = 1; i <= count && !window->quit && !window->lost; ++i)
        {
            if (fds[i].revents && window->handlers.ready)
            {
                /* An earlier callback may have removed another watch. */
                for (int j = 0; j < window->count; ++j)
                {
                    if (window->watched[j].fd == fds[i].fd)
                    {
                        window->handlers.ready(window->user, fds[i].fd, fds[i].revents);
                        break;
                    }
                }
            }
        }
        if (!window->quit && !window->lost && window->interval > 0 && now_ns() >= window->deadline)
        {
            gui_window_set_timer(window, window->interval);
            if (window->handlers.timer)
            {
                window->handlers.timer(window->user);
            }
        }
    }
    return window->lost ? 1 : window->status;
}

int gui_window_run(gui_window* window)
{
    int status = run(window);
    if (!window->quit || window->lost)
    {
        int error = window->lost ? ENXIO : errno;
        window->lost = 1;
        ti_event lost = {.size = sizeof(lost), .type = OK_WINDOW_EVENT_SYNC_LOST};
        dispatch(window, &lost);
        if (window->paste.pending)
        {
            window->paste.error = error;
            native_paste(window);
        }
        errno = error;
        return 1;
    }
    if (window->input)
    {
        gui_text_input_finish(window->input);
    }
    return status;
}
