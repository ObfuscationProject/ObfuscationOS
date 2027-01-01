/*
 * wlfiles: the desktop file manager (WT3.3), an okgui client.
 *
 *   wlfiles [--size WxH] [--font-size PX] [--font-dir DIR] [--editor PATH] [--viewer PATH] [--music PATH]
 *           [--select NAME] [DIRECTORY]
 *
 * Markers (scripts/test_desktop_apps.py; tests/desktop/reference.c replays
 * the events and file results):
 *   OK_FILES async     file results take effect at OK_FILES ev=N complete
 *   OK_FILES ready window=WxH font=PX path=HEX language=0|1 title=HEX (1: Chinese)
 *   OK_FILES cwd=HEX   the real path of the folder, before its list, where the two differ
 *   OK_FILES io=list path=HEX result=E count=N data=HEX    (lines "d|l|f SIZE NAME", l: a link to a folder)
 *   OK_FILES io=OP path=HEX to=HEX result=E
 *   OK_FILES reveal=HEX, place=N path=HEX, preview=N and member=... precede completion
 *   OK_FILES ev=N key=CODE mods=M pressed=P | button=B pressed=P x=X y=Y | wheel=S x=X y=Y
 *   OK_FILES frame=F events=N entries=C selected=S focus=F digest=0x...
 *   OK_FILES exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "../media.h"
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

/* What wledit takes on its command line. */
#define EDITOR_PATH_MAX 500

struct app
{
    gui_chrome chrome;
    int drawn_focus;
    files_app files;
    gui_file_job job, thumbnail;
    files_thumb thumb;
    int ticking, media_watch;
    uint64_t arrival;
    gui_file_watch watch;
    int delay, rescan;
    gui_window* window;
    const char *editor, *viewer, *music, *font_dir;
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
    return !strcmp(path, FILES_TRASH) ? files_trash_list(out, count) : files_list(context, path, out, count);
}

static int real_mkdir(void* context, const char* path)
{
    (void)context;
    return gui_make_directory(path);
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
    int picture = result == FILES_PICTURE;
    int music = result == FILES_MUSIC;
    if (!picture && !music && strlen(path) >= EDITOR_PATH_MAX)
    {
        report_pair("open", path, NULL, ENAMETOOLONG);
        return ENAMETOOLONG;
    }
    int text = 0, logs = 0;
    if (!picture && !music && !strcmp(app->editor, "/bin/wledit"))
    {
        gui_seat_options("defaults", &text, &logs);
    }
    int log_reader = !picture && !music && gui_use_logs(path, text, logs);
    char* program = music ? "wlmusic" : picture ? "wlviewer" : log_reader ? "wllogs" : "wledit";
    const char* executable = music ? app->music : picture ? app->viewer : log_reader ? "/bin/wllogs" : app->editor;
    int error = 0;
    pid_t child = fork();
    if (child < 0)
    {
        error = errno;
    }
    else if (child == 0)
    {
        char* args[7] = {program};
        int n = 1;
        if (app->font_dir)
        {
            args[n++] = "--font-dir";
            args[n++] = (char*)app->font_dir;
        }
        if (log_reader)
        {
            args[n++] = "--source";
            args[n++] = "3";
        }
        args[n] = (char*)path;
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        execv(executable, args);
        _exit(127);
    }
    report_pair(music ? "play" : picture ? "view" : log_reader ? "logs" : "open", path, NULL, error);
    return error ? error : log_reader ? FILES_LOGS : result;
}

static int media_interval(const struct app* app)
{
    return app->media_watch ? 500 : 0;
}

