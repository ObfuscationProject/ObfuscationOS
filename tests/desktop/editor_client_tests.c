/* The compositor need not deliver Enter's release after a focus change. */
#define main editor_main
#define gui_reporting trace_on
#define gui_window_watch watch_completion
#define gui_window_set_timer set_timer
#define gui_window_unwatch unwatch_completion
#define gui_window_damage queue_damage
#define gui_window_redraw queue_redraw
#define gui_window_copy refuse_copy
#define gui_window_quit quit_window
#define gui_window_open test_open
#define gui_window_run test_run
#define gui_window_close test_close
#include "../../apps/gui/editor/main.c"
#undef main
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <assert.h>

static int exits, draws, no_snapshot, deny_handler, interval, tracing;

int trace_on(void)
{
    return tracing;
}

void set_timer(gui_window* window, int ms)
{
    interval = ms;
}

int __real_sigaction(int sig, const struct sigaction* action, struct sigaction* old);

int __wrap_sigaction(int sig, const struct sigaction* action, struct sigaction* old)
{
    if (deny_handler == sig)
    {
        errno = EINVAL;
        return -1;
    }
    return __real_sigaction(sig, action, old);
}

void* __real_malloc(size_t size);

void* __wrap_malloc(size_t size)
{
    if (no_snapshot && size == 10)
    {
        no_snapshot = 0;
        return NULL;
    }
    return __real_malloc(size);
}

void queue_damage(gui_window* window, const gui_damage* damage)
{
    ++draws;
}

int refuse_copy(gui_window* window, const char* text, size_t length)
{
    assert(length == 1 && text[0] == 'a');
    errno = EIO;
    return -1;
}

void queue_redraw(gui_window* window)
{
    ++draws;
}

void quit_window(gui_window* window, int status)
{
    assert(!status);
    ++exits;
}

static int watched = -1, gate[2], refuse_watch, signal_fd = -1;

int watch_completion(gui_window* window, int fd, short events)
{
    assert(events == POLLIN);
    if (refuse_watch)
    {
        errno = ENOSPC;
        return -1;
    }
    if (window && ((struct app*)window)->watch.fd == fd)
    {
        return 0;
    }
    if (watched >= 0)
    {
        assert(signal_fd == -1);
        signal_fd = watched;
    }
    watched = fd;
    return 0;
}

void unwatch_completion(gui_window* window, int fd)
{
    if (window && ((struct app*)window)->watch.fd == fd)
    {
        return;
    }
    if (signal_fd == fd)
    {
        signal_fd = -1;
        return;
    }
    assert(watched == fd);
    watched = -1;
}

static void* signal_worker(void* arg)
{
    raise(SIGTERM);
    return NULL;
}

static void test_signal_fallback(void)
{
    refuse_watch = 1;
    deny_handler = SIGHUP;
    assert(gui_file_watch_exit(NULL) && errno == EINVAL);
    deny_handler = 0;
    assert(!gui_file_watch_exit(NULL) && interval == 100 && gui_exit_pipe[0] == -1);
    assert(!gui_file_exit_requested(-1));
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, signal_worker, NULL));
    alarm(5);
    while (!gui_file_exit_requested(-1))
    {
        sched_yield();
    }
    alarm(0);
    assert(!pthread_join(worker, NULL) && !gui_file_exit_requested(-1));
    raise(SIGINT);
    assert(gui_file_exit_requested(-1) && !gui_file_exit_requested(-1));
    refuse_watch = 0;
}

static int slow_load(void* context, const char* path, char** data, size_t* length)
{
    char byte;
    assert(read(gate[0], &byte, 1) == 1);
    *data = strdup("original");
    assert(*data);
    *length = 8;
    return 0;
}

static int slow_save(void* context, const char* path, const char* data, size_t length)
{
    char byte;
    assert(read(gate[0], &byte, 1) == 1);
    assert(length == 9 && !memcmp(data, "aoriginal", length));
    return 0;
}

static void finish(struct app* app)
{
    struct pollfd p = {.fd = watched, .events = POLLIN};
    assert(app->ed.pending && watched >= 0 && !poll(&p, 1, 0));
    ready(app, watched, POLLIN); /* A stale wakeup must not join the worker. */
    assert(app->ed.pending);
    assert(write(gate[1], "x", 1) == 1 && poll(&p, 1, 30000) == 1);
    ready(app, watched, p.revents);
    assert(!app->ed.pending && watched == -1);
}

