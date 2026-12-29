/*
 * wlfiles: the desktop file manager (WT3.3), a Wayland client on okgui.
 *
 *   wlfiles [--size WxH] [--font-size PX] [--font-dir DIR] [--editor PATH] [--viewer PATH]
 *           [--select NAME] [DIRECTORY]
 *
 * Lists a directory (folders first), opens folders, opens pictures in the viewer and text in the editor
 * (a separate process on the same compositor), copies a file to the
 * name in the name field (a durable write: temporary, fsync, link,
 * directory fsync), renames to that name, makes a folder of that name and
 * deletes the selection after a second Delete. Every change syncs its
 * directory. Keys: Enter open, Backspace parent, F2 rename, F5 copy, F7 new
 * folder, Delete (twice) delete, Ctrl+L the path field, Ctrl+N the name
 * field, Escape the list, Ctrl+Q quit, Tab moves the focus.
 *
 * Markers (scripts/test_desktop_apps.py; tests/desktop/reference.c replays
 * the events and file results):
 *   OK_FILES async     file results take effect at OK_FILES ev=N complete
 *   OK_FILES ready window=WxH font=PX path=HEX language=0|1 title=HEX (1: Chinese)
 *   OK_FILES io=list path=HEX result=E count=N data=HEX    (lines "d|f SIZE NAME")
 *   OK_FILES io=copy|rename|mkdir|remove|open path=HEX to=HEX result=E
 *   OK_FILES ev=N key=CODE mods=M pressed=P | button=B pressed=P x=X y=Y | wheel=S x=X y=Y
 *   OK_FILES frame=F events=N entries=C selected=S focus=F digest=0x...
 *   OK_FILES exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "../../../lib/image/image.h"
#include "filejob.h"
#include "files.h"
#include "filewatch.h"
#include "gui.h"
#include "recent.h"
#include "seat_options.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Status texts and paths are cut to their buffers on purpose. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#define COPY_LIMIT (16u << 20)
/* What wledit takes on its command line. */
#define EDITOR_PATH_MAX 500

struct app
{
    gui_chrome chrome;
    int drawn_focus;
    files_app files;
    gui_file_job job;
    gui_file_watch watch;
    int delay, rescan;
    gui_window* window;
    const char *editor, *viewer, *font_dir;
    unsigned events, drawn_events;
    size_t drawn_count;
    int drawn_selected;
};

