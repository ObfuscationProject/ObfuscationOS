/*
 * wledit: the desktop text editor (WT3.3), a Wayland client on okgui.
 *
 *   wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH|--guide[=ID]
 *
 * Opens PATH (a missing file is a new document), edits UTF-8 text and saves
 * durably: the document goes to a new temporary file in the same directory,
 * which is written, fsync'ed and closed, published at the resolved destination, and then the
 * directory is fsync'ed; success is reported only after all of that. Keys:
 * Ctrl+N new, Ctrl+Shift+S save as, Ctrl+S save, Ctrl+O the path field (Enter opens), Ctrl+Q quit (twice with
 * unsaved changes), F10 the File menu, Tab moves the focus. The mouse and
 * Shift with the arrows, Home, End and the page keys select; Ctrl+A, C, X, V
 * use the clipboard; Ctrl+Z undoes, Ctrl+Y or Ctrl+Shift+Z does it again.
 *
 * Markers (scripts/test_desktop_apps.py; the hosted reference renderer
 * tests/desktop/reference.c replays the events and file results):
 *   OK_EDIT async     file results take effect at OK_EDIT ev=N complete
 *   OK_EDIT ready window=WxH font=PX path=HEX language=0|1 title=HEX (1: Chinese)
 *   OK_EDIT io=load path=HEX result=E bytes=N fnv=0x... data=HEX|-
 *   OK_EDIT io=save path=HEX result=E bytes=N fnv=0x...
 *   OK_EDIT ev=N key=CODE mods=M pressed=P | button=B pressed=P x=X y=Y | wheel=S x=X y=Y
 *   OK_EDIT ev=N cancel | blur (menu dismissed) | close | tick (syntax)
 *   OK_EDIT ev=N motion x=X y=Y (while selecting) | paste=HEX|- bytes=B fnv=0x... | paste-error=E
 *   OK_EDIT ev=N text preedit=HEX|- caret=B,E commit=HEX|- delete=B,A (an input method)
 *   OK_EDIT copy bytes=B fnv=0x... result=E
 *   OK_EDIT frame=F events=N bytes=L fnv=0x... dirty=D focus=F digest=0x...
 *   OK_EDIT exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "editor.h"
#include "filejob.h"
#include "filewatch.h"
#include "gui.h"
#include "recent.h"
#include "shortcuts.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DATA_REPORT_LIMIT 8192u

struct app
{
    editor ed;
    gui_file_job job;
    gui_file_watch watch;
    char watched[512];
    unsigned changes;
    gui_chrome chrome;
    int drawn_focus;
    unsigned drawn_warning;
    gui_window* window;
    unsigned events, drawn_events;
    size_t drawn_length;
    uint32_t drawn_fnv;
    int drawn_dirty, highlighting;
};

/* User paths and byte offsets only. Never store document contents. */
static void positions(editor* ed, int save)
{
    const char* home = getenv("HOME");
    char name[640];
    if (!home || *home != '/' || snprintf(name, sizeof(name), "%s/.wledit-recent", home) >= (int)sizeof(name))
    {
        return;
    }
    gui_document* file = NULL;
    size_t size = 0;
    char* data = NULL;
    int error = gui_document_open_private(&file, name, 4096, &data, &size);
    if (save && (!error || error == ENOENT))
    {
        editor_remember(ed);
        char out[4096];
        size_t used = 0;
        for (int i = 0; i < EDITOR_RECENT; ++i)
        {
            const editor_position* pos = &ed->recent[i];
            if (pos->path[0] && !strpbrk(pos->path, "\r\n\t"))
            {
                used +=
                    (size_t)snprintf(out + used, sizeof(out) - used, "%lu\t%s\n", (unsigned long)pos->caret, pos->path);
            }
        }
        if (used)
        {
            gui_operation_error("OK_EDIT", "recent", gui_document_save(file, name, out, used));
        }
    }
    else if (!save && !error)
    {
        size_t at = 0;
        for (int i = 0; i < EDITOR_RECENT && at < size; ++i)
        {
            size_t caret = 0;
            while (at < size && data[at] >= '0' && data[at] <= '9' && caret <= EDITOR_MAX_DOCUMENT)
            {
                caret = caret * 10 + (size_t)(data[at++] - '0');
            }
            if (at >= size || data[at++] != '\t' || caret > EDITOR_MAX_DOCUMENT)
            {
                break;
            }
            const char* newline = memchr(data + at, '\n', size - at);
            if (!newline)
            {
                break;
            }
            size_t length = (size_t)(newline - data) - at;
            if (!length || length >= sizeof(ed->recent[i].path) || memchr(data + at, 0, length))
            {
                break;
            }
            memcpy(ed->recent[i].path, data + at, length);
            ed->recent[i].path[length] = 0;
            ed->recent[i].caret = caret;
            at += length + 1;
        }
    }
    free(data);
    gui_document_close(file);
}