static void test_slow_io(gui_fontset* fonts)
{
    static struct app app;
    app.watch.fd = -1;
    editor_io io =
        {.load = slow_load, .save = slow_save, .queue = gui_file_queue(&app.job, NULL, report_completion, &app)};
    assert(!pipe(gate));
    alarm(60);
    assert(!editor_init(&app.ed, fonts, NULL, &io, 560, 432));
    refuse_watch = 1;
    assert(write(gate[1], "x", 1) == 1);
    editor_open(&app.ed, "note");
    assert(!app.ed.pending && !strcmp(app.ed.data, "original") && !app.job.work.run && watched == -1);
    refuse_watch = 0;
    editor_open(&app.ed, "note");
    finish(&app);
    gui_key down;
    gui_key_translate(30, 0, 1, &down);
    key(&app, &down);
    no_snapshot = 1;
    assert(write(gate[1], "x", 1) == 1);
    editor_save(&app.ed);
    assert(!no_snapshot && !app.ed.pending && !app.ed.dirty && !strcmp(app.ed.data, "aoriginal"));
    editor_save(&app.ed);
    no_snapshot = 1;
    editor_save(&app.ed);
    assert(!no_snapshot && app.ed.pending);
    key(&app, &down);
    assert(!strcmp(app.ed.data, "aoriginal"));
    assert(write(gate[1], "xx", 2) == 2);
    struct pollfd p = {.fd = watched, .events = POLLIN};
    assert(poll(&p, 1, 30000) == 1);
    ready(&app, watched, p.revents);
    assert(!app.ed.pending && app.ed.dirty && watched == -1 && !strcmp(app.ed.data, "aaoriginal"));
    editor_undo(&app.ed);
    assert(!app.ed.dirty);
    editor_save(&app.ed);
    key(&app, &down);
    finish(&app);
    assert(app.ed.dirty && !strcmp(app.ed.data, "aaoriginal"));
    editor_undo(&app.ed);
    assert(!app.ed.dirty && !strcmp(app.ed.data, "aoriginal"));
    editor_open(&app.ed, "other");
    key(&app, &down);
    finish(&app);
    assert(app.ed.dirty && !strcmp(app.ed.path, "note") && !strcmp(app.ed.data, "aaoriginal"));
    editor_undo(&app.ed);
    editor_save(&app.ed);
    close_request(&app);
    assert(!app.ed.quit);
    finish(&app);
    assert(app.ed.quit);
    alarm(0);
    close(gate[0]);
    close(gate[1]);
    gui_file_stop(&app.job);
    editor_free(&app.ed);
}

enum shutdown_case
{
    DISCONNECT,
    LOGOUT_OK,
    FAILED_LAST,
    FAILED_FIRST,
    FAILED_FOREGROUND,
    FAILED_DRAIN
};

static int logout;

gui_window* test_open(const char* title, const char* id, int w, int h, const gui_window_handlers* handlers, void* user)
{
    return user;
}

void test_close(gui_window* window)
{
}

static int gated_write(void* context, const char* path, const char* data, size_t length)
{
    char byte;
    assert(read(gate[0], &byte, 1) == 1);
    if ((length == 2 && (logout == FAILED_LAST || logout == FAILED_DRAIN))
        || (length == 1 && (logout == FAILED_FIRST || logout == FAILED_FOREGROUND)))
    {
        return ENOSPC;
    }
    return real_save(context, path, data, length);
}

static void dispatch(struct app* app, int fd)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    assert(fd >= 0 && poll(&p, 1, 30000) == 1);
    ready(app, fd, p.revents);
}

int test_run(gui_window* window)
{
    struct app* app = (void*)window;
    dispatch(app, watched);
    app->ed.io.save = gated_write;
    gui_key down;
    gui_key_translate(30, 0, 1, &down);
    key(app, &down);
    if (logout == FAILED_FOREGROUND)
    {
        refuse_watch = 1;
        assert(write(gate[1], "x", 1) == 1);
        editor_save(&app->ed);
        raise(SIGINT);
        dispatch(app, signal_fd);
        assert(app->ed.write_error == ENOSPC && !exits && !app->ed.pending);
        return 0;
    }
    editor_save(&app->ed);
    key(app, &down);
    editor_save(&app->ed);
    key(app, &down);
    if (logout != DISCONNECT && logout != FAILED_DRAIN)
    {
        raise(SIGTERM);
        dispatch(app, signal_fd);
        assert(!exits && strstr(app->ed.status->text, "Waiting"));
    }
    assert(write(gate[1], "xx", 2) == 2);
    if (logout != DISCONNECT && logout != FAILED_DRAIN)
    {
        dispatch(app, watched);
        assert(!exits);
        dispatch(app, watched);
        if (logout == FAILED_LAST)
        {
            assert(!exits && app->ed.dirty && app->ed.write_error == ENOSPC);
            raise(SIGHUP);
            dispatch(app, signal_fd);
            assert(!exits);
        }
        else
        {
            /* The last key came after the last save: asked first, not thrown away. */
            assert(!exits && app->ed.dirty && !app->ed.write_error);
            raise(SIGHUP);
            dispatch(app, signal_fd);
            assert(!exits && app->ed.quit_armed);
            editor_undo(&app->ed);
            raise(SIGTERM);
            dispatch(app, signal_fd);
            assert(exits && !app->ed.write_error);
        }
        return 0;
    }
    errno = EPIPE;
    return 1;
}

