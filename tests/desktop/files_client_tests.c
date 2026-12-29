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
    int result = files_probe("probed.txt");
    assert(!unlink("probed.txt"));
    return result;
}

/* Open goes by the content, whatever the name says. */
static void test_probe(void)
{
    static char text[(1 << 20) + 1];
    memset(text, 'x', sizeof(text));
    assert(!kind("", 0) && !kind("a\tb\r\n", 5) && !kind("P3 notes", 8));
    assert(kind("P3 1 1 1 0 0 0", 14) == FILES_PICTURE && kind("GIF89a", 6) == FILES_PICTURE);
    assert(kind("a\0b", 3) == ENOTSUP && kind("\xc0\x80", 2) == ENOTSUP && kind("\xe4\xb8", 2) == ENOTSUP);
    /* A character split by the 4 KiB reads. */
    memcpy(text + 4095, "\xe4\xb8\xad", 3);
    assert(!kind(text, 1 << 20) && kind(text, sizeof(text)) == EFBIG);
    text[4096] = 'x';
    assert(kind(text, 8192) == ENOTSUP);
    assert(files_probe(".") == ENOTSUP && files_probe("missing") == ENOENT);
    /* A link opens what it names, as in the editor. */
    assert(!gui_durable_create("named.txt", "text\n", 5) && !symlink("named.txt", "link.txt"));
    assert(
        !files_probe("link.txt") && !unlink("named.txt") && files_probe("link.txt") == ENOENT && !unlink("link.txt")
    );
}

static void stroke(files_app* app, unsigned code, unsigned mods)
{
    gui_key event;
    gui_key_translate(code, mods, 1, &event);
    files_key(app, &event);
    gui_key_translate(code, 0, 0, &event);
    files_key(app, &event);
}

static int row_named(files_app* f, const char* name)
{
    for (size_t i = 0; i < f->count; i++)
    {
        if (!strcmp(f->entries[i].name, name))
        {
            return (int)i;
        }
    }
    return -1;
}

static int hold(void* data, gui_io_work work)
{
    *(gui_io_work*)data = work;
    return 0;
}

