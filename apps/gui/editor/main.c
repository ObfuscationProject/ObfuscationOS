/*
 * wledit: the desktop text editor (WT3.3), a Wayland client on okgui.
 *
 *   wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH
 *
 * Opens PATH (a missing file is a new document), edits UTF-8 text and saves
 * durably: the document goes to a new temporary file in the same directory,
 * which is written, fsync'ed and closed, renamed over PATH, and then the
 * directory is fsync'ed; success is reported only after all of that. Keys:
 * Ctrl+S save, Ctrl+O the path field (Enter opens), Ctrl+Q quit (twice with
 * unsaved changes), F10 the File menu, Tab moves the focus.
 *
 * Markers (scripts/test_desktop_apps.py; the hosted reference renderer
 * tests/desktop/reference.c replays the events and file results):
 *   OK_EDIT ready window=WxH font=PX path=HEX
 *   OK_EDIT io=load path=HEX result=E bytes=N fnv=0x... data=HEX|-
 *   OK_EDIT io=save path=HEX result=E bytes=N fnv=0x...
 *   OK_EDIT ev=N key=CODE mods=M pressed=P | button=B pressed=P x=X y=Y | wheel=S x=X y=Y
 *   OK_EDIT frame=F events=N bytes=L fnv=0x... dirty=D digest=0x...
 *   OK_EDIT exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "editor.h"
#include "gui.h"

#define DATA_REPORT_LIMIT 8192u

struct app {
    editor ed;
    gui_window *window;
    unsigned events, drawn_events;
    size_t drawn_length;
    uint32_t drawn_fnv;
    int drawn_dirty;
};

static int fail(const char *step)
{
    gui_report("OK_EDIT fail=%s errno=%d\n", step, errno);
    return 1;
}

static void report_path(char *out, const char *path)
{
    gui_hex(out, path, strlen(path));
}

static int real_load(void *context, const char *path, char **data, size_t *length)
{
    (void)context;
    char path_hex[2 * 512 + 1];
    report_path(path_hex, path);
    int error = 0;
    char *buffer = NULL;
    size_t used = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = errno;
    } else {
        size_t capacity = 0;
        for (;;) {
            if (used == capacity) {
                if (capacity >= EDITOR_MAX_DOCUMENT) {
                    error = EFBIG;
                    break;
                }
                size_t grown = capacity ? capacity * 2 : 4096;
                char *next = realloc(buffer, grown + 1);
                if (!next) {
                    error = ENOMEM;
                    break;
                }
                buffer = next;
                capacity = grown;
            }
            ssize_t got = read(fd, buffer + used, capacity - used);
            if (got < 0) {
                if (errno == EINTR)
                    continue;
                error = errno;
                break;
            }
            if (got == 0)
                break;
            used += (size_t)got;
        }
        close(fd);
    }
    if (error) {
        free(buffer);
        gui_report("OK_EDIT io=load path=%s result=%d bytes=0 fnv=0x%08x data=-\n", path_hex, error, gui_fnv1a("", 0));
        return error;
    }
    if (!buffer)
        buffer = calloc(1, 1);
    if (used <= DATA_REPORT_LIMIT) {
        char *hex = malloc(2 * used + 1);
        if (hex) {
            gui_hex(hex, buffer, used);
            gui_report("OK_EDIT io=load path=%s result=0 bytes=%lu fnv=0x%08x data=%s\n", path_hex, (unsigned long)used,
                       gui_fnv1a(buffer, used), hex);
            free(hex);
        }
    } else {
        gui_report("OK_EDIT io=load path=%s result=0 bytes=%lu fnv=0x%08x data=-\n", path_hex, (unsigned long)used,
                   gui_fnv1a(buffer, used));
    }
    *data = buffer;
    *length = used;
    return 0;
}

static int write_all(int fd, const char *data, size_t length)
{
    while (length) {
        ssize_t wrote = write(fd, data, length);
        if (wrote < 0) {
            if (errno == EINTR)
                continue;
            return errno;
        }
        data += wrote;
        length -= (size_t)wrote;
    }
    return 0;
}

/* The durable save: temporary file, fsync, close, rename, directory fsync. */
static int durable_save(const char *path, const char *data, size_t length)
{
    char temporary[600], directory[512];
    if (snprintf(temporary, sizeof(temporary), "%s.wledit-tmp", path) >= (int)sizeof(temporary))
        return ENAMETOOLONG;
    snprintf(directory, sizeof(directory), "%s", path);
    char *slash = strrchr(directory, '/');
    if (!slash)
        snprintf(directory, sizeof(directory), ".");
    else if (slash == directory)
        directory[1] = 0;
    else
        *slash = 0;
    int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0 && errno == EEXIST) {
        /* A temporary left by an interrupted save of this editor. */
        if (unlink(temporary))
            return errno;
        fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    }
    if (fd < 0)
        return errno;
    int error = write_all(fd, data, length);
    if (!error && fsync(fd))
        error = errno;
    if (close(fd) && !error)
        error = errno;
    if (!error && rename(temporary, path))
        error = errno;
    if (error) {
        unlink(temporary);
        return error;
    }
    int dir = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
        return errno;
    if (fsync(dir))
        error = errno;
    close(dir);
    return error;
}