static void block_console(void)
{
    int fds[2];
    assert(!pipe2(fds, O_NONBLOCK));
    char block[4096] = {0};
    while (write(fds[1], block, sizeof(block)) > 0)
    {
    }
    assert(errno == EAGAIN && !fcntl(fds[1], F_SETFL, 0));
    assert(dup2(fds[1], STDOUT_FILENO) == STDOUT_FILENO);
    close(fds[1]);
}

static void test_shutdown(char* fonts)
{
    for (logout = 0; logout <= FAILED_DRAIN; ++logout)
    {
        char path[] = "shutdown-XXXXXX";
        int fd = mkstemp(path);
        assert(fd >= 0);
        close(fd);
        pid_t child = fork();
        assert(child >= 0);
        if (!child)
        {
            alarm(60);
            exits = 0;
            assert(!pipe(gate));
            if (logout == DISCONNECT || logout == FAILED_FIRST)
            {
                block_console();
            }
            char* args[] = {"wledit", "--font-dir", fonts, path, NULL};
            _exit(editor_main(4, args));
        }
        int status;
        int failed = logout == FAILED_LAST || logout == FAILED_FOREGROUND || logout == FAILED_DRAIN;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == failed);
        char* data;
        size_t length;
        assert(!gui_read_file(path, 16, &data, &length));
        unlink(path);
        assert(!strcmp(data, logout == FAILED_FOREGROUND ? "" : failed ? "a" : "aa"));
        free(data);
    }
}

static void press(editor* ed, unsigned code, unsigned mods)
{
    gui_key down;
    gui_key_translate(code, mods, 1, &down);
    editor_key(ed, &down);
}

static void test_disk_changes(gui_fontset* fonts)
{
    static struct app app;
    app.window = (void*)&app;
    app.watch.fd = -1;
    editor* ed = &app.ed;
    editor_io io = {
        .load = real_load,
        .save = real_save,
        .context = ed,
        .queue = gui_file_queue(&app.job, app.window, report_completion, &app)
    };
    assert(!editor_init(ed, fonts, NULL, &io, 560, 432));
    char text[160];
    for (int i = 0; i < 40; i++)
    {
        memcpy(text + i * 4, "abc\n", 4);
    }
    assert(!gui_durable_create("live", text, sizeof(text)));
    editor_open(ed, "live");
    dispatch(&app, watched);
    ed->caret = 9;
    gui_scroll_to(ed->text, 120);
    text[0] = 'z';
    assert(!gui_durable_write("live", text, sizeof(text)));
    dispatch(&app, app.watch.fd);
    dispatch(&app, watched);
    assert(!ed->dirty && ed->data[0] == 'z' && ed->caret == 9 && ed->text->offset == 120);
    press(ed, 30, 0);
    editor_save(ed);
    dispatch(&app, app.watch.fd);
    dispatch(&app, watched);
    assert(!ed->dirty && !ed->pending && !ed->foreign && ed->change_count == 1);
    press(ed, 30, 0);
    int fd = open("live", O_WRONLY);
    assert(fd >= 0 && write(fd, "x", 1) == 1 && !close(fd));
    dispatch(&app, app.watch.fd);
    assert(ed->dirty && ed->disk_prompt && ed->data[0] == 'z');
    assert(strstr(ed->message, "Reload") && strstr(ed->message, "Keep mine"));
    unsigned warning = ed->quit_warning;
    assert(!truncate("live", 1));
    dispatch(&app, app.watch.fd);
    assert(ed->quit_warning == warning);
    press(ed, 37, GUI_MOD_CTRL);
    assert(!ed->disk_prompt && ed->foreign && ed->dirty);
    editor_save(ed);
    dispatch(&app, watched);
    struct stat st;
    assert(ed->replace_armed && !stat("live", &st) && st.st_size == 1);
    ed->quit_shown = ed->quit_warning;
    press(ed, 28, 0);
    dispatch(&app, watched);
    dispatch(&app, app.watch.fd);
    assert(!ed->foreign && !ed->dirty && !ed->pending && !stat("live", &st) && st.st_size == 162);
    assert(!gui_durable_write("live", "foreign", 7));
    dispatch(&app, app.watch.fd);
    /* A key arriving before the read completes must survive. */
    press(ed, 30, 0);
    dispatch(&app, watched);
    assert(ed->dirty && ed->disk_prompt && ed->length == 163);
    press(ed, 19, GUI_MOD_CTRL);
    assert(!ed->pending);
    ed->quit_shown = ed->quit_warning;
    press(ed, 19, GUI_MOD_CTRL);
    dispatch(&app, watched);
    assert(!ed->dirty && !strcmp(ed->data, "foreign") && !ed->text->offset && ed->caret <= ed->length);
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    press(ed, 30, 0);
    assert(!gui_durable_write("live", "changed", 7));
    dispatch(&app, app.watch.fd);
    assert(ed->disk_prompt && strstr(ed->message, "重新载入") && strstr(ed->message, "保留我的修改"));
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    gui_watch_stop(&app.watch, app.window);
    assert(!unlink("live"));
    editor_free(ed);
}