static int fail(const char* step)
{
    gui_message("OK_EDIT fail=%s errno=%d\n", step, errno);
    return 1;
}

static void report_path(char* out, const char* path)
{
    if (gui_reporting())
    {
        gui_hex(out, path, strlen(path));
    }
}

#ifdef OK_GUI_NATIVE
static void guide_shortcuts(int zh, char** data, size_t* length)
{
    gui_shortcuts keys;
    gui_shortcuts_load(&keys);
    size_t room = GUI_SC_COUNT * 128;
    char* full = *length < EDITOR_MAX_DOCUMENT - room ? realloc(*data, *length + room + 1) : NULL;
    if (full)
    {
        *data = full;
        for (int i = 0; i < GUI_SC_COUNT; ++i)
        {
            full[(*length)++] = '\n';
            gui_shortcut_line(&keys, i, zh, full + *length, 127);
            *length += strlen(full + *length);
        }
    }
}
#endif

static int real_load(void* context, const char* path, char** data, size_t* length)
{
    editor* ed = context;
    int result = gui_document_open(&ed->request.target, path, EDITOR_MAX_DOCUMENT, data, length);
#ifdef OK_GUI_NATIVE
    if (!result && *length && editor_is_guide(path))
    {
        guide_shortcuts(strstr(path, "-zh.") != NULL, data, length);
    }
#endif
    return result;
}

static int real_save(void* context, const char* path, const char* data, size_t length)
{
    editor* ed = context;
    editor_request* request = &ed->request;
    if (!request->save_as)
    {
        return gui_document_save(ed->target, path, data, length);
    }
    if (!request->confirmed)
    {
        int error = gui_document_prepare(&request->target, path);
        if (error != ENOENT)
        {
            return error ? error : EEXIST;
        }
    }
    return gui_document_save(request->target, path, data, length);
}

static void report_file(const editor_request* request)
{
    char path_hex[2 * 512 + 1];
    report_path(path_hex, request->path);
    int error = request->error;
    size_t used = request->length;
    const char* buffer = request->data;
    if (request->save)
    {
        if (!(request->save_as && !request->confirmed && error == EEXIST))
        {
            gui_operation_error("OK_EDIT", "save", error);
        }
        gui_report(
            "OK_EDIT io=save path=%s result=%d bytes=%lu fnv=0x%08x\n",
            path_hex,
            error,
            (unsigned long)used,
            gui_fnv1a(buffer, used)
        );
        return;
    }
    if (error)
    {
        gui_operation_error("OK_EDIT", "load", error);
        gui_report("OK_EDIT io=load path=%s result=%d bytes=0 fnv=0x%08x data=-\n", path_hex, error, gui_fnv1a("", 0));
        return;
    }
    if (gui_reporting())
    {
        /* Replay feeds the original bytes to the same decoder. */
        char* raw = NULL;
        if (!gui_encode_document(buffer, used, EDITOR_MAX_DOCUMENT, request->encoding, &raw, &used) && raw)
        {
            buffer = raw;
        }
        if (used <= DATA_REPORT_LIMIT)
        {
            char* hex = malloc(2 * used + 1);
            if (hex)
            {
                gui_hex(hex, buffer, used);
                gui_report(
                    "OK_EDIT io=load path=%s result=0 bytes=%lu fnv=0x%08x data=%s\n",
                    path_hex,
                    (unsigned long)used,
                    gui_fnv1a(buffer, used),
                    hex
                );
                free(hex);
            }
        }
        else
        {
            gui_report(
                "OK_EDIT io=load path=%s result=0 bytes=%lu fnv=0x%08x data=-\n",
                path_hex,
                (unsigned long)used,
                gui_fnv1a(buffer, used)
            );
        }
        free(raw);
    }
}

