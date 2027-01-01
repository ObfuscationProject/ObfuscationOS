#define _GNU_SOURCE
#include "clock.h"
#include "filewatch.h"
#include "notify.h"

#include <errno.h>
#include <poll.h>

struct app
{
    clock_app clock;
    gui_chrome chrome;
    gui_window* window;
    gui_file_watch zone;
    int fd;
    uint64_t deadline;
    size_t used;
    clock_snapshot reply;
    char drawn[128];
};

static void received(struct app* app, int ok)
{
    if (app->fd >= 0)
    {
        gui_window_unwatch(app->window, app->fd);
        close(app->fd);
        app->fd = -1;
    }
    gui_report(
        "OK_CLOCK request=%c result=%s\n",
        app->clock.request.op,
        !ok                   ? "unknown"
        : app->reply.rejected ? "rejected"
                              : "ok"
    );
    clock_receive(&app->clock, ok ? &app->reply : NULL);
}

static void request(struct app* app)
{
    clock_request r = app->clock.request;
    char line[40];
    int n = snprintf(line, sizeof(line), "OKCLOCK1 %c %llu\n", r.op, (unsigned long long)r.value);
    struct sockaddr_un address;
    app->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (app->fd < 0 || gui_notify_address(&address) || connect(app->fd, (struct sockaddr*)&address, sizeof(address))
        || send(app->fd, line, n, MSG_NOSIGNAL) != n || gui_window_watch(app->window, app->fd, POLLIN))
    {
        received(app, 0);
        return;
    }
    app->used = 0;
    app->deadline = gui_now_ms() + 1000;
}

static void update(struct app* app)
{
    clock_app* c = &app->clock;
    if (c->request.op && app->fd < 0)
    {
        request(app);
    }
    uint64_t now = gui_now_ms();
    if (app->fd >= 0 && now >= app->deadline)
    {
        received(app, 0);
    }
    clock_update(c, time(NULL), now);
    int wait = clock_wait(c);
    if (app->fd >= 0 && (!wait || app->deadline - now < (uint64_t)wait))
    {
        wait = (int)(app->deadline - now);
    }
    gui_window_set_timer(app->window, wait);
    gui_window_redraw(app->window);
}

static void ready(void* user, int fd, short events)
{
    struct app* app = user;
    if (fd == app->zone.fd)
    {
        unsigned changes = gui_watch_read(&app->zone, events);
        if (changes & GUI_WATCH_LOST)
        {
            gui_watch_start(&app->zone, app->window, TS_ZONE_PATH, 0, GUI_WATCH_ENTRIES);
        }
        if (!changes)
        {
            return;
        }
        app->clock.zone.valid = 0;
    }
    else if (fd == app->fd)
    {
        ssize_t n = recv(fd, (char*)&app->reply + app->used, sizeof(app->reply) - app->used, 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
        {
            return;
        }
        if (n > 0)
        {
            app->used += (size_t)n;
            if (app->used < sizeof(app->reply))
            {
                return;
            }
        }
        received(app, n > 0);
    }
    else
    {
        return;
    }
    update(app);
}

static void timer(void* user)
{
    update(user);
}

static void close_request(void* user)
{
    struct app* app = user;
    gui_window_quit(app->window, 0);
}

static void key(void* user, const gui_key* key)
{
    struct app* app = user;
    if (!key->pressed)
    {
        return;
    }
    if (key->code == 16 && (key->mods & GUI_MOD_CTRL))
    {
        close_request(user);
        return;
    }
    app->clock.now = gui_now_ms();
    clock_key(&app->clock, key);
    update(app);
}

static void button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    if (button == 0x110u && pressed)
    {
        int hit = gui_chrome_hit(app->clock.width, x, y);
        if (hit == GUI_CHROME_CLOSE)
        {
            close_request(user);
            return;
        }
        if (hit == GUI_CHROME_MINIMIZE)
        {
            gui_window_minimize(app->window);
            return;
        }
    }
    app->clock.now = gui_now_ms();
    gui_ui_pointer_button(&app->clock.ui, x, y, button, pressed);
    update(app);
}