static void click_text(editor* ed)
{
    int x = ed->text->x + 8, y = ed->text->y + 8;
    editor_pointer_button(ed, x, y, 0x110, 1);
    editor_pointer_button(ed, x, y, 0x110, 0);
    assert(gui_focused(&ed->ui) == ed->text);
}

static void test_untitled_open_error(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = real_load, .save = real_save, .context = &ed};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    press(&ed, 49, GUI_MOD_CTRL);
    editor_open(&ed, ".");
    assert(strstr(ed.message, "Open failed") && !ed.path[0]);
    click_text(&ed);
    press(&ed, 31, GUI_MOD_CTRL);
    gui_set_text(ed.path_entry, "untitled");
    press(&ed, 28, 0);
    assert(!strcmp(ed.path, "untitled"));
    press(&ed, 24, GUI_MOD_CTRL);
    click_text(&ed);
    press(&ed, 30, 0);
    assert(!strcmp(ed.data, "a"));
    editor_free(&ed);
    assert(!unlink("untitled"));
}

static void test_save_from_text(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = real_load, .save = real_save, .context = &ed};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "original");
    for (int named = 0; named < 2; ++named)
    {
        press(&ed, 30, 0);
        press(&ed, 31, GUI_MOD_CTRL | GUI_MOD_SHIFT);
        if (named)
        {
            gui_set_text(ed.path_entry, "unwanted");
        }
        click_text(&ed);
        press(&ed, 31, GUI_MOD_CTRL);
        assert(!ed.save_as && !ed.dirty && !strcmp(ed.path_entry->text, "original"));
        char* text;
        size_t length;
        assert(!gui_read_file("original", 32, &text, &length) && !strcmp(text, named ? "aa" : "a"));
        free(text);
        assert(access("unwanted", F_OK) && errno == ENOENT);
        if (!named)
        {
            assert(!link("original", "alias"));
        }
    }
    editor_disk_changed(&ed);
    editor_undo(&ed);
    assert(ed.dirty && !strcmp(ed.data, "a"));
    char* other;
    size_t size;
    assert(!gui_read_file("alias", 32, &other, &size) && !strcmp(other, "aa"));
    free(other);
    editor_free(&ed);
    assert(!unlink("alias") && !unlink("original"));
}

static void test_refused_save_as(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = real_load, .save = real_save, .context = &ed};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    assert(!gui_durable_create("note", "old", 3));
    editor_open(&ed, "note");
    press(&ed, 31, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    gui_set_text(ed.path_entry, "note/child");
    press(&ed, 28, 0);
    assert(ed.write_error == ENOTDIR && !ed.dirty && !strcmp(ed.path, "note"));
    press(&ed, 1, 0);
    press(&ed, 30, 0);
    editor_undo(&ed);
    assert(!ed.dirty && !strcmp(ed.data, "old"));
    editor_free(&ed);
    assert(!unlink("note"));
}