static int real_save(void *context, const char *path, const char *data, size_t length)
{
    (void)context;
    char path_hex[2 * 512 + 1];
    report_path(path_hex, path);
    int error = durable_save(path, data, length);
    gui_report("OK_EDIT io=save path=%s result=%d bytes=%lu fnv=0x%08x\n", path_hex, error, (unsigned long)length,
               gui_fnv1a(data, length));
    return error;
}

static void after_event(struct app *app)
{
    if (app->ed.quit)
        gui_window_quit(app->window, 0);
    gui_window_redraw(app->window);
}

static void key(void *user, const gui_key *key_event)
{
    struct app *app = user;
    gui_report("OK_EDIT ev=%u key=%u mods=%u pressed=%d\n", ++app->events, key_event->code, key_event->mods,
               key_event->pressed);
    editor_key(&app->ed, key_event);
    after_event(app);
}

static void pointer_button(void *user, int x, int y, uint32_t button, int pressed)
{
    struct app *app = user;
    gui_report("OK_EDIT ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, button, pressed, x, y);
    editor_pointer_button(&app->ed, x, y, button, pressed);
    after_event(app);
}

static void wheel(void *user, int x, int y, int steps)
{
    struct app *app = user;
    gui_report("OK_EDIT ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    editor_wheel(&app->ed, x, y, steps);
    after_event(app);
}

static void draw(void *user, gui_canvas *canvas)
{
    struct app *app = user;
    editor_draw(&app->ed, canvas);
    app->drawn_events = app->events;
    app->drawn_length = app->ed.length;
    app->drawn_fnv = gui_fnv1a(app->ed.data, app->ed.length);
    app->drawn_dirty = app->ed.dirty;
}

static void presented(void *user, unsigned frame, uint32_t digest)
{
    struct app *app = user;
    gui_report("OK_EDIT frame=%u events=%u bytes=%lu fnv=0x%08x dirty=%d digest=0x%08x\n", frame, app->drawn_events,
               (unsigned long)app->drawn_length, app->drawn_fnv, app->drawn_dirty, digest);
}

static void close_request(void *user)
{
    struct app *app = user;
    gui_window_quit(app->window, 0);
}

int main(int argc, char **argv)
{
    static struct app app;
    int width = 560, height = 400, size = 15;
    const char *font_dir = NULL, *path = NULL;
    for (int index = 1; index < argc; ++index) {
        if (!strcmp(argv[index], "--size") && index + 1 < argc) {
            if (sscanf(argv[++index], "%dx%d", &width, &height) != 2)
                return 2;
        } else if (!strcmp(argv[index], "--font-size") && index + 1 < argc) {
            size = atoi(argv[++index]);
        } else if (!strcmp(argv[index], "--font-dir") && index + 1 < argc) {
            font_dir = argv[++index];
        } else if (argv[index][0] != '-' && !path) {
            path = argv[index];
        } else {
            fprintf(stderr, "usage: wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH\n");
            return 2;
        }
    }
    if (!path || strlen(path) >= 500) {
        fprintf(stderr, "usage: wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH\n");
        return 2;
    }
    gui_fontset *fonts = gui_open_ui_fonts(font_dir, size);
    if (!fonts)
        return fail("fonts");
    editor_io io = {.load = real_load, .save = real_save, .context = NULL};
    if (editor_init(&app.ed, fonts, &io, width, height)) {
        errno = ENOMEM;
        return fail("init");
    }
    gui_window_handlers handlers = {.draw = draw, .key = key, .pointer_button = pointer_button, .wheel = wheel,
                                    .presented = presented, .close = close_request};
    app.window = gui_window_open("Editor", "org.obfuscationos.editor", width, height, &handlers, &app);
    if (!app.window)
        return fail("window");
    char path_hex[2 * 512 + 1];
    report_path(path_hex, path);
    gui_report("OK_EDIT ready window=%dx%d font=%d path=%s\n", width, height, size, path_hex);
    editor_open(&app.ed, path);
    gui_window_redraw(app.window);
    int status = gui_window_run(app.window);
    if (status)
        fail("dispatch");
    gui_window_close(app.window);
    editor_free(&app.ed);
    gui_fontset_close(fonts);
    gui_report("OK_EDIT exit=%d\n", status);
    return status;
}