static void test_daily(gui_fontset* fonts)
{
    static files_app f;
    files_io io = {.list = real_list, .execute = files_execute, .probe = files_probe, .places = files_get_places};
    char* cwd = getcwd(NULL, 0);
    char root[FILES_PATH_MAX];
    assert(cwd && !files_join(root, sizeof(root), cwd, "daily"));
    assert(!mkdir(root, 0700) && !chdir(root) && !setenv("HOME", root, 1));
    assert(!mkdir("Pictures", 0700) && !mkdir("dest", 0700));
    assert(!gui_durable_create(".hidden", "x", 1));
    assert(!gui_durable_create("a", "ab", 2) && !gui_durable_create("b", "longer", 6));
    const char* picture = "P3 2 1 1 1 0 0 0 1 0";
    assert(!gui_durable_create("photo", picture, strlen(picture)));
    assert(!files_init(&f, fonts, NULL, &io, 560, 420 + GUI_CONTENT_Y));
    files_reveal(&f, root, "a");
    assert(f.count == 5 && f.places.count >= 4 && !strcmp(f.sidebar->items[3], "Pictures"));
    gui_io_work work = {0};
    f.io.queue = (gui_io_queue){.submit = hold, .context = &work};
    gui_set_text(f.name_entry, "stop");
    stroke(&f, 63, 0);
    assert(f.pending && f.cancel_button->visible);
    stroke(&f, 1, 0);
    assert(atomic_load(&f.request.cancel));
    f.io.queue = (gui_io_queue){0};
    work.run(work.data);
    work.done(work.data, 0);
    assert(!f.pending && !f.write_error && strstr(f.message, "Cancelled") && access("stop", F_OK));
    files_reveal(&f, root, "a");
    stroke(&f, 35, GUI_MOD_CTRL);
    assert(f.count == 6 && row_named(&f, ".hidden") >= 0);
    stroke(&f, 35, GUI_MOD_CTRL);
    stroke(&f, 31, GUI_MOD_CTRL);
    assert(row_named(&f, "b") < row_named(&f, "a"));
    stroke(&f, 31, GUI_MOD_CTRL);
    stroke(&f, 31, GUI_MOD_CTRL);
    stroke(&f, 108, GUI_MOD_SHIFT);
    assert(f.entries[row_named(&f, "a")].selected && f.entries[row_named(&f, "b")].selected);
    files_refresh(&f);
    assert(f.entries[row_named(&f, "a")].selected);
    stroke(&f, 46, GUI_MOD_CTRL);
    assert(f.clip_count == 2);
    char dest[FILES_PATH_MAX];
    assert(!files_join(dest, sizeof(dest), root, "dest"));
    files_chdir(&f, dest);
    stroke(&f, 47, GUI_MOD_CTRL);
    assert(f.count == 2 && !access("dest/a", F_OK) && !access("dest/b", F_OK));
    stroke(&f, 47, GUI_MOD_CTRL);
    assert(f.conflict);
    stroke(&f, 30, 0);
    stroke(&f, 37, 0);
    assert(!f.conflict && f.count == 4 && !access("dest/b (2)", F_OK));
    stroke(&f, 47, GUI_MOD_CTRL);
    stroke(&f, 30, 0);
    stroke(&f, 31, 0);
    assert(f.count == 4 && strstr(f.message, "2 skipped"));
    files_reveal(&f, root, "photo");
    stroke(&f, 45, GUI_MOD_CTRL);
    files_chdir(&f, dest);
    stroke(&f, 47, GUI_MOD_CTRL);
    assert(!f.clip_count && !access("dest/photo", F_OK));
    stroke(&f, 44, GUI_MOD_CTRL);
    assert(!access("photo", F_OK));
    files_reveal(&f, root, "a");
    gui_set_text(f.name_entry, "b");
    stroke(&f, 63, 0);
    assert(f.conflict);
    stroke(&f, 19, 0);
    struct stat st;
    assert(!stat("b", &st) && st.st_size == 2 && !f.conflict);
    files_reveal(&f, root, "a");
    gui_set_text(f.name_entry, "renamed");
    stroke(&f, 60, 0);
    assert(!access("renamed", F_OK));
    stroke(&f, 44, GUI_MOD_CTRL);
    assert(!access("a", F_OK) && access("renamed", F_OK));
    files_reveal(&f, root, "photo");
    int x = f.list->x + 8, first = f.list->y + 6, step = gui_row_height(&f.ui);
    int py = first + row_named(&f, "photo") * step, dy = first + row_named(&f, "dest") * step;
    files_pointer_button(&f, x, py, 0x110, 1);
    files_pointer_motion(&f, x, dy);
    files_pointer_cancel(&f);
    files_pointer_button(&f, x, dy, 0x110, 0);
    assert(!access("photo", F_OK));
    files_pointer_button(&f, x, py, 0x110, 1);
    files_pointer_motion(&f, x, dy);
    files_pointer_button(&f, x, dy, 0x110, 0);
    assert(!access("dest/photo", F_OK) && access("photo", F_OK));
    stroke(&f, 44, GUI_MOD_CTRL);
    assert(!access("photo", F_OK));
    files_reveal(&f, root, "a");
    gui_key control;
    gui_key_translate(29, GUI_MOD_CTRL, 1, &control);
    files_key(&f, &control);
    int by = first + row_named(&f, "b") * step;
    files_pointer_button(&f, x, by, 0x110, 1);
    files_pointer_button(&f, x, by, 0x110, 0);
    gui_key_translate(29, 0, 0, &control);
    files_key(&f, &control);
    assert(f.entries[row_named(&f, "a")].selected && f.entries[row_named(&f, "b")].selected);
    stroke(&f, 111, 0);
    stroke(&f, 111, 0);
    assert(access("a", F_OK) && access("b", F_OK));
    stroke(&f, 44, GUI_MOD_CTRL);
    assert(!access("a", F_OK) && !access("b", F_OK));
    files_reveal(&f, root, "a");
    stroke(&f, 111, 0);
    stroke(&f, 111, 0);
    stroke(&f, 20, GUI_MOD_CTRL);
    assert(f.count == 1 && !strcmp(f.entries[0].name, "a"));
    stroke(&f, 111, 0);
    assert(f.empty_question);
    stroke(&f, 1, 0);
    assert(!f.empty_question && f.count == 1);
    stroke(&f, 28, 0);
    assert(!access("a", F_OK) && !f.count && !f.histories);
    files_reveal(&f, root, "b");
    stroke(&f, 111, 0);
    stroke(&f, 111, 0);
    stroke(&f, 20, GUI_MOD_CTRL);
    stroke(&f, 111, 0);
    stroke(&f, 111, 0);
    assert(!f.count && access("b", F_OK));
    files_reveal(&f, root, "dest");
    stroke(&f, 23, GUI_MOD_CTRL);
    assert(strstr(f.message, "Owner ") && strstr(f.message, "Permissions ") && strstr(f.message, "16 bytes"));
    gui_set_text(f.name_entry, "saved.tar.gz");
    stroke(&f, 66, 0);
    assert(!access("saved.tar.gz", F_OK));
    stroke(&f, 28, 0);
    assert(f.preview->visible && f.preview->item_count == 5);
    gui_set_text(f.name_entry, "unpacked");
    stroke(&f, 67, 0);
    assert(!f.preview->visible && !access("unpacked/dest/b", F_OK));
    stroke(&f, 3, GUI_MOD_CTRL);
    assert(f.icons);
    files_thumb t;
    int found = 0;
    while (files_next_thumb(&f, &t))
    {
        files_thumbnail(&t);
        if (strstr(t.path, "/photo"))
        {
            assert(t.width == 48 && t.height == 24);
            found = 1;
        }
        f.cache[f.slot++ % FILES_THUMBS] = t;
        assert(f.slot <= FILES_THUMBS);
    }
    assert(found);
    gui_canvas canvas;
    uint32_t* pixels = calloc(f.width * f.height, sizeof(uint32_t));
    assert(pixels);
    gui_canvas_init(&canvas, pixels, f.width, f.height, f.width);
    files_draw(&f, &canvas);
    unsigned icons = gui_canvas_digest(&canvas);
    stroke(&f, 2, GUI_MOD_CTRL);
    files_draw(&f, &canvas);
    assert(!f.icons && icons != gui_canvas_digest(&canvas));
    free(pixels);
    files_free(&f);
    assert(!chdir(cwd));
    free(cwd);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    test_probe();
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 15);
    static files_app app;
    files_io io = {.list = real_list, .execute = files_execute};
    assert(fonts && !files_init(&app, fonts, NULL, &io, 560, 432));
    assert(!mkdir("rows", 0700));
    assert(!gui_durable_create("rows/a", "a", 1));
    assert(!gui_durable_create("rows/b", "b", 1));
    assert(files_transfer(&(file_task){0}, &(file_path){.path = "rows/a"}, "rows/b", 0) == EEXIST);
    assert(gui_move_file("rows/a", "rows/b") == EEXIST);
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
    test_daily(fonts);
    gui_fontset_close(fonts);
    return 0;
}