static void test_save_as(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = real_load, .save = real_save, .context = &ed};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    assert(!mkdir("drafts", 0700));
    assert(!gui_durable_create("drafts/note", "old", 3));
    assert(!gui_durable_create("drafts/other", "keep", 4));
    assert(!chmod("drafts/other", 0750));
    assert(!symlink("other", "drafts/link"));
    editor_open(&ed, "drafts/note");
    press(&ed, 30, 0);
    press(&ed, 31, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    assert(ed.save_as && !strcmp(ed.path_entry->text, "drafts/"));
    gui_set_text(ed.path_entry, "drafts/link");
    press(&ed, 28, 0);
    assert(ed.replace_armed && ed.dirty && !strcmp(ed.path, "drafts/note"));
    press(&ed, 28, 0);
    assert(ed.replace_armed); /* The prompt has not appeared. */
    ed.quit_shown = ed.quit_warning;
    assert(!unlink("drafts/link") && !symlink("note", "drafts/link"));
    press(&ed, 28, 0);
    assert(ed.dirty && ed.write_error == ESTALE && !strcmp(ed.path, "drafts/note"));
    assert(!unlink("drafts/link") && !symlink("other", "drafts/link"));
    press(&ed, 28, 0);
    assert(ed.replace_armed);
    ed.quit_shown = ed.quit_warning;
    press(&ed, 28, 0);
    assert(!ed.dirty && !ed.save_as && !strcmp(ed.path, "drafts/link"));
    struct stat st;
    assert(!lstat("drafts/link", &st) && S_ISLNK(st.st_mode));
    assert(!stat("drafts/other", &st) && (st.st_mode & 07777) == 0750);
    char* text;
    size_t length;
    assert(!gui_read_file("drafts/other", 32, &text, &length) && !strcmp(text, "aold"));
    free(text);
    assert(!gui_read_file("drafts/note", 32, &text, &length) && !strcmp(text, "old"));
    free(text);
    press(&ed, 30, 0);
    press(&ed, 49, GUI_MOD_CTRL);
    assert(ed.dirty && ed.length == 5);
    press(&ed, 49, GUI_MOD_CTRL);
    assert(ed.dirty && ed.new_armed);
    ed.quit_shown = ed.quit_warning;
    press(&ed, 49, GUI_MOD_CTRL);
    assert(!ed.length && !ed.dirty && !ed.path[0] && !ed.change_count);
    press(&ed, 30, 0);
    press(&ed, 31, GUI_MOD_CTRL);
    assert(ed.save_as && !strcmp(ed.path_entry->text, "drafts/"));
    press(&ed, 1, 0);
    assert(!ed.save_as && ed.dirty);
    press(&ed, 31, GUI_MOD_CTRL);
    gui_set_text(ed.path_entry, "drafts/fresh");
    press(&ed, 28, 0);
    assert(!ed.dirty && !strcmp(ed.path, "drafts/fresh"));
    press(&ed, 30, 0);
    editor_save(&ed);
    assert(!gui_read_file("drafts/fresh", 32, &text, &length) && !strcmp(text, "aa"));
    free(text);
    editor_free(&ed);
    assert(!unlink("drafts/fresh") && !unlink("drafts/link") && !unlink("drafts/other") && !unlink("drafts/note"));
    assert(!rmdir("drafts"));
}

static int source_load(void* context, const char* path, char** data, size_t* length)
{
    *length = !strcmp(path, "large.c") ? (10u << 20) - 16 : (192u << 10);
    *data = malloc(*length);
    assert(*data);
    const char line[] = "int value = 1;\n";
    for (size_t i = 0; i < *length; i += sizeof(line) - 1)
    {
        memcpy(*data + i, line, *length - i < sizeof(line) - 1 ? *length - i : sizeof(line) - 1);
    }
    memcpy(*data + *length - 5, "\nint\n", 5);
    return 0;
}

static int source_save(void* context, const char* path, const char* data, size_t length)
{
    return 0;
}

static void syntax_key(struct app* a, int code, unsigned mods)
{
    gui_key k;
    gui_key_translate(code, mods, 1, &k);
    key(a, &k);
}

static int drain_syntax(struct app* a)
{
    int ticks = 0;
    while (interval > 0 && interval < 100)
    {
        timer(a);
        assert(a->ed.code.scanned <= 65536 && ++ticks < 1024);
    }
    return ticks;
}

static void test_offscreen_tick(gui_fontset* fonts)
{
    static struct app a;
    a.watch.fd = -1;
    editor_io io = {.load = source_load};
    assert(!editor_init(&a.ed, fonts, NULL, &io, 560, 432));
    editor_open(&a.ed, "small.c");
    after_event(&a);
    timer(&a);
    assert(a.ed.code.next > 65536 && interval == 4);
    int fds[2], saved = dup(STDOUT_FILENO), before = draws;
    assert(saved >= 0 && !pipe(fds) && dup2(fds[1], STDOUT_FILENO) >= 0);
    close(fds[1]);
    tracing = 1;
    timer(&a);
    tracing = 0;
    assert(dup2(saved, STDOUT_FILENO) >= 0);
    close(saved);
    char log[256] = {0};
    assert(read(fds[0], log, sizeof(log) - 1) > 0);
    close(fds[0]);
    assert(draws == before && strstr(log, "OK_EDIT ev=1 tick\n") && strstr(log, "OK_EDIT unchanged=1 drawn=0\n"));
    drain_syntax(&a);
    editor_free(&a.ed);
}

