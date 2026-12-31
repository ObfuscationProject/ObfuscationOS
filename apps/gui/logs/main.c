/*
 * wllogs: the desktop log viewer (WT3.3), a Wayland client on okgui.
 *
 *   wllogs [--size WxH] [--font-size PX] [--font-dir DIR] [--interval MS] [--source N] [FILE...]
 *
 * Shows the kernel log, logd's service log (/var/log/system.log, decoded
 * OKLR1 records) and its rotated file, and every FILE given; --source picks
 * the one shown first (0 kernel, 1 system, 2 previous, 3.. the files). In
 * follow mode (the default; Ctrl+Shift+F or the button toggles it) the shown
 * source is checked every --interval ms (500) and reread when its identity, time
 * or size changes, keeping the newest lines in view. Ctrl+R rereads, Ctrl+Q quits.
 *
 * Markers (scripts/test_desktop_apps.py; tests/desktop/reference.c replays
 * them):
 *   OK_LOGS async     file results take effect at OK_LOGS ev=N complete
 *   OK_LOGS ready window=WxH font=PX files=HEX,...|- language=0|1 title=HEX (1: Chinese)
 *   OK_LOGS io=size path=HEX result=E size=N stamp=DEVICE,INODE,GENERATION,SEC,NSEC
 *   OK_LOGS io=read path=HEX result=E bytes=N data=HEX|-
 *   OK_LOGS ev=N key=... | button=... | wheel=... | tick | select=S
 *   OK_LOGS frame=F events=N source=S lines=L focus=F digest=0x...
 *   OK_LOGS exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "../../admind/protocol.h"
#include "../../passwd/client.h"
#include "filejob.h"
#include "gui.h"
#include "logs.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Status texts and paths are cut to their buffers on purpose. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

struct app
{
    gui_chrome chrome;
    int drawn_focus;
    logs_app logs;
    gui_file_job job;
    gui_window* window;
    unsigned events, drawn_events;
    int drawn_source, drawn_lines;
    int interval, ticks;
    struct pw_call auth;
    uint64_t deadline;
    unsigned char response[AD_LOG_HEADER + AD_LOG_MAX + 1];
};

static int fail(const char* step)
{
    gui_message("OK_LOGS fail=%s errno=%d\n", step, errno);
    return 1;
}

static char* hex_of(const void* data, size_t length)
{
    if (!gui_reporting())
    {
        return NULL;
    }
    char* hex = malloc(2 * length + 1);
    if (hex)
    {
        gui_hex(hex, data, length);
    }
    return hex;
}

static int real_size(void* context, const char* path, unsigned long long* size, logs_identity* identity)
{
    (void)context;
    struct stat status;
    int error = stat(path, &status) ? errno : 0;
    if (!error)
    {
        *identity = (logs_identity){
            .device = status.st_dev,
            .inode = status.st_ino,
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
            .generation = status.st_gen,
#endif
            .seconds = status.st_mtim.tv_sec,
            .nanoseconds = status.st_mtim.tv_nsec
        };
    }
    *size = error ? 0 : (unsigned long long)status.st_size;
    return error;
}

static int real_read(void* context, const char* path, char** data, size_t* length)
{
    (void)context;
    int stream = !strcmp(path, "/dev/kmsg") || !strcmp(path, "/proc/kmsg");
    return gui_read_tail(path, stream ? LOGS_TAIL_BYTES : LOGS_TAIL_BYTES + 1, data, length, stream);
}

static void report_log(const logs_request* r)
{
    if (!gui_reporting())
    {
        return;
    }
    for (int i = 0; i < r->source.path_count && i <= r->index; ++i)
    {
        const char* path = r->source.paths[i];
        char* path_hex = hex_of(path, strlen(path));
        logs_identity stamp = r->errors[i] ? (logs_identity){0} : r->identity;
        gui_report(
            "OK_LOGS io=size path=%s result=%d size=%llu stamp=%llu,%llu,%llu,%lld,%lld\n",
            path_hex ? path_hex : "",
            r->errors[i],
            r->errors[i] ? 0 : r->size,
            stamp.device,
            stamp.inode,
            stamp.generation,
            stamp.seconds,
            stamp.nanoseconds
        );
        free(path_hex);
    }
    if (!r->read)
    {
        return;
    }
    const char* path = r->source.paths[r->index];
    int error = r->error;
    const char* buffer = r->data;
    size_t used = r->length;
    char *path_hex = hex_of(path, strlen(path)), *hex = error ? NULL : hex_of(buffer, used);
    gui_report(
        "OK_LOGS io=read path=%s result=%d bytes=%lu data=%s\n",
        path_hex ? path_hex : "",
        error,
        (unsigned long)used,
        hex && *hex ? hex : "-"
    );
    free(path_hex);
    free(hex);
}

static void real_failed(void* context, const char* step, int error)
{
    (void)context;
    gui_operation_error("OK_LOGS", step, error);
}

static void follow_timer(struct app* app)
{
    int ticks = app->logs.checking ? 1 : !app->logs.follow ? 0 : app->logs.error ? app->logs.pause : 1;
    if (ticks != app->ticks)
    {
        app->ticks = ticks;
        long long delay = (long long)ticks * app->interval;
        gui_window_set_timer(app->window, delay > INT_MAX ? INT_MAX : (int)delay);
    }
}

static void after_event(struct app* app)
{
    follow_timer(app);
    if (app->logs.quit)
    {
        gui_window_quit(app->window, 0);
    }
    else if (app->logs.ui.dirty)
    {
        gui_window_redraw(app->window);
    }
    else
    {
        gui_report("OK_LOGS unchanged=%u drawn=%u\n", app->events, app->drawn_events);
    }
}

static void report_completion(void* user)
{
    struct app* app = user;
    if (!app->logs.private)
    {
        report_log(&app->logs.request);
    }
    gui_report("OK_LOGS ev=%u complete\n", ++app->events);
}

static int authenticate(void* context, int previous, const gui_secret* secret)
{
    struct app* app = context;
    if (pw_control(&app->auth, previous ? AD_LOG_PREVIOUS : AD_LOG_CURRENT, secret) != PW_WAITING)
    {
        return -1;
    }
    if (gui_window_watch(app->window, app->auth.fd, POLLIN))
    {
        close(app->auth.fd);
        app->auth.fd = -1;
        return -1;
    }
    app->deadline = gui_now_ms() + PW_TIMEOUT_MS;
    return 0;
}

static void end_snapshot(struct app* app, int complete)
{
    unsigned char* b = app->response;
    size_t n = app->auth.used;
    static const char denied[] = "OKADMIN1 ERROR code=denied\n";
    int valid = complete && n >= AD_LOG_HEADER && n <= AD_LOG_HEADER + AD_LOG_MAX && !memcmp(b, "LOG1", 4)
                && n == AD_LOG_HEADER + 256u * b[4] + b[5];
    gui_window_unwatch(app->window, app->auth.fd);
    close(app->auth.fd);
    app->auth.fd = -1;
    logs_snapshot(
        &app->logs,
        valid ? (char*)b + AD_LOG_HEADER : NULL,
        valid ? n - AD_LOG_HEADER : 0,
        n == sizeof(denied) - 1 && !memcmp(b, denied, n)
    );
    gui_wipe(b, sizeof(app->response));
    gui_report("OK_LOGS snapshot=%s\n", valid ? "read" : "failed");
    after_event(app);
}

static void ready(void* user, int fd, short events)
{
    struct app* app = user;
    if (app->logs.checking && fd == app->auth.fd)
    {
        size_t left = sizeof(app->response) - app->auth.used;
        ssize_t n = recv(fd, app->response + app->auth.used, left, 0);
        if (n > 0)
        {
            app->auth.used += (size_t)n;
        }
        else if (!n || (errno != EINTR && errno != EAGAIN))
        {
            end_snapshot(app, !n);
        }
        return;
    }
    if (gui_file_finished(&app->job, fd, events))
    {
        gui_io_complete(app->logs.io.queue, app->job.work);
        after_event(app);
    }
}

static void key(void* user, const gui_key* key_event)
{
    struct app* app = user;
    if (!app->logs.private)
    {
        gui_report(
            "OK_LOGS ev=%u key=%u mods=%u pressed=%d\n",
            ++app->events,
            key_event->code,
            key_event->mods,
            key_event->pressed
        );
    }
    logs_key(&app->logs, key_event);
    after_event(app);
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    if (focused == app->chrome.focused)
    {
        return;
    }
    if (!focused)
    {
        logs_cancel(&app->logs);
    }
    app->chrome.focused = focused;
    gui_window_redraw(app->window);
}

static void pointer_cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_LOGS ev=%u cancel\n", ++app->events);
    gui_ui_pointer_cancel(&app->logs.ui);
    after_event(app);
}

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    gui_report("OK_LOGS ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, button, pressed, x, y);
    if (button == 0x110u && pressed && gui_chrome_hit(app->logs.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    logs_pointer_button(&app->logs, x, y, button, pressed);
    after_event(app);
}

static void motion(void* user, int x, int y)
{
    struct app* app = user;
    if (app->logs.ui.drag < 0)
    {
        return;
    }
    gui_report("OK_LOGS ev=%u motion x=%d y=%d\n", ++app->events, x, y);
    gui_ui_pointer_motion(&app->logs.ui, x, y);
    after_event(app);
}

static int text_state(void* user, gui_text_state* out)
{
    return gui_ui_text_state(&((struct app*)user)->logs.ui, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct app* app = user;
    if (app->logs.password->visible || app->logs.checking)
    {
        return;
    }
    if (!app->logs.private)
    {
        gui_report_text("OK_LOGS", ++app->events, edit);
    }
    logs_text_edit(&app->logs, edit);
    after_event(app);
}

static int copy_text(void* user, const char* text, size_t length)
{
    int result = gui_window_copy(user, text, length);
    gui_report("OK_LOGS copy result=%d\n", result);
    return result;
}

static void paste(void* user, const char* text, size_t length, int error)
{
    struct app* app = user;
    if (error || app->logs.password->visible || app->logs.checking)
    {
        app->logs.ui.paste_target = -1;
        return;
    }
    if (length > GUI_ENTRY_LIMIT)
    {
        length = gui_cluster_floor(text, length, GUI_ENTRY_LIMIT);
    }
    if (!app->logs.private)
    {
        char* hex = hex_of(text, length);
        gui_report(
            "OK_LOGS ev=%u paste=%s bytes=%lu fnv=0x%08x\n",
            ++app->events,
            hex && length ? hex : "-",
            (unsigned long)length,
            gui_fnv1a(text, length)
        );
        free(hex);
    }
    logs_paste(&app->logs, text, length);
    after_event(app);
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    gui_report("OK_LOGS ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    logs_wheel(&app->logs, x, y, steps);
    after_event(app);
}

static void timer(void* user)
{
    struct app* app = user;
    if (app->logs.checking)
    {
        if (gui_now_ms() >= app->deadline)
        {
            end_snapshot(app, 0);
        }
        return;
    }
    if (!app->logs.follow || app->logs.pending)
    {
        return;
    }
    /* Sleep until the retry but replay the same elapsed intervals. */
    for (int tick = 0; tick < app->ticks; ++tick)
    {
        gui_report("OK_LOGS ev=%u tick\n", ++app->events);
        logs_tick(&app->logs);
    }
    follow_timer(app);
    if (app->logs.ui.dirty)
    {
        gui_window_redraw(app->window);
    }
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    logs_draw(&app->logs, canvas);
    app->drawn_events = app->events;
    app->drawn_source = app->logs.current;
    app->drawn_lines = app->logs.line_count;
    app->drawn_focus = app->chrome.focused;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    if (app->logs.private)
    {
        gui_report("OK_LOGS private-frame=%u digest=-\n", frame);
        return;
    }
    gui_report(
        "OK_LOGS frame=%u events=%u source=%d lines=%d focus=%d digest=0x%08x\n",
        frame,
        app->drawn_events,
        app->drawn_source,
        app->drawn_lines,
        app->drawn_focus,
        digest
    );
}

