/* Check the displayed rows against the files that commands would use. */
#define main files_main
#define gui_window_set_timer set_timer
#define gui_window_watch watch_fd
#define gui_window_unwatch unwatch_fd
#define gui_window_quit quit_window
#define gui_window_redraw redraw_window
#define gui_window_open open_window
#define gui_window_clipboard clipboard
#define gui_window_close close_window
#define gui_window_run run_window
#include "../../apps/gui/files/main.c"
#undef main
#include <assert.h>

static int refuse_row, exits, interval;

void set_timer(gui_window* window, int ms)
{
    interval = ms;
}

int watch_fd(gui_window* window, int fd, short events)
{
    return 0;
}

void unwatch_fd(gui_window* window, int fd)
{
}

void quit_window(gui_window* window, int status)
{
    ++exits;
}

void redraw_window(gui_window* window)
{
}

gui_window* open_window(const char* name, const char* id, int w, int h, const gui_window_handlers* handlers, void* user)
{
    return user;
}

void close_window(gui_window* window)
{
}

gui_clipboard clipboard(gui_window* window)
{
    return (gui_clipboard){0};
}

static int full_disk(void* context, const char* from, const char* to)
{
    return ENOSPC;
}

static void finish(struct app* app)
{
    struct pollfd p = {.fd = app->job.pipe[0], .events = POLLIN};
    assert(poll(&p, 1, 3000) == 1);
    ready(app, p.fd, p.revents);
}

static void changed_directory(struct app* app)
{
    struct pollfd p = {.fd = app->watch.fd, .events = POLLIN};
    assert(poll(&p, 1, 1000) == 1);
    ready(app, p.fd, p.revents);
    assert(!app->files.pending && interval == 300);
    timer(app);
    /* Even after the timer, wait for the compositor to show the window. */
    assert(!app->files.pending && !interval);
    presented(app, 1, 0);
    assert(app->files.pending);
    finish(app);
    presented(app, 2, 0);
    assert(!app->files.pending);
}

static void test_changes(struct app* app)
{
    files_app* f = &app->files;
    assert(f->count == 3);
    for (int i = 0; i < 24; ++i)
    {
        char path[32];
        snprintf(path, sizeof(path), "rows/x%02d", i);
        assert(!mkdir(path, 0700));
    }
    changed_directory(app);
    assert(f->count == 27 && !strcmp(f->entries[f->list->selected].name, "a"));
    f->list->top = 5;
    gui_set_text(f->name_entry, "draft");
    f->name_entry->caret = 2;
    assert(!rename("rows/x00", "rows/z") && !truncate("rows/a", 90));
    changed_directory(app);
    assert(f->entries[f->list->selected].size == 90 && !strcmp(f->entries[f->list->top].name, "x05"));
    assert(!strcmp(f->name_entry->text, "draft") && f->name_entry->caret == 2);
    assert(!rmdir("rows/z"));
    for (int i = 1; i < 24; ++i)
    {
        char path[32];
        snprintf(path, sizeof(path), "rows/x%02d", i);
        assert(!rmdir(path));
    }
    changed_directory(app);
    assert(f->count == 3 && !f->list->top);
    /* Loss can hide the last change, even with no ordinary record left. */
    gui_watch_stop(&app->watch, app->window);
    assert(!truncate("rows/a", 7));
    int queue[2];
    assert(!pipe2(queue, O_NONBLOCK));
    app->watch.fd = queue[0];
    struct inotify_event overflow = {.wd = -1, .mask = IN_Q_OVERFLOW};
    assert(write(queue[1], &overflow, sizeof(overflow)) == sizeof(overflow));
    changed_directory(app);
    close(queue[1]);
    assert(f->entries[f->list->selected].size == 7);
    assert(!rename("rows", "moved"));
    changed_directory(app);
    assert(!f->count && strstr(f->message, "Cannot list") && app->watch.fd < 0);
    assert(!rename("moved", "rows"));
    files_chdir(f, f->cwd);
    finish(app);
    assert(app->watch.fd >= 0 && f->count == 3);
}