static void after_event(struct app* app)
{
    int ticking = app->files.pending && app->files.request.operation != FILES_LIST;
    if (ticking != app->ticking)
    {
        app->ticking = ticking;
        gui_window_set_timer(
            app->window,
            ticking || gui_exit_pipe[0] < 0 ? 100
            : app->delay                    ? 300
                                            : media_interval(app)
        );
    }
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
        if (r->archived && gui_reporting())
        {
            gui_report("OK_FILES preview=%lu\n", (unsigned long)r->preview.count);
            for (size_t i = 0; i < r->preview.count; ++i)
            {
                const arc_entry* e = r->preview.entries + i;
                char name[2 * ARC_PATH + 1];
                gui_hex(name, e->name, strlen(e->name));
                gui_report("OK_FILES member=%d size=%lu name=%s\n", e->directory, (unsigned long)e->size, name);
            }
        }
        return;
    }
    static const char* const operations[] = {
        "list",
        "copy",
        "rename",
        "mkdir",
        "remove",
        "open",
        "move",
        "restore",
        "empty",
        "pack",
        "extract",
        "info",
        "purge"
    };
    if (r->operation != FILES_LIST)
    {
        if (gui_reporting() && r->operation != FILES_MKDIR)
        {
            char name[2 * FILES_NAME_MAX + 1];
            gui_hex(name, r->name, strlen(r->name));
            gui_report(
                "OK_FILES batch=%lu done=%lu kept=%lu gone=%lu left=%llu name=%s\n",
                (unsigned long)r->next,
                (unsigned long)r->completed,
                (unsigned long)r->kept,
                (unsigned long)r->gone,
                (unsigned long long)r->left,
                *name ? name : "-"
            );
            if (r->operation == FILES_INFO)
            {
                gui_report(
                    "OK_FILES owner=%lu mode=%u bytes=%llu\n",
                    (unsigned long)r->info.st_uid,
                    (unsigned)r->info.st_mode,
                    (unsigned long long)r->bytes
                );
            }
        }
        report_pair(
            operations[r->operation],
            r->operation == FILES_MKDIR ? r->to : r->from,
            r->operation == FILES_MKDIR ? NULL : r->to,
            r->error
        );
        return;
    }
    if (gui_reporting())
    {
        char* folder = r->resolved ? hex_of(r->cwd, strlen(r->cwd)) : NULL;
        if (folder)
        {
            gui_report("OK_FILES cwd=%s\n", folder);
            free(folder);
        }
        for (int i = 0; i < r->places.count; i++)
        {
            char* hex = hex_of(r->places.paths[i], strlen(r->places.paths[i]));
            if (hex)
            {
                gui_report("OK_FILES place=%d path=%s\n", i, hex);
                free(hex);
            }
        }
    }
    const char* path = r->cwd;
    size_t used = r->count;
    const files_entry* entries = r->entries;
    int error = r->list_error;
    gui_operation_error("OK_FILES", "list", error);
    /* Distinguish entries with the same original name in Trash. */
    const size_t row = FILES_NAME_MAX + sizeof(entries->record) + 32;
    if (used > (SIZE_MAX / 2 - 1) / row)
    {
        return;
    }
    size_t text_capacity = used * row + 1, text_used = 0;
    char* text = gui_reporting() ? malloc(text_capacity) : NULL;
    if (text)
    {
        for (size_t index = 0; index < used && !error; ++index)
        {
            text_used += (size_t)snprintf(
                text + text_used,
                text_capacity - text_used,
                "%c %llu %s%s%s\n",
                entries[index].directory ? 'd'
                : entries[index].link    ? 'l'
                                         : 'f',
                entries[index].size,
                entries[index].record,
                entries[index].record[0] ? " " : "",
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
    if (strcmp(path, FILES_TRASH))
    {
        struct gui_recent list;
        gui_recent_list("files", &list, path);
    }
#endif
    app->delay = app->rescan = 0;
    app->media_watch = files_on_media(path);
    if (strcmp(path, app->files.cwd))
    {
        app->arrival = 0;
    }
    gui_window_set_timer(app->window, gui_exit_pipe[0] < 0 ? 100 : media_interval(app));
    char bin[FILES_PATH_MAX];
    if (!strcmp(path, FILES_TRASH) && !files_trash_path(bin))
    {
        path = bin;
    }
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
            app->delay = app->ticking || gui_exit_pipe[0] < 0 ? 3 : 1;
            gui_window_set_timer(app->window, app->delay == 3 ? 100 : 300);
        }
        return;
    }
    if (gui_file_finished(&app->thumbnail, fd, events))
    {
        files_app* f = &app->files;
        if (f->cache && app->thumb.generation == f->generation)
        {
            f->cache[f->slot++ % FILES_THUMBS] = app->thumb;
            gui_window_redraw(app->window);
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
    if (app->ticking)
    {
        unsigned percent = atomic_load(&app->files.request.percent);
        if (percent != app->files.progress)
        {
            app->files.progress = percent;
            gui_report("OK_FILES ev=%u progress=%u\n", ++app->events, percent);
            gui_window_redraw(app->window);
        }
    }
    if (app->media_watch && !app->files.pending && !app->files.quit)
    {
        struct media_snapshot snapshot;
        if (media_read(&snapshot) && !media_directory(&snapshot, app->files.cwd, &app->arrival))
        {
            files_removed(&app->files);
            after_event(app);
            return;
        }
    }
    if (app->delay && !--app->delay)
    {
        if (gui_exit_pipe[0] >= 0 && !app->ticking)
        {
            gui_window_set_timer(app->window, media_interval(app));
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
    if (!focused)
    {
        gui_report("OK_FILES ev=%u blur\n", ++app->events);
        app->files.mods = 0;
        files_pointer_cancel(&app->files);
    }
    gui_window_redraw(app->window);
}

static void pointer_cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_FILES ev=%u cancel\n", ++app->events);
    files_pointer_cancel(&app->files);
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
    if (app->files.ui.drag < 0 && !app->files.dragging)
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
    if (!app->thumbnail.work.run && !app->files.pending && files_next_thumb(&app->files, &app->thumb))
    {
        gui_file_start(&app->thumbnail, (gui_io_work){.run = files_thumbnail, .data = &app->thumb});
    }
    if (app->rescan && !app->files.pending && !app->files.quit && !app->files.conflict && !app->files.purge.count
        && !app->files.preview->visible)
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
    app.music = "/bin/wlmusic";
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
        else if (!strcmp(argv[index], "--music") && index + 1 < argc)
        {
            app.music = argv[++index];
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
                "[--music PATH] "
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
        .execute = files_execute,
        .places = files_get_places,
        .mkdir = real_mkdir,
        .resolve = files_resolve,
        .probe = files_probe,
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
    app.thumbnail.window = app.window;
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
    if (selection && *selection && strlen(selection) < FILES_NAME_MAX && gui_reporting())
    {
        char hex[2 * FILES_NAME_MAX + 1];
        gui_hex(hex, selection, strlen(selection));
        gui_report("OK_FILES reveal=%s\n", hex);
    }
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
    gui_file_stop(&app.thumbnail);
    gui_window_close(app.window);
    files_free(&app.files);
    free(resolved);
    gui_chrome_close(&app.chrome);
    gui_report("OK_FILES exit=%d\n", status);
    return status;
}
