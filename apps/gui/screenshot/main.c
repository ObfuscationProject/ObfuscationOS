/* wlshot receives at most one frame from a sessiond-launched channel. */
#define _GNU_SOURCE
#include "../local_clock.h"
#include "filejob.h"
#include "notify.h"
#include "shot.h"
#ifdef OK_GUI_NATIVE
#include "native/window.h"
#endif

#include <sys/socket.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct app
{
    struct shot_view view;
    gui_chrome chrome;
    gui_window *window, *origin;
    gui_file_job job;
    gui_io_queue queue;
    enum shot_page previous, drawn;
    int channel, mode, confirmed, shown, open_files, watching_exit;
    int drawn_focus, drawn_mode, drawn_delay;
    unsigned events, drawn_events;
    uint32_t serial;
    uint64_t due;
};

#ifdef OK_GUI_NATIVE
static int channel(void)
{
    const char* value = getenv(SHOT_CHANNEL);
    if (!value)
    {
        return -1;
    }
    char* end;
    long fd = strtol(value, &end, 10);
    if (*end || fd < 3 || fd > INT_MAX || unsetenv(SHOT_CHANNEL) || fcntl((int)fd, F_SETFD, FD_CLOEXEC))
    {
        return -1;
    }
    return (int)fd;
}

static int receive(int fd, void* data, size_t size, uint64_t deadline)
{
    while (size)
    {
        uint64_t now = gui_now_ms();
        struct pollfd source = {.fd = fd, .events = POLLIN};
        if (now >= deadline)
        {
            return -1;
        }
        int ready = poll(&source, 1, (int)(deadline - now));
        if (ready < 0 && errno == EINTR)
        {
            continue;
        }
        if (ready <= 0)
        {
            return -1;
        }
        ssize_t n = read(fd, data, size);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
        {
            continue;
        }
        if (n <= 0)
        {
            return -1;
        }
        size -= (size_t)n;
        data = (char*)data + n;
    }
    return 0;
}

static int capture(struct app* app)
{
    unsigned char mode = app->mode;
    struct shot_extent extent;
    uint64_t deadline = gui_now_ms() + 30000;
    int fd = app->channel;
    if (send(fd, &mode, 1, MSG_NOSIGNAL) != 1 || receive(fd, &extent, sizeof(extent), deadline) || !extent.width
        || extent.width > 8192 || !extent.height || extent.height > 8192)
    {
        return -1;
    }
    struct shot_image* image = &app->view.image;
    struct gui_clock clock = {0};
    if (!gui_local_time(&clock, time(NULL), &image->when))
    {
        return -1;
    }
    size_t bytes = extent.width * extent.height * sizeof(uint32_t);
    image->pixels = malloc(bytes);
    if (!image->pixels || receive(fd, image->pixels, bytes, deadline))
    {
        return -1;
    }
    image->width = extent.width;
    image->height = extent.height;
    int dx = mode == SHOT_AREA ? image->width / 4 : 0;
    int dy = mode == SHOT_AREA ? image->height / 4 : 0;
    image->area = (gui_rect){dx, dy, image->width - dx * 2, image->height - dy * 2};
    return 0;
}
#endif

static int copy_image(gui_window* window, uint32_t serial, const struct shot_image* image)
{
#ifdef OK_GUI_NATIVE
    if (window && serial && image->png && image->length <= OK_WINDOW_MAX_CLIPBOARD)
    {
        struct ok_window_clipboard item = {
            .size = sizeof(item),
            .serial = serial,
            .data = (uintptr_t)image->png,
            .length = (uint32_t)image->length,
            .type = "image/png"
        };
        return !native_request(window, OK_WINDOW_IOC_SET_CLIPBOARD, &item);
    }
#else
    (void)window;
    (void)serial;
    (void)image;
#endif
    return 0;
}

static void write_image(void* user)
{
    struct app* app = user;
    struct shot_image* image = &app->view.image;
    image->error = shot_save(image, getenv("HOME"));
}

static void finished(void* user, int error)
{
    struct app* app = user;
    struct shot_view* v = &app->view;
    if (error)
    {
        v->image.error = error;
    }
    if (v->image.error)
    {
        v->closing = 0;
        shot_page(v, FAILED);
        gui_notify(gui_text("Could not save screenshot.", "截图保存失败。"), 1);
        gui_operation_error("OK_SHOT", "save", v->image.error);
    }
    else
    {
        v->copied = copy_image(app->origin ? app->origin : app->window, app->serial, &v->image);
        gui_report(
            "OK_SHOT saved=%s width=%d height=%d copied=%d\n",
            v->image.name,
            v->image.area.width,
            v->image.area.height,
            v->copied
        );
        gui_notify(gui_text("Screenshot saved.", "截图已保存。"), 0);
        shot_page(v, SAVED);
        if (v->closing)
        {
            gui_window_quit(app->window, 0);
        }
    }
    if (app->origin)
    {
        gui_window_close(app->origin);
        app->origin = NULL;
    }
    gui_window_redraw(app->window);
}

static void save(struct app* app)
{
    shot_page(&app->view, WRITING);
    gui_io_submit(app->queue, (gui_io_work){write_image, finished, app});
}