static void test_warning(gui_fontset* fonts, int reload, int narrow)
{
    static struct app a;
    editor* ed = &a.ed;
    a.watch.fd = -1;
    a.chrome.status = fonts;
    int width = narrow ? 260 : 560;
    editor_io io = {.load = source_load};
    assert(!editor_init(ed, fonts, &a.chrome, &io, width, 432));
    editor_open(ed, "note.txt");
    press(ed, 30, 0);
    assert(ed->dirty);
    if (reload)
    {
        ed->menu->action(ed->menu, 1, ed);
        ed->menu->action(ed->menu, 1, ed);
        assert(ed->dirty && ed->open_armed[0]);
    }
    else
    {
        press(ed, 17, GUI_MOD_CTRL);
        assert(ed->quit_armed);
    }
    gui_canvas canvas;
    uint32_t* pixels = calloc((size_t)width * 432, 4);
    assert(pixels);
    gui_canvas_init(&canvas, pixels, width, 432, width);
    if (!narrow)
    {
        canvas.bounds = (gui_rect){0, 0, 12, 12};
        gui_canvas_unclip(&canvas);
    }
    draw(&a, &canvas);
    presented(&a, 1, 0);
    assert(ed->quit_shown != ed->quit_warning);
    if (!narrow)
    {
        gui_canvas_init(&canvas, pixels, width, 432, width);
        draw(&a, &canvas);
        presented(&a, 2, 0);
        assert(ed->quit_shown == ed->quit_warning);
        if (reload)
        {
            ed->menu->action(ed->menu, 1, ed);
            assert(!ed->dirty);
        }
        else
        {
            press(ed, 17, GUI_MOD_CTRL);
            assert(ed->quit);
        }
    }
    free(pixels);
    editor_free(ed);
}

static void test_slices(gui_fontset* fonts, int mode)
{
    static struct app client;
    struct app* a = &client;
    editor* ed = &a->ed;
    a->watch.fd = -1;
    editor_io io = {.load = source_load, .save = source_save};
    assert(!editor_init(ed, fonts, NULL, &io, 560, 432));
    editor_open(ed, mode == 1 ? "note.txt" : mode == 2 ? "small.c" : "large.c");
    after_event(a);
    if (mode == 1)
    {
        syntax_key(a, 31, GUI_MOD_CTRL | GUI_MOD_SHIFT);
        gui_set_text(ed->path_entry, "named.c");
        syntax_key(a, 28, 0);
        assert(!strcmp(ed->path, "named.c"));
    }
    if (mode)
    {
        assert(ed->code.scanned <= 65536 && interval > 0 && interval < 100);
        assert(syntax_at(&ed->code, 0) == KEYWORD);
        assert(drain_syntax(a) > 1 && syntax_at(&ed->code, ed->length - 4) == KEYWORD);
    }
    else
    {
        drain_syntax(a);
        assert(syntax_at(&ed->code, ed->length - 4) == KEYWORD);
        gui_text_edit insert = {.preedit = "", .commit = "/*", .commit_length = 2};
        text_edit(a, &insert);
        assert(ed->length == (10u << 20) - 14);
        assert(ed->code.scanned <= 65536 && interval > 0 && interval < 100);
        assert(syntax_at(&ed->code, 2) == COMMENT && syntax_at(&ed->code, ed->length - 4) == NORMAL);
        timer(a);
        syntax_key(a, 30, 0);
        assert(ed->data[2] == 'a');
        syntax_key(a, 20, GUI_MOD_CTRL);
        assert(ed->tab_count == 2 && !ed->length && interval == 100);
        syntax_key(a, 15, GUI_MOD_CTRL);
        assert(!ed->tab && interval < 100);
        int ticks = drain_syntax(a);
        assert(ticks > 1 && syntax_at(&ed->code, ed->length - 4) == COMMENT && interval == 100);
        printf("10 MiB comment propagation finished in %d more timer slices\n", ticks);
        syntax_key(a, 44, GUI_MOD_CTRL);
        syntax_key(a, 44, GUI_MOD_CTRL);
        assert(ed->code.scanned <= 65536 && !ed->dirty && syntax_at(&ed->code, 0) == KEYWORD);
        timer(a);
        /* An edit ahead of unfinished work must not skip the gap. */
        syntax_key(a, 107, GUI_MOD_CTRL);
        syntax_key(a, 48, 0);
        assert(ed->data[ed->length - 1] == 'b');
        assert(drain_syntax(a) > 1 && syntax_at(&ed->code, ed->length - 5) == KEYWORD);
    }
    assert(!ed->quit);
    editor_free(ed);
}

static gui_io_work held;

static int hold(void* context, gui_io_work work)
{
    held = work;
    return 0;
}

static int guide_load(void* context, const char* path, char** data, size_t* length)
{
    const char* answer = context;
    if (!answer)
    {
        return ENOENT;
    }
    *data = strdup(answer);
    *length = strlen(answer);
    return !strcmp(answer, "partial") ? EIO : 0;
}