static void cancel(void* user)
{
    struct app* app = user;
    gui_ui_pointer_cancel(&app->clock.ui);
    update(app);
}

static void motion(void* user, int x, int y)
{
    struct app* app = user;
    if (gui_ui_pointer_motion(&app->clock.ui, x, y))
    {
        update(app);
    }
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    if (steps && (app->clock.page == MONTH || app->clock.page == WORLD))
    {
        clock_key(&app->clock, &(gui_key){.pressed = 1, .sym = steps > 0 ? GUI_KEY_PAGE_DOWN : GUI_KEY_PAGE_UP});
        update(app);
    }
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    app->chrome.focused = focused;
    clock_app* c = &app->clock;
    if (focused && (c->page == ALARMS || c->page == TIMERS) && !c->request.op)
    {
        c->request = (clock_request){'G', 0};
    }
    update(app);
}

static void paste(void* user, const char* text, size_t length, int error)
{
    struct app* app = user;
    if (!error)
    {
        gui_ui_paste(&app->clock.ui, text, length);
    }
    update(app);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    clock_app* c = &app->clock;
    clock_draw(c, canvas);
    int alarms = 0, timers = 0;
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        alarms += !!c->view.alarms[i].id;
        timers += !!c->view.timers[i].id;
    }
    snprintf(
        app->drawn,
        sizeof(app->drawn),
        "page=%d alarms=%d timers=%d running=%d pending=%d",
        c->page,
        alarms,
        timers,
        c->running,
        !!c->request.op
    );
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    gui_report("OK_CLOCK frame=%u %s digest=0x%08x\n", frame, app->drawn, digest);
}

int main(int argc, char** argv)
{
    static struct app app;
    int width = 600, height = GUI_CONTENT_Y + 400, size = OK_THEME_FONT_UI;
    const char* dir = NULL;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--font-dir") && i + 1 < argc)
        {
            dir = argv[++i];
        }
        else if (!strcmp(argv[i], "--font-size") && i + 1 < argc)
        {
            size = atoi(argv[++i]);
        }
        else if (!strcmp(argv[i], "--size") && i + 1 < argc)
        {
            if (sscanf(argv[++i], "%dx%d", &width, &height) != 2)
            {
                return 2;
            }
        }
        else
        {
            return 2;
        }
    }
    if (size < 12 || size > 17)
    {
        return 2;
    }
    const char* title = gui_display_name("clock", "Clock");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, dir, title, GUI_FACE_UI, size);
    int status = 1;
    if (!fonts || clock_init(&app.clock, fonts, &app.chrome, width, height))
    {
        goto done;
    }
    gui_window_handlers handlers = {
        .widgets = &app.clock.ui,
        .draw = draw,
        .key = key,
        .pointer_button = button,
        .pointer_cancel = cancel,
        .pointer_motion = motion,
        .wheel = wheel,
        .paste = paste,
        .close = close_request,
        .timer = timer,
        .ready = ready,
        .focus = focus,
        .presented = presented
    };
    app.fd = app.zone.fd = -1;
    app.window = gui_window_open(title, "org.obfuscationos.clock", width, height, &handlers, &app);
    if (!app.window)
    {
        goto done;
    }
    app.clock.ui.clipboard = gui_window_clipboard(app.window);
    gui_watch_start(&app.zone, app.window, TS_ZONE_PATH, 0, GUI_WATCH_ENTRIES);
    update(&app);
    char hex[260];
    gui_hex(hex, title, strlen(title));
    gui_report("OK_CLOCK ready window=%dx%d font=%d language=%d title=%s\n", width, height, size, app.clock.zh, hex);
    status = gui_window_run(app.window);
    if (app.fd >= 0)
    {
        received(&app, 0);
    }
    gui_watch_stop(&app.zone, app.window);
    gui_window_close(app.window);
done:
    if (status)
    {
        gui_message("OK_CLOCK fail=window errno=%d\n", errno);
    }
    gui_ui_free(&app.clock.ui);
    gui_chrome_close(&app.chrome);
    gui_report("OK_CLOCK exit=%d\n", status);
    return status;
}