static void close_request(void* user)
{
    struct app* app = user;
    struct shot_view* v = &app->view;
    if (v->page == WRITING)
    {
        v->closing = 1;
    }
    else if (v->page == FAILED || v->page == SELECT_AREA)
    {
        app->previous = v->page;
        shot_page(v, DISCARD);
    }
    else if (v->page == DISCARD)
    {
        shot_page(v, app->previous);
    }
    else
    {
        app->confirmed = 0;
        gui_window_quit(app->window, 0);
    }
    gui_window_redraw(app->window);
}

static void act(struct app* app)
{
    struct shot_view* v = &app->view;
    gui_widget* action = v->action;
    v->action = NULL;
    if (action == v->primary)
    {
        switch (v->page)
        {
            case CHOOSE:
#ifdef OK_GUI_NATIVE
                if (app->channel >= 0 && app->shown && app->chrome.focused && app->window->press)
                {
                    app->mode = SHOT_SCREEN + v->mode->selected;
                    app->serial = app->window->press;
                    app->confirmed = 1;
                    gui_window_minimize(app->window);
                    if (v->delay->selected)
                    {
                        app->due = gui_now_ms() + 3000;
                        gui_window_set_timer(app->window, 100);
                    }
                    else
                    {
                        gui_window_quit(app->window, 0);
                    }
                    break;
                }
#endif
                shot_page(v, UNAVAILABLE);
                break;
            case SELECT_AREA:
            case FAILED:
#ifdef OK_GUI_NATIVE
                app->serial = app->window->press;
#endif
                save(app);
                break;
            case SAVED:
                app->open_files = 1;
                gui_window_quit(app->window, 0);
                break;
            default:
                close_request(app);
                break;
        }
    }
    else if (action == v->secondary)
    {
        if (v->page == DISCARD)
        {
            gui_window_quit(app->window, 0);
        }
        else
        {
            close_request(app);
        }
    }
#ifdef OK_GUI_NATIVE
    else if (action == v->copy)
    {
        v->copied = copy_image(app->window, app->window->press, &v->image);
        shot_page(v, SAVED);
    }
#endif
    gui_window_redraw(app->window);
}

static void screenshot(void* user, int action)
{
    struct app* app = user;
    struct shot_view* v = &app->view;
    if (!app->confirmed && v->page == CHOOSE)
    {
        v->mode->selected = shot_shortcut(action) - SHOT_SCREEN;
        v->delay->selected = 0;
        v->action = v->primary;
        act(app);
    }
}

static void key(void* user, const gui_key* k)
{
    struct app* app = user;
    struct shot_view* v = &app->view;
    if (v->page == CHOOSE)
    {
        gui_report("OK_SHOT ev=%u key=%u mods=%u pressed=%d\n", ++app->events, k->code, k->mods, k->pressed);
    }
    if (k->pressed == 1 && (k->mods & GUI_MOD_CTRL) && k->code == 16)
    {
        if (v->closing && (k->mods & GUI_MOD_SHIFT))
        {
            _Exit(1);
        }
        close_request(app);
        return;
    }
    if (k->pressed == 1 && k->sym == GUI_KEY_ESCAPE)
    {
        if (v->closing)
        {
            v->closing = 0;
            gui_window_redraw(app->window);
        }
        else
        {
            close_request(app);
        }
        return;
    }
#ifndef OK_GUI_NATIVE
    gui_shortcuts keys;
    gui_shortcuts_parse(&keys, "");
    int action = gui_shortcut(&keys, k);
    if (shot_shortcut(action))
    {
        screenshot(app, action);
        return;
    }
#endif
    if (!app->confirmed)
    {
        shot_key(v, k);
    }
    act(app);
}