int run_window(gui_window* window)
{
    struct app* app = (void*)window;
    finish(app);
#ifdef OK_GUI_NATIVE
    struct gui_recent recent;
    assert(gui_recent_list("files", &recent, NULL) > 0 && strstr(recent.path[0], "/rows"));
#endif
    test_changes(app);
    app->files.io.copy = full_disk;
    gui_set_text(app->files.name_entry, "copy");
    gui_key key;
    gui_key_translate(63, 0, 1, &key);
    files_key(&app->files, &key);
    assert(files_writing(&app->files));
    raise(SIGTERM);
    ready(app, gui_exit_pipe[0], POLLIN);
    assert(app->files.quit_after_write && !exits);
    finish(app);
    assert(!app->files.pending && app->files.write_error == ENOSPC && !exits);
    raise(SIGINT);
    ready(app, gui_exit_pipe[0], POLLIN);
    assert(!exits);
    return 0;
}

int __real_gui_list_add(gui_widget* widget, const char* text);

int __wrap_gui_list_add(gui_widget* widget, const char* text)
{
    if (refuse_row && !--refuse_row)
    {
        return -1;
    }
    return __real_gui_list_add(widget, text);
}

static int kind(const char* bytes, size_t length)
{
    assert(!gui_durable_create("probed.txt", bytes, length));
    int result = probe_file("probed.txt");
    assert(!unlink("probed.txt"));
    return result;
}

/* Open goes by the content, whatever the name says. */
static void test_probe(void)
{
    static char text[(10 << 20) + 1];
    memset(text, 'x', sizeof(text));
    assert(!kind("", 0) && !kind("a\tb\r\n", 5) && !kind("P3 notes", 8));
    assert(kind("P3 1 1 1 0 0 0", 14) == FILES_PICTURE && kind("GIF89a", 6) == FILES_PICTURE);
    assert(kind("a\0b", 3) == ENOTSUP && kind("\xc0\x80", 2) == ENOTSUP && kind("\xe4\xb8", 2) == ENOTSUP);
    /* A character split by the 4 KiB reads. */
    memcpy(text + 4095, "\xe4\xb8\xad", 3);
    assert(!kind(text, 10 << 20) && kind(text, sizeof(text)) == EFBIG);
    text[4096] = 'x';
    assert(kind(text, 8192) == ENOTSUP);
    assert(probe_file(".") == ENOTSUP && probe_file("missing") == ENOENT);
    /* A link opens what it names, as in the editor. */
    assert(!gui_durable_create("named.txt", "text\n", 5) && !symlink("named.txt", "link.txt"));
    assert(!probe_file("link.txt") && !unlink("named.txt") && probe_file("link.txt") == ENOENT && !unlink("link.txt"));
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    test_probe();
#ifdef OK_GUI_NATIVE
    char cwd[512];
    assert(getcwd(cwd, sizeof(cwd)) && !setenv("XDG_RUNTIME_DIR", cwd, 1));
#endif
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 15);
    static files_app app;
    files_io io = {.list = real_list, .copy = real_copy, .rename = real_rename};
    assert(fonts && !files_init(&app, fonts, NULL, &io, 560, 432));
    assert(!mkdir("rows", 0700));
    assert(!gui_durable_create("rows/a", "a", 1));
    assert(!gui_durable_create("rows/b", "b", 1));
    assert(real_copy(NULL, "rows/a", "rows/b") == EEXIST);
    assert(real_rename(NULL, "rows/a", "rows/b") == EEXIST);
    for (int row = 1; row <= 2; ++row)
    {
        refuse_row = row;
        files_chdir(&app, "rows");
        assert(!app.count && !app.entries && !app.list->item_count && strstr(app.message, "errno"));
        gui_set_text(app.name_entry, "wrong");
        gui_key key;
        gui_key_translate(63, 0, 1, &key);
        files_key(&app, &key);
        assert(access("rows/wrong", F_OK) && errno == ENOENT);
    }
    refuse_row = 0;
    files_chdir(&app, "rows");
    assert(app.count == 2 && app.list->item_count == 2);
    refuse_row = 2;
    gui_set_text(app.name_entry, "new");
    gui_key key;
    gui_key_translate(63, 0, 1, &key);
    files_key(&app, &key);
    assert(!app.count && strstr(app.message, "Refresh failed") && strstr(app.message, "Copied"));
    char* args[] = {"wlfiles", "--font-dir", argv[1], "rows", NULL};
    assert(files_main(4, args) == 1);
    assert(!unlink("rows/new") && !unlink("rows/a") && !unlink("rows/b") && !rmdir("rows"));
    files_free(&app);
    gui_fontset_close(fonts);
    return 0;
}