static void search_guide(gui_fontset* fonts, const char* path, int zh)
{
    static editor ed;
    const char* page = zh ? "帮助\n1 / 开始\n查找\n3 / 文件管理器\n查找\n" : "Help\n1 / Start\nFind\n3 / Files\nFind\n";
    editor_io io = {.load = guide_load, .context = (void*)page, .queue.submit = hold};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    ed.guide_topic = "files";
    editor_open(&ed, path);
    held.run(held.data);
    gui_io_complete(io.queue, held);
    assert(!strncmp(ed.data + ed.caret, "3 / ", 4) && !ed.recent[0].path[0]);
    press(&ed, 33, GUI_MOD_CTRL);
    assert(ed.find.mode == GUI_FIND);
    assert(!gui_set_text(ed.find.query, zh ? "查找" : "find"));
    gui_find_sync(&ed.find);
    assert(ed.find.count == 2 && ed.find.current == 1 && ed.marked);
    press(&ed, 61, 0);
    assert(!ed.find.current && ed.marked);
    press(&ed, 61, GUI_MOD_SHIFT);
    assert(ed.find.current == 1);
    assert(!gui_set_text(ed.find.query, "xyz"));
    gui_find_sync(&ed.find);
    assert(!ed.find.count && !strcmp(ed.find.count_label->text, zh ? "未找到匹配项" : "No matches"));
    press(&ed, 1, 0);
    assert(!ed.find.mode && !ed.dirty);
    editor_free(&ed);
}