static void button(void* user, int x, int y, uint32_t code, int pressed)
{
    struct app* app = user;
    if (app->view.page == CHOOSE)
    {
        gui_report("OK_SHOT ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, code, pressed, x, y);
    }
    int hit = gui_chrome_hit(app->view.width, x, y);
    if (pressed && code == 0x110 && hit == GUI_CHROME_CLOSE)
    {
        close_request(app);
    }
    else if (pressed && code == 0x110 && hit == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    else if (!app->confirmed)
    {
        shot_button(&app->view, x, y, code, pressed);
        act(app);
    }
}

static void motion(void* user, int x, int y)
{
    struct app* app = user;
    if (app->view.dragging)
    {
        shot_motion(&app->view, x, y);
        gui_window_redraw(app->window);
    }
}

static void cancel(void* user)
{
    struct app* app = user;
    if (app->view.page == CHOOSE)
    {
        gui_report("OK_SHOT ev=%u cancel\n", ++app->events);
    }
    shot_cancel(&app->view);
    gui_window_redraw(app->window);
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    app->chrome.focused = focused;
    cancel(app);
}

static void ready(void* user, int fd, short events)
{
    struct app* app = user;
    if (gui_file_finished(&app->job, fd, events))
    {
        gui_io_complete(app->queue, app->job.work);
    }
    else if (gui_file_exit_requested(fd))
    {
        close_request(app);
    }
}

static void timer(void* user)
{
    struct app* app = user;
    if (app->due && gui_now_ms() >= app->due)
    {
        gui_window_quit(app->window, 0);
    }
    else if (app->watching_exit && gui_file_exit_requested(-1))
    {
        close_request(app);
    }
}

static void draw(void* user, gui_canvas* c)
{
    struct app* app = user;
    shot_draw(&app->view, c);
    app->drawn_events = app->events;
    app->drawn = app->view.page;
    app->drawn_mode = app->view.mode->selected;
    app->drawn_delay = app->view.delay->selected;
    app->drawn_focus = app->chrome.focused;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    if (app->drawn == SAVED && !app->due)
    {
        app->due = gui_now_ms() + 8000;
        gui_window_set_timer(app->window, 250);
        gui_report("OK_SHOT notice\n");
    }
    app->shown = 1;
    if (app->drawn == CHOOSE)
    {
        gui_report(
            "OK_SHOT frame=%u events=%u mode=%d delay=%d focus=%d digest=0x%08x\n",
            frame,
            app->drawn_events,
            app->drawn_mode,
            app->drawn_delay,
            app->drawn_focus,
            digest
        );
    }
}

static int run(struct app* app, enum shot_page page)
{
    int width = page == SELECT_AREA ? 560 : 472;
    int height = GUI_CONTENT_Y + (page == SELECT_AREA ? 400 : page == CHOOSE ? 244 : 148);
    gui_window_handlers handlers = {
        .widgets = &app->view.ui,
        .screenshot = page == CHOOSE ? screenshot : NULL,
        .draw = draw,
        .presented = presented,
        .key = key,
        .pointer_button = button,
        .pointer_motion = motion,
        .pointer_cancel = cancel,
        .focus = focus,
        .close = close_request,
        .ready = ready,
        .timer = timer
    };
    app->due = app->confirmed = app->shown = app->chrome.focused = 0;
    shot_page(&app->view, page);
    app->window = gui_window_open(app->chrome.name, "org.obfuscationos.screenshot", width, height, &handlers, app);
    if (!app->window)
    {
        return 1;
    }
    app->chrome.window = app->window;
    app->watching_exit = page != CHOOSE;
    if (!app->watching_exit)
    {
        char title[256];
        gui_hex(title, app->chrome.name, strlen(app->chrome.name));
        gui_report(
            "OK_SHOT ready window=%dx%d font=%d chooser=1 language=%d title=%s\n",
            width,
            height,
            OK_THEME_FONT_UI,
            gui_names_locale() == GUI_LOCALE_ZH,
            title
        );
    }
    else
    {
        app->queue = gui_file_queue(&app->job, app->window, NULL, NULL);
        if (gui_file_watch_exit(app->window))
        {
            return 1;
        }
        if (page == WRITING)
        {
            save(app);
        }
    }
    int status = gui_window_run(app->window);
    if (app->job.work.run)
    {
        gui_file_drain(&app->job, app->queue, "OK_SHOT");
    }
    gui_file_stop(&app->job);
    return status;
}

int main(int argc, char** argv)
{
    static struct app app = {.channel = -1};
    const char* fonts = NULL;
    gui_best_effort_messages();
#ifdef OK_GUI_NATIVE
    app.channel = channel();
    if (app.channel >= 0 && argc == 2 && strlen(argv[1]) == 1 && argv[1][0] >= '1' && argv[1][0] <= '3')
    {
        app.mode = argv[1][0] - '0';
        app.confirmed = 1;
    }
#endif
    if (argc == 3 && !strcmp(argv[1], "--font-dir"))
    {
        fonts = argv[2];
    }
    else if (argc != 1 && !app.confirmed)
    {
        return 2;
    }
    if (!gui_chrome_open_app(
            &app.chrome,
            fonts,
            gui_display_name("screenshot", "Screenshot"),
            GUI_FACE_UI,
            OK_THEME_FONT_UI
        )
        || shot_init(&app.view, &app.chrome))
    {
        return 1;
    }
    int status = app.confirmed ? 0 : run(&app, CHOOSE);
#ifdef OK_GUI_NATIVE
    if (!status && app.confirmed)
    {
        int failed = capture(&app);
        app.view.expired = failed;
        close(app.channel);
        app.channel = -1;
        if (failed || app.mode == SHOT_AREA)
        {
            gui_window_close(app.window);
        }
        else
        {
            app.origin = app.window;
        }
        app.window = NULL;
        status = run(&app, failed ? UNAVAILABLE : app.mode == SHOT_AREA ? SELECT_AREA : WRITING);
    }
#endif
    if (app.channel >= 0)
    {
        close(app.channel);
    }
    gui_window_close(app.window);
    gui_window_close(app.origin);
    gui_ui_free(&app.view.ui);
    gui_chrome_close(&app.chrome);
    free(app.view.image.pixels);
    free(app.view.image.png);
    gui_report("OK_SHOT exit=%d\n", status);
    if (app.open_files)
    {
        execl("/bin/wlfiles", "wlfiles", "--select", app.view.image.name, "Pictures", (char*)NULL);
        return 1;
    }
    return status;
}