static int fail(const char* step)
{
    gui_message("OK_FILES fail=%s errno=%d\n", step, errno);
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

static void report_pair(const char* operation, const char* path, const char* to, int result)
{
    char *a = hex_of(path, strlen(path)), *b = hex_of(to ? to : "", to ? strlen(to) : 0);
    gui_operation_error("OK_FILES", operation, result);
    gui_report("OK_FILES io=%s path=%s to=%s result=%d\n", operation, a ? a : "", b && *b ? b : "-", result);
    free(a);
    free(b);
}

static int real_list(void* context, const char* path, files_entry** out, size_t* count)
{
    (void)context;
    files_entry* entries = NULL;
    size_t used = 0, capacity = 0;
    int error = 0;
    DIR* directory = opendir(path);
    if (!directory)
    {
        error = errno;
    }
    while (!error)
    {
        errno = 0;
        struct dirent* entry = readdir(directory);
        if (!entry)
        {
            error = errno;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
        {
            continue;
        }
        if (used == capacity)
        {
            if (capacity > SIZE_MAX / sizeof(*entries) / 2)
            {
                error = ENOMEM;
                break;
            }
            size_t grown = capacity ? capacity * 2 : 32;
            files_entry* next = realloc(entries, grown * sizeof(*next));
            if (!next)
            {
                error = ENOMEM;
                break;
            }
            entries = next;
            capacity = grown;
        }
        files_entry* item = &entries[used];
        memset(item, 0, sizeof(*item));
        snprintf(item->name, sizeof(item->name), "%s", entry->d_name);
        struct stat status;
        if (fstatat(dirfd(directory), entry->d_name, &status, AT_SYMLINK_NOFOLLOW) == 0)
        {
            item->directory = S_ISDIR(status.st_mode);
            item->size = (unsigned long long)status.st_size;
        }
        ++used;
    }
    if (directory)
    {
        closedir(directory);
    }
    if (error)
    {
        free(entries);
        return error;
    }
    *out = entries;
    *count = used;
    return 0;
}

static int real_copy(void* context, const char* from, const char* to)
{
    (void)context;
    char* data = NULL;
    size_t length = 0;
    int error = gui_read_regular(from, COPY_LIMIT, &data, &length);
    if (!error)
    {
        error = gui_durable_create(to, data, length);
    }
    struct stat source, made;
    if (!error && !stat(from, &source) && !stat(to, &made))
    {
        /* A program stays one: who may read the copy may run it if the source
         * could be run. Nobody gains what the source did not give. The copy is
         * complete without this, so a file system without modes is no error. */
        mode_t mode = (made.st_mode | (made.st_mode & 0444) >> 2) & source.st_mode & 0777;
        if (mode != (made.st_mode & 0777))
        {
            (void)!chmod(to, mode);
        }
    }
    free(data);
    return error;
}

static int real_rename(void* context, const char* from, const char* to)
{
    (void)context;
    return gui_move_file(from, to);
}

static int real_remove(void* context, const char* path, int directory)
{
    (void)context;
    return gui_remove(path, directory);
}

static int real_mkdir(void* context, const char* path)
{
    (void)context;
    return gui_make_directory(path);
}

/* Check the complete UTF-8 document, including a sequence split by a read. */
static int probe_file(const char* path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0)
    {
        return errno;
    }
    struct stat st;
    int result = fstat(fd, &st) ? errno : !S_ISREG(st.st_mode) ? ENOTSUP : 0;
    gui_utf8 state;
    gui_utf8_reset(&state);
    unsigned char bytes[4096];
    size_t used = 0, total = 0;
    while (!result)
    {
        ssize_t n = read(fd, bytes + used, sizeof(bytes) - used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0)
        {
            result = errno;
            break;
        }
        used += n;
        if (!total && used < 32 && n)
        {
            continue;
        }
        if (!total && image_probe(bytes, used))
        {
            result = FILES_PICTURE;
            break;
        }
        total += used;
        if (total > (10u << 20))
        {
            result = EFBIG;
            break;
        }
        for (size_t i = 0; i < used; i++)
        {
            unsigned char b = bytes[i];
            uint32_t out[2];
            if ((state.need && (b < state.lower || b > state.upper))
                || (!state.need && b >= 128 && (b < 194 || b > 244))
                || (b < 32 && b != '\t' && b != '\r' && b != '\n' && b != '\f') || b == 127)
            {
                result = ENOTSUP;
                break;
            }
            gui_utf8_feed(&state, b, out);
        }
        if (!n)
        {
            if (state.need)
            {
                result = ENOTSUP;
            }
            break;
        }
        used = 0;
    }
    close(fd);
    return result;
}

static int real_open(void* context, const char* path)
{
    struct app* app = context;
    int result = app->files.request.error;
    if (result > 0)
    {
        report_pair("open", path, NULL, result);
        return result;
    }
    if (strlen(path) >= EDITOR_PATH_MAX)
    {
        report_pair("open", path, NULL, ENAMETOOLONG);
        return ENAMETOOLONG;
    }
    int picture = result == FILES_PICTURE;
    char* program = picture ? (char*)"wlviewer" : (char*)"wledit";
    int error = 0;
    pid_t child = fork();
    if (child < 0)
    {
        error = errno;
    }
    else if (child == 0)
    {
        char* with_fonts[] = {program, (char*)"--font-dir", (char*)app->font_dir, (char*)path, NULL};
        char* plain[] = {program, (char*)path, NULL};
        signal(SIGPIPE, SIG_DFL);
        if (!picture && !strcmp(app->editor, "/bin/wledit"))
        {
            int text = 0, logs = 0;
            gui_seat_options("defaults", &text, &logs);
            if (gui_use_logs(path, text, logs))
            {
                char* args[] = {"wllogs", "--source", "3", (char*)path, NULL};
                execv("/bin/wllogs", args);
                _exit(127);
            }
        }
        execv(picture ? app->viewer : app->editor, app->font_dir ? with_fonts : plain);
        _exit(127);
    }
    report_pair(picture ? "view" : "open", path, NULL, error);
    return error ? error : result;
}

static void after_event(struct app* app)
{
    if (app->files.quit)
    {
        gui_window_quit(app->window, app->files.write_error != 0);
    }
    else if (app->files.ui.dirty || (app->rescan && !app->files.pending))
    {
        gui_window_redraw(app->window);
    }
    else
    {
        gui_report("OK_FILES unchanged=%u drawn=%u\n", app->events, app->drawn_events);
    }
}

static void report_files(const files_request* r)
{
    if (r->operation == FILES_OPEN)
    {
        return;
    }
    static const char* const operations[] = {"list", "copy", "rename", "mkdir", "remove"};
    if (r->operation != FILES_LIST)
    {
        report_pair(
            operations[r->operation],
            r->operation == FILES_MKDIR ? r->to : r->from,
            r->operation == FILES_COPY || r->operation == FILES_RENAME ? r->to : NULL,
            r->error
        );
        return;
    }
    const char* path = r->cwd;
    size_t used = r->count;
    const files_entry* entries = r->entries;
    int error = r->list_error;
    gui_operation_error("OK_FILES", "list", error);
    /* The report: one line per entry, "d|f SIZE NAME". */
    if (used > (SIZE_MAX / 2 - 1) / (FILES_NAME_MAX + 32))
    {
        return;
    }
    size_t text_capacity = used * (FILES_NAME_MAX + 32) + 1, text_used = 0;
    char* text = gui_reporting() ? malloc(text_capacity) : NULL;
    if (text)
    {
        for (size_t index = 0; index < used && !error; ++index)
        {
            text_used += (size_t)snprintf(
                text + text_used,
                text_capacity - text_used,
                "%c %llu %s\n",
                entries[index].directory ? 'd' : 'f',
                entries[index].size,
                entries[index].name
            );
        }
        char *hex = hex_of(text, text_used), *path_hex = hex_of(path, strlen(path));
        gui_report(
            "OK_FILES io=list path=%s result=%d count=%lu data=%s\n",
            path_hex ? path_hex : "",
            error,
            (unsigned long)(error ? 0 : used),
            error || !hex || !*hex ? "-" : hex
        );
        free(hex);
        free(path_hex);
        free(text);
    }
}

static void report_completion(void* user)
{
    struct app* app = user;
    report_files(&app->files.request);
    gui_report("OK_FILES ev=%u complete\n", ++app->events);
}

static void close_request(void* user);

static void watch_directory(void* user, const char* path)
{
    struct app* app = user;
#ifdef OK_GUI_NATIVE
    struct gui_recent list;
    gui_recent_list("files", &list, path);
#endif
    app->delay = app->rescan = 0;
    gui_window_set_timer(app->window, gui_exit_pipe[0] < 0 ? 100 : 0);
    gui_watch_start(&app->watch, app->window, path, 1, GUI_WATCH_ENTRIES);
}

static void ready(void* user, int fd, short events)
{
    struct app* app = user;
    if (gui_file_exit_requested(fd))
    {
        close_request(app);
        return;
    }
    if (fd >= 0 && fd == app->watch.fd)
    {
        if (gui_watch_read(&app->watch, events))
        {
            /* One scan covers the entire burst, even if the queue overflowed.
             * Reattach before reading, so a hidden window needs no more wakes. */
            gui_watch_stop(&app->watch, app->window);
            app->delay = gui_exit_pipe[0] < 0 ? 3 : 1;
            gui_window_set_timer(app->window, gui_exit_pipe[0] < 0 ? 100 : 300);
        }
        return;
    }
    if (gui_file_finished(&app->job, fd, events))
    {
        gui_io_complete(app->files.io.queue, app->job.work);
        after_event(app);
    }
}

static void timer(void* user)
{
    struct app* app = user;
    ready(user, -1, 0);
    if (app->delay && !--app->delay)
    {
        if (gui_exit_pipe[0] >= 0)
        {
            gui_window_set_timer(app->window, 0);
        }
        app->rescan = 1;
        gui_window_redraw(app->window);
    }
}

static void key(void* user, const gui_key* key_event)
{
    struct app* app = user;
    gui_report(
        "OK_FILES ev=%u key=%u mods=%u pressed=%d\n",
        ++app->events,
        key_event->code,
        key_event->mods,
        key_event->pressed
    );
    files_key(&app->files, key_event);
    after_event(app);
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    if (focused == app->chrome.focused)
    {
        return;
    }
    app->chrome.focused = focused;
    gui_window_redraw(app->window);
}

static void pointer_cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_FILES ev=%u cancel\n", ++app->events);
    gui_ui_pointer_cancel(&app->files.ui);
    after_event(app);
}

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    gui_report("OK_FILES ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, button, pressed, x, y);
    if (button == 0x110u && pressed && gui_chrome_hit(app->files.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    files_pointer_button(&app->files, x, y, button, pressed);
    after_event(app);
}

static void pointer_motion(void* user, int x, int y)
{
    struct app* app = user;
    if (app->files.ui.drag < 0)
    {
        return;
    }
    gui_report("OK_FILES ev=%u motion x=%d y=%d\n", ++app->events, x, y);
    files_pointer_motion(&app->files, x, y);
    after_event(app);
}

static int copy_text(void* context, const char* text, size_t length)
{
    int result = gui_window_copy(context, text, length);
    gui_report("OK_FILES copy result=%d\n", result ? errno : 0);
    return result;
}

/* An entry takes at most GUI_ENTRY_LIMIT bytes, so a longer paste is cut
 * here and the report holds all of what the core gets. */
static void paste(void* user, const char* text, size_t length, int error)
{
    struct app* app = user;
    if (error)
    {
        return; /* nothing to paste: the field stays */
    }
    if (length > GUI_ENTRY_LIMIT)
    {
        length = gui_cluster_floor(text, length, GUI_ENTRY_LIMIT);
    }
    if (gui_reporting())
    {
        char* hex = hex_of(text, length);
        if (!hex)
        {
            return;
        }
        gui_report(
            "OK_FILES ev=%u paste=%s bytes=%lu fnv=0x%08x\n",
            ++app->events,
            length ? hex : "-",
            (unsigned long)length,
            gui_fnv1a(text, length)
        );
        free(hex);
    }
    files_paste(&app->files, text, length);
    after_event(app);
}

static int text_state(void* user, gui_text_state* out)
{
    return gui_ui_text_state(&((struct app*)user)->files.ui, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct app* app = user;
    gui_report_text("OK_FILES", ++app->events, edit);
    files_text_edit(&app->files, edit);
    after_event(app);
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    gui_report("OK_FILES ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    files_wheel(&app->files, x, y, steps);
    after_event(app);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    files_draw(&app->files, canvas);
    app->drawn_events = app->events;
    app->drawn_count = app->files.count;
    app->drawn_selected = app->files.list->selected;
    app->drawn_focus = app->chrome.focused;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    gui_report(
        "OK_FILES frame=%u events=%u entries=%lu selected=%d focus=%d digest=0x%08x\n",
        frame,
        app->drawn_events,
        (unsigned long)app->drawn_count,
        app->drawn_selected,
        app->drawn_focus,
        digest
    );
    /* Both compositors withhold frames from hidden windows and locked sessions. */
    if (app->rescan && !app->files.pending && !app->files.quit)
    {
        gui_report("OK_FILES ev=%u refresh\n", ++app->events);
        files_refresh(&app->files);
        after_event(app);
    }
}

static void close_request(void* user)
{
    struct app* app = user;
    gui_report("OK_FILES ev=%u close\n", ++app->events);
    files_request_quit(&app->files);
    after_event(app);
}

int main(int argc, char** argv)
{
    static struct app app;
    gui_best_effort_messages();
    int width = 560, height = 420 + GUI_CONTENT_Y, size = 15;
    const char *font_dir = NULL, *path = "/", *selection = NULL;
    app.editor = "/bin/wledit";
    app.viewer = "/bin/wlviewer";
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
        else if (!strcmp(argv[index], "--select") && index + 1 < argc)
        {
            selection = argv[++index];
        }
        else if (!strcmp(argv[index], "--editor") && index + 1 < argc)
        {
            app.editor = argv[++index];
        }
        else if (!strcmp(argv[index], "--viewer") && index + 1 < argc)
        {
            app.viewer = argv[++index];
        }
        else if (argv[index][0] != '-')
        {
            path = argv[index];
        }
        else
        {
            fprintf(
                stderr,
                "usage: wlfiles [--size WxH] [--font-size PX] [--font-dir DIR] [--editor PATH] [--viewer PATH] "
                "[--select NAME] "
                "[DIRECTORY]\n"
            );
            return 2;
        }
    }
    /* The views join names to the path: make it absolute (the launcher passes "."). */
    char* resolved = path[0] != '/' ? realpath(path, NULL) : NULL;
    if (resolved)
    {
        path = resolved;
    }
    /* Editors started from here are reaped by the kernel. */
    signal(SIGCHLD, SIG_IGN);
    app.font_dir = font_dir;
    const char* name = gui_display_name("files", "Files");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, font_dir, name, GUI_FACE_UI, size);
    if (!fonts)
    {
        return fail("fonts");
    }
    app.watch.fd = -1;
    files_io io = {
        .watch = watch_directory,
        .list = real_list,
        .copy = real_copy,
        .rename = real_rename,
        .remove = real_remove,
        .mkdir = real_mkdir,
        .probe = probe_file,
        .open = real_open,
        .context = &app
    };
    if (files_init(&app.files, fonts, &app.chrome, &io, width, height))
    {
        errno = ENOMEM;
        return fail("init");
    }
    gui_window_handlers handlers = {
        .widgets = &app.files.ui,
        .draw = draw,
        .ready = ready,
        .timer = timer,
        .key = key,
        .pointer_button = pointer_button,
        .pointer_cancel = pointer_cancel,
        .wheel = wheel,
        .presented = presented,
        .close = close_request,
        .focus = focus,
        .pointer_motion = pointer_motion,
        .paste = paste,
        .text_state = text_state,
        .text_edit = text_edit
    };
    app.window = gui_window_open(name, "org.obfuscationos.files", width, height, &handlers, &app);
    if (!app.window)
    {
        return fail("window");
    }
    app.chrome.window = app.window;
    app.files.ui.clipboard = gui_window_clipboard(app.window);
    app.files.ui.clipboard.copy = copy_text;
    char *path_hex = hex_of(path, strlen(path)), *title_hex = hex_of(name, strlen(name));
    gui_report(
        "OK_FILES ready window=%dx%d font=%d path=%s language=%d title=%s\n",
        width,
        height,
        size,
        path_hex ? path_hex : "",
        gui_names_locale() == GUI_LOCALE_ZH,
        title_hex ? title_hex : ""
    );
    free(path_hex);
    free(title_hex);
    gui_report("OK_FILES async\n");
    if (gui_file_watch_exit(app.window))
    {
        return fail("signals");
    }
    app.files.io.queue = gui_file_queue(&app.job, app.window, report_completion, &app);
    files_reveal(&app.files, path, selection);
    gui_window_redraw(app.window);
    int status = gui_window_run(app.window);
    const int ended = status && errno == ENXIO; /* the desktop, not this program */
    if (app.files.force_quit)
    {
        _Exit(1);
    }
    if (status && !ended)
    {
        fail("dispatch");
    }
    if (files_writing(&app.files))
    {
        app.files.quit_after_write = 1;
        gui_file_drain(&app.job, app.files.io.queue, "OK_FILES");
    }
    if (app.files.write_requested)
    {
        status = app.files.write_error != 0;
    }
    gui_watch_stop(&app.watch, app.window);
    gui_file_stop(&app.job);
    gui_window_close(app.window);
    files_free(&app.files);
    free(resolved);
    gui_chrome_close(&app.chrome);
    gui_report("OK_FILES exit=%d\n", status);
    return status;
}