static void check_disk(struct app* app)
{
    editor* ed = &app->ed;
    if (ed->quit || ed->pending || ed->queued.save || ed->first_input || ed->ui.paste_target >= 0 || ed->ui.reserved)
    {
        return;
    }
    int changed_path = strcmp(app->watched, ed->path);
    if (changed_path || (app->changes & (GUI_WATCH_LOST | IN_Q_OVERFLOW)))
    {
        strcpy(app->watched, ed->path);
        app->changes = changed_path ? 0 : IN_ATTRIB;
        if (!ed->target)
        {
            gui_watch_stop(&app->watch, app->window);
        }
        else
        {
            char* resolved = realpath(ed->path, NULL);
            gui_watch_start(&app->watch, app->window, resolved ? resolved : ed->path, 0, GUI_WATCH_ENTRIES);
            free(resolved);
            /* Cover changes between opening the document and subscribing. */
            if (app->watch.fd >= 0)
            {
                app->changes |= IN_ATTRIB;
            }
        }
    }
    unsigned changes = app->changes;
    app->changes = 0;
    /* Check even our own in-place writes. A second writer may share the
     * same size and timestamp on filesystems with coarse timestamps. */
    if (changes && ed->target && ((changes & IN_MODIFY) || gui_document_changed(ed->target, ed->path)))
    {
        gui_report("OK_EDIT ev=%u refresh\n", ++app->events);
        editor_disk_changed(ed);
    }
}

static void schedule_syntax(struct app* app)
{
    const editor* ed = &app->ed;
    int pending = ed->code.tags && ed->code.next < ed->length;
    if (app->highlighting != pending)
    {
        app->highlighting = pending;
        /* Keep the signal fallback when no wake pipe is available. */
        gui_window_set_timer(app->window, pending ? 4 : gui_exit_pipe[0] < 0 ? 100 : 0);
    }
}

static void after_event(struct app* app)
{
    schedule_syntax(app);
    check_disk(app);
    if (app->ed.quit)
    {
        gui_window_quit(app->window, app->ed.write_error != 0);
    }
    else if (app->ed.ui.dirty)
    {
        gui_window_redraw(app->window);
    }
    else
    {
        gui_report("OK_EDIT unchanged=%u drawn=%u\n", app->events, app->drawn_events);
    }
}

static void report_completion(void* user)
{
    struct app* app = user;
#ifdef OK_GUI_NATIVE
    const editor_request* request = &app->ed.request;
    if (!request->error && !editor_is_guide(request->path))
    {
        struct gui_recent list;
        gui_recent_list("editor", &list, request->path);
    }
#endif
    report_file(&app->ed.request);
    gui_report("OK_EDIT ev=%u complete\n", ++app->events);
}

static void ready(void* user, int fd, short events)
{
    struct app* app = user;
    if (gui_file_exit_requested(fd))
    {
        gui_report("OK_EDIT ev=%u close\n", ++app->events);
        editor_logout(&app->ed);
        after_event(app);
        return;
    }
    if (fd >= 0 && fd == app->watch.fd)
    {
        app->changes |= gui_watch_read(&app->watch, events);
        if (app->changes)
        {
            after_event(app);
        }
        return;
    }
    if (gui_file_finished(&app->job, fd, events))
    {
        gui_io_complete(app->ed.io.queue, app->job.work);
        after_event(app);
    }
}

static void timer(void* user)
{
    struct app* app = user;
    ready(user, -1, 0);
    if (app->highlighting && !app->ed.quit)
    {
        gui_report("OK_EDIT ev=%u tick\n", ++app->events);
        if (editor_syntax_step(&app->ed))
        {
            gui_window_redraw(app->window);
        }
        else
        {
            gui_report("OK_EDIT unchanged=%u drawn=%u\n", app->events, app->drawn_events);
        }
        schedule_syntax(app);
    }
}

static void key(void* user, const gui_key* key_event)
{
    struct app* app = user;
    gui_report(
        "OK_EDIT ev=%u key=%u mods=%u pressed=%d\n",
        ++app->events,
        key_event->code,
        key_event->mods,
        key_event->pressed
    );
    gui_damage damage = {0};
    editor_key_damage(&app->ed, key_event, &damage);
    schedule_syntax(app);
    check_disk(app);
    if (app->ed.quit)
    {
        gui_window_quit(app->window, app->ed.write_error != 0);
    }
    else if (damage.count)
    {
        gui_window_damage(app->window, &damage);
    }
    else if (!app->ed.ui.dirty)
    {
        after_event(app);
    }
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    if (focused == app->chrome.focused)
    {
        return;
    }
    app->chrome.focused = focused;
    if (!focused && app->ed.ui.menu_open >= 0)
    {
        gui_report("OK_EDIT ev=%u blur\n", ++app->events);
        editor_focus(&app->ed, focused);
    }
    gui_window_redraw(app->window);
}