static void close_request(void* user)
{
    struct app* app = user;
    gui_window_quit(app->window, 0);
}

int main(int argc, char** argv)
{
    static struct app app;
    int width = 600, height = 420 + GUI_CONTENT_Y, size = 14, interval = 500, source = 1;
    const char* font_dir = NULL;
    const char* files[LOGS_MAX_SOURCES];
    int file_count = 0;
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--size") && index + 1 < argc)
        {
            if (sscanf(argv[++index], "%dx%d", &width, &height) != 2)
            {
                return 2;
            }
        }
        else if (!strcmp(argv[index], "--font-size") && index + 1 < argc)
        {
            size = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--font-dir") && index + 1 < argc)
        {
            font_dir = argv[++index];
        }
        else if (!strcmp(argv[index], "--interval") && index + 1 < argc)
        {
            interval = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--source") && index + 1 < argc)
        {
            source = atoi(argv[++index]);
        }
        else if (argv[index][0] != '-' && file_count < LOGS_MAX_SOURCES - 3)
        {
            files[file_count++] = argv[index];
        }
        else
        {
            fprintf(
                stderr,
                "usage: wllogs [--size WxH] [--font-size PX] [--font-dir DIR] [--interval MS] "
                "[--source N] [FILE...]\n"
            );
            return 2;
        }
    }
    const char* name = gui_display_name("logs", "Logs");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, font_dir, name, GUI_FACE_UI, size);
    if (!fonts)
    {
        return fail("fonts");
    }
    logs_io io = {.size = real_size, .read = real_read, .failed = real_failed, .context = &app};
    if (logs_init(&app.logs, fonts, &app.chrome, &io, width, height))
    {
        errno = ENOMEM;
        return fail("init");
    }
    app.logs.authenticate = authenticate;
    app.auth.fd = -1;
    char listed[LOGS_MAX_SOURCES * (2 * LOGS_PATH_MAX + 1)] = "";
    for (int index = 0; index < file_count; ++index)
    {
        if (logs_add_file(&app.logs, files[index]) < 0)
        {
            errno = ENAMETOOLONG;
            return fail("path");
        }
        char* hex = hex_of(files[index], strlen(files[index]));
        if (hex && strlen(listed) + strlen(hex) + 2 < sizeof(listed))
        {
            if (index)
            {
                strcat(listed, ",");
            }
            strcat(listed, hex);
        }
        free(hex);
    }
    gui_window_handlers handlers = {
        .widgets = &app.logs.ui,
        .draw = draw,
        .ready = ready,
        .key = key,
        .pointer_button = pointer_button,
        .pointer_cancel = pointer_cancel,
        .pointer_motion = motion,
        .text_state = text_state,
        .text_edit = text_edit,
        .paste = paste,
        .wheel = wheel,
        .presented = presented,
        .close = close_request,
        .timer = timer,
        .focus = focus
    };
    app.window = gui_window_open(name, "org.obfuscationos.logs", width, height, &handlers, &app);
    if (!app.window)
    {
        return fail("window");
    }
    app.chrome.window = app.window;
    app.logs.ui.clipboard = gui_window_clipboard(app.window);
    app.logs.ui.clipboard.copy = copy_text;
    char* title_hex = hex_of(name, strlen(name));
    gui_report(
        "OK_LOGS ready window=%dx%d font=%d files=%s language=%d title=%s\n",
        width,
        height,
        size,
        *listed ? listed : "-",
        gui_names_locale() == GUI_LOCALE_ZH,
        title_hex ? title_hex : ""
    );
    free(title_hex);
    gui_report("OK_LOGS async\n");
    app.logs.io.queue = gui_file_queue(&app.job, app.window, report_completion, &app);
    gui_report("OK_LOGS ev=%u select=%d\n", ++app.events, source);
    logs_select(&app.logs, source);
    app.interval = interval > 0 ? interval : 500;
    follow_timer(&app);
    gui_window_redraw(app.window);
    int status = gui_window_run(app.window);
    const int ended = status && errno == ENXIO; /* the desktop, not this program */
    if (status && !ended)
    {
        fail("dispatch");
    }
    if (app.auth.fd >= 0)
    {
        close(app.auth.fd);
    }
    gui_file_stop(&app.job);
    gui_window_close(app.window);
    logs_free(&app.logs);
    gui_chrome_close(&app.chrome);
    gui_report("OK_LOGS exit=%d\n", status);
    return status;
}