static void guides(gui_fontset* fonts)
{
    static editor ed;
    for (int zh = 0; zh < 2; zh++)
    {
        gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        const char* path = zh ? "/usr/share/desktop-apps/guide-zh.txt" : "/usr/share/desktop-apps/guide-en.txt";
        search_guide(fonts, path, zh);
        const char* answers[] = {NULL, "", "partial", "bad\xff", zh ? "帮助" : "Help"};
        for (int i = 0; i < 5; i++)
        {
            editor_io io = {.load = guide_load, .context = (void*)answers[i], .queue.submit = hold};
            assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
            char long_path[1024];
            memset(long_path, 'x', sizeof(long_path) - 1);
            long_path[sizeof(long_path) - 1] = 0;
            editor_open(&ed, long_path);
            assert(!ed.pending && !ed.path[0]);
            editor_open(&ed, path);
            assert(ed.pending && !ed.length);
            held.run(held.data);
            assert(ed.pending);
            gui_io_complete(io.queue, held);
            assert(!ed.pending);
            if (i < 4)
            {
                assert(!ed.path[0] && strstr(ed.message, zh ? "帮助" : "Help"));
            }
            else
            {
                assert(!strcmp(ed.data, answers[i]) && !strcmp(ed.path, path));
            }
            editor_free(&ed);
        }
    }
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    setenv("OKGUI_TRACE", "0", 1);
    char home[] = "./positions-XXXXXX", cwd[1024], recent[1100];
    assert(getcwd(cwd, sizeof(cwd)) && mkdtemp(home) && !chdir(home));
    assert(getcwd(recent, sizeof(recent)) && !setenv("HOME", recent, 1) && !chdir(cwd));
#ifdef OK_GUI_NATIVE
    assert(!setenv("OKGUI_SETTINGS", "guide.conf", 1));
    gui_shortcuts shortcuts;
    gui_shortcuts_parse(&shortcuts, "");
    shortcuts.chord[GUI_SC_FILES] = gui_chord(33, GUI_MOD_SUPER);
    char value[GUI_SC_COUNT * 4 + 1];
    gui_shortcuts_write(&shortcuts, value);
    const char* name = "shortcuts";
    const char* stored = value;
    assert(!gui_settings_set(&name, &stored, 1));
    for (int zh = 0; zh <= 1; ++zh)
    {
        char* guide = strdup("Help");
        size_t length = 4;
        guide_shortcuts(zh, &guide, &length);
        assert(!strncmp(guide, "Help\n", 5) && length == strlen(guide));
        assert(strstr(guide, zh ? "文件管理器    Super+F" : "Files    Super+F") && !strstr(guide, "Super+E"));
        assert(strstr(guide, "Super+9") && strstr(guide, "Alt+Shift+Tab"));
        free(guide);
    }
#endif
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 15);
    assert(fonts);
    guides(fonts);
    static struct app app;
    app.watch.fd = -1;
    editor_io io = {0};
    assert(fonts && !editor_init(&app.ed, fonts, NULL, &io, 560, 432));
    char path[] = "./editor-XXXXXX";
    int fd = mkstemp(path);
    char* text = malloc(EDITOR_MAX_DOCUMENT);
    assert(fd >= 0 && text);
    memset(text, 'a', EDITOR_MAX_DOCUMENT);
    assert(write(fd, text, EDITOR_MAX_DOCUMENT) == EDITOR_MAX_DOCUMENT);
    free(text);
    app.ed.io.context = &app.ed;
    app.ed.io.load = real_load;
    editor_open(&app.ed, path);
    assert(app.ed.length == EDITOR_MAX_DOCUMENT && !strcmp(app.ed.path, path));
    gui_key erase;
    gui_key_translate(111, 0, 1, &erase);
    editor_key(&app.ed, &erase);
    assert(app.ed.dirty && app.ed.change_count == 1);
    assert(!ftruncate(fd, EDITOR_MAX_DOCUMENT + 1));
    editor_open(&app.ed, path);
    editor_open(&app.ed, "/");
    assert(
        app.ed.length == EDITOR_MAX_DOCUMENT - 1 && app.ed.dirty && app.ed.change_count == 1
        && !strcmp(app.ed.path, path)
    );
    app.ed.caret = 912;
    positions(&app.ed, 1);
    memset(app.ed.recent, 0, sizeof(app.ed.recent));
    positions(&app.ed, 0);
    assert(app.ed.recent[0].caret == 912 && !strcmp(app.ed.recent[0].path, path));
    char record[1200];
    snprintf(record, sizeof(record), "%s/.wledit-recent", recent);
    struct stat status;
    assert(!stat(record, &status) && (status.st_mode & 0777) == 0600 && !unlink(record));
    close(fd);
    unlink(path);
    editor_free(&app.ed);
    assert(!editor_init(&app.ed, fonts, NULL, &io, 560, 432));
    unsigned keys[] = {68, 107, 28};
    for (int i = 0; i < 3; ++i)
    {
        gui_key down;
        gui_key_translate(keys[i], 0, 1, &down);
        key(&app, &down);
    }
    assert(app.ed.quit && exits == 1 && draws == 2);
    editor_free(&app.ed);
    assert(!editor_init(&app.ed, fonts, NULL, &io, 560, 432));
    app.chrome.status = fonts;
    app.ed.chrome = &app.chrome;
    app.ed.ui.clipboard = (gui_clipboard){.copy = copy_text, .context = &app};
    gui_key down;
    gui_key_translate(30, 0, 1, &down);
    key(&app, &down);
    gui_key_translate(30, GUI_MOD_CTRL, 1, &down);
    key(&app, &down);
    gui_key_translate(45, GUI_MOD_CTRL, 1, &down);
    key(&app, &down);
    assert(app.ed.marked && app.ed.length == 1 && !strcmp(app.ed.message, "Copy failed"));
    app.ed.ui.dirty = 0;
    int before = draws;
    pointer_cancel(&app);
    assert(draws == before);
    focus(&app, 1);
    gui_key_translate(68, 0, 1, &down);
    key(&app, &down);
    assert(app.ed.ui.menu_open >= 0);
    focus(&app, 0);
    assert(app.ed.ui.menu_open < 0);
    close_request(&app);
    assert(app.ed.quit_armed && !app.ed.quit && exits == 1);
    close_request(&app);
    gui_key_translate(16, GUI_MOD_CTRL, 1, &down);
    key(&app, &down);
    assert(!app.ed.quit && exits == 1);
    uint32_t* pixels = calloc(560 * 432, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 560, 432, 560);
    draw(&app, &canvas);
    key(&app, &down);
    assert(!app.ed.quit);
    gui_key edit;
    gui_key_translate(30, 0, 1, &edit);
    key(&app, &edit);
    close_request(&app);
    presented(&app, 1, 0);
    key(&app, &down);
    assert(!app.ed.quit);
    draw(&app, &canvas);
    presented(&app, 2, 0);
    close_request(&app);
    assert(!app.ed.quit);
    key(&app, &down);
    assert(app.ed.quit && exits == 2);
    free(pixels);
    editor_free(&app.ed);
    test_save_as(fonts);
    test_untitled_open_error(fonts);
    test_save_from_text(fonts);
    test_refused_save_as(fonts);
    test_disk_changes(fonts);
    test_slow_io(fonts);
    test_shutdown(argv[1]);
    test_signal_fallback();
    test_offscreen_tick(fonts);
    test_warning(fonts, 0, 0);
    test_warning(fonts, 0, 1);
    test_warning(fonts, 1, 0);
    for (int mode = 0; mode < 3; ++mode)
    {
        test_slices(fonts, mode);
    }
    if (unlink(record))
    {
        assert(errno == ENOENT);
    }
    assert(!rmdir(home));
    gui_fontset_close(fonts);
    return 0;
}