static void pointer_cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_EDIT ev=%u cancel\n", ++app->events);
    gui_ui_pointer_cancel(&app->ed.ui);
    after_event(app);
}

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    gui_report("OK_EDIT ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, button, pressed, x, y);
    if (button == 0x110u && pressed && gui_chrome_hit(app->ed.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    editor_pointer_button(&app->ed, x, y, button, pressed);
    after_event(app);
}

static void pointer_motion(void* user, int x, int y)
{
    struct app* app = user;
    if (app->ed.ui.drag < 0)
    {
        return; /* nothing follows the bare pointer */
    }
    gui_report("OK_EDIT ev=%u motion x=%d y=%d\n", ++app->events, x, y);
    editor_pointer_motion(&app->ed, x, y);
    after_event(app);
}

static int copy_text(void* context, const char* text, size_t length)
{
    struct app* app = context;
    int result = gui_window_copy(app->window, text, length);
    int error = result ? errno : 0;
    gui_operation_error("OK_EDIT", "copy", error);
    gui_report("OK_EDIT copy bytes=%lu fnv=0x%08x result=%d\n", (unsigned long)length, gui_fnv1a(text, length), error);
    return result;
}

static void ask_paste(void* context)
{
    gui_window_paste(((struct app*)context)->window);
}

static void paste(void* user, const char* text, size_t length, int error)
{
    struct app* app = user;
    if (error)
    {
        gui_operation_error("OK_EDIT", "paste", error);
        gui_report("OK_EDIT ev=%u paste-error=%d\n", ++app->events, error);
        editor_paste_failed(&app->ed, error);
    }
    else
    {
        char* hex = gui_reporting() && length <= DATA_REPORT_LIMIT ? malloc(2 * length + 1) : NULL;
        if (hex)
        {
            gui_hex(hex, text, length);
        }
        gui_report(
            "OK_EDIT ev=%u paste=%s bytes=%lu fnv=0x%08x\n",
            ++app->events,
            hex && length ? hex : "-",
            (unsigned long)length,
            gui_fnv1a(text, length)
        );
        free(hex);
        editor_paste(&app->ed, text, length);
    }
    after_event(app);
}

static int text_state(void* user, gui_text_state* out)
{
    return editor_text_state(&((struct app*)user)->ed, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct app* app = user;
    gui_report_text("OK_EDIT", ++app->events, edit);
    editor_text_edit(&app->ed, edit);
    after_event(app);
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    gui_report("OK_EDIT ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    editor_wheel(&app->ed, x, y, steps);
    after_event(app);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    editor_draw(&app->ed, canvas);
    app->drawn_warning = editor_drawn_warning(&app->ed, canvas);
    if (!gui_reporting())
    {
        return;
    }
    app->drawn_events = app->events;
    app->drawn_length = app->ed.length;
    app->drawn_fnv = gui_fnv1a(app->ed.data, app->ed.length);
    app->drawn_dirty = app->ed.dirty;
    app->drawn_focus = app->chrome.focused;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    app->ed.quit_shown = app->drawn_warning;
    gui_report(
        "OK_EDIT frame=%u events=%u bytes=%lu fnv=0x%08x dirty=%d focus=%d digest=0x%08x\n",
        frame,
        app->drawn_events,
        (unsigned long)app->drawn_length,
        app->drawn_fnv,
        app->drawn_dirty,
        app->drawn_focus,
        digest
    );
}

static void close_request(void* user)
{
    struct app* app = user;
    gui_report("OK_EDIT ev=%u close\n", ++app->events);
    editor_request_quit(&app->ed);
    after_event(app);
}

int main(int argc, char** argv)
{
    static struct app app;
    gui_best_effort_messages();
    int width = 560, height = 400 + GUI_CONTENT_Y, size = 15;
    const char *font_dir = NULL, *path = NULL, *topic = NULL;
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
        else if (!path && (!strcmp(argv[index], "--guide") || !strncmp(argv[index], "--guide=", 8)))
        {
            path = gui_text(EDITOR_GUIDE_EN, EDITOR_GUIDE_ZH);
            topic = argv[index][7] ? argv[index] + 8 : NULL;
        }
        else if (argv[index][0] != '-' && !path)
        {
            path = argv[index];
        }
        else
        {
            fputs(
                gui_text(
                    "usage: wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH|--guide[=ID]\n",
                    "用法：wledit [--size 宽x高] [--font-size 像素] [--font-dir 目录] 路径|--guide[=ID]\n"
                ),
                stderr
            );
            return 2;
        }
    }
    if (!path || strlen(path) >= 500)
    {
        fputs(
            gui_text(
                "usage: wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH|--guide[=ID]\n",
                "用法：wledit [--size 宽x高] [--font-size 像素] [--font-dir 目录] 路径|--guide[=ID]\n"
            ),
            stderr
        );
        return 2;
    }
    int guide = editor_is_guide(path);
    const char* name = guide ? gui_display_name("help", "Help") : gui_display_name("editor", "Text Editor");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, font_dir, name, GUI_FACE_UI, size);
    if (!fonts)
    {
        return fail("fonts");
    }
    editor_io io = {.load = real_load, .save = real_save, .context = &app.ed};
    if (editor_init(&app.ed, fonts, &app.chrome, &io, width, height))
    {
        errno = ENOMEM;
        return fail("init");
    }
    gui_window_handlers handlers = {
        .widgets = &app.ed.ui,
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
    app.window = gui_window_open(
        name,
        guide ? "org.obfuscationos.help" : "org.obfuscationos.editor",
        width,
        height,
        &handlers,
        &app
    );
    if (!app.window)
    {
        return fail("window");
    }
    app.chrome.window = app.window;
    app.ed.ui.clipboard = (gui_clipboard){.copy = copy_text, .paste = ask_paste, .context = &app};
    if (gui_reporting())
    {
        char path_hex[2 * 512 + 1], title_hex[2 * 127 + 1];
        report_path(path_hex, path);
        gui_hex(title_hex, name, strlen(name) < 127 ? strlen(name) : 127);
        gui_report(
            "OK_EDIT ready window=%dx%d font=%d path=%s language=%d title=%s\n",
            width,
            height,
            size,
            path_hex,
            gui_names_locale() == GUI_LOCALE_ZH,
            title_hex
        );
    }
    positions(&app.ed, 0);
    if (gui_reporting())
    {
        for (int i = 0; i < EDITOR_RECENT && app.ed.recent[i].path[0]; ++i)
        {
            char hex[1025];
            report_path(hex, app.ed.recent[i].path);
            gui_report("OK_EDIT recent=%lu path=%s\n", (unsigned long)app.ed.recent[i].caret, hex);
        }
    }
    gui_report("OK_EDIT async\n");
    if (gui_file_watch_exit(app.window))
    {
        return fail("signals");
    }
    app.watch.fd = -1;
    app.ed.io.queue = gui_file_queue(&app.job, app.window, report_completion, &app);
    app.ed.guide_topic = topic;
    editor_open(&app.ed, path);
    schedule_syntax(&app);
    check_disk(&app);
    gui_window_redraw(app.window);
    int status = gui_window_run(app.window);
    const int ended = status && errno == ENXIO; /* the desktop, not this program */
    if (app.ed.force_quit)
    {
        _Exit(1);
    }
    app.ed.ui.clipboard = (gui_clipboard){0};
    if (app.ed.ui.paste_target >= 0)
    {
        editor_paste_failed(&app.ed, EPIPE);
    }
    if (status && !ended)
    {
        fail("dispatch");
    }
    if (editor_saving(&app.ed))
    {
        gui_file_drain(&app.job, app.ed.io.queue, "OK_EDIT");
    }
    if (app.ed.requested)
    {
        status = app.ed.write_error != 0;
    }
    gui_watch_stop(&app.watch, app.window);
    gui_file_stop(&app.job);
    gui_window_close(app.window);
    if (!app.ed.pending)
    {
        positions(&app.ed, 1);
    }
    editor_free(&app.ed);
    gui_chrome_close(&app.chrome);
    gui_report("OK_EDIT exit=%d\n", status);
    return status;
}
