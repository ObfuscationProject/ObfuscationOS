/* The log viewer's program with a log that is not there. */
#define main logs_main
#define gui_window_set_timer set_timer
#define gui_window_redraw queue_redraw
#define gui_operation_error record_error
#include "../../apps/gui/logs/main.c"
#undef main
#include <time.h>

#include <assert.h>

static int redraws, messages, interval, changes;

void set_timer(gui_window* window, int ms)
{
    ++changes;
    interval = ms;
}

void queue_redraw(gui_window* window)
{
    ++redraws;
}

void record_error(const char* marker, const char* operation, int error)
{
    messages += error != 0;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    setenv("OKGUI_TRACE", "0", 1);
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 14);
    static struct app app;
    logs_io io = {.size = real_size, .read = real_read, .failed = real_failed, .context = &app};
    assert(fonts && !logs_init(&app.logs, fonts, NULL, &io, 600, 420 + GUI_CONTENT_Y));
    const int missing = logs_add_file(&app.logs, "/no/such/log");
    logs_select(&app.logs, 1);
    gui_key unlock_key = {.pressed = 1, .mods = GUI_MOD_CTRL, .sym = GUI_KEY_CHAR, .utf8 = "u"};
    logs_key(&app.logs, &unlock_key);
    assert(app.logs.password->visible && !app.logs.follow && app.logs.private);
    logs_key(&app.logs, &(gui_key){.pressed = 1, .sym = GUI_KEY_CHAR, .utf8 = "a"});
    assert(app.logs.secret.length == 1);
    logs_cancel(&app.logs);
    assert(!app.logs.secret.length && !app.logs.password->visible);
    logs_snapshot(&app.logs, "example\n", 8, 0);
    assert(app.logs.line_count == 1 && !strcmp(app.logs.lines[0], "example"));
    logs_select(&app.logs, missing);
    logs_key(&app.logs, &unlock_key);
    assert(!app.logs.password->visible && !app.logs.line_count);
    app.logs.follow = 1;
    messages = 0;
    app.logs.error = 0;
    /* Said once in the program's log, however long the window stays open. */
    app.interval = 700;
    logs_select(&app.logs, missing);
    follow_timer(&app);
    assert(interval == 700);
    assert(messages == 1 && strstr(app.logs.status->text, "not present"));
    app.logs.ui.dirty = 0;
    for (int tick = 0; tick < 100; ++tick)
    {
        timer(&app);
    }
    assert(messages == 1 && !redraws && interval == 700 * LOGS_RETRY_TICKS);
    /* An empty file goes: no line and no size changes, only the status. */
    char path[] = "logs-client-XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    logs_select(&app.logs, logs_add_file(&app.logs, path));
    follow_timer(&app);
    assert(interval == 700);
    assert(strstr(app.logs.status->text, "0 bytes") && app.logs.line_count == 0);
    app.logs.ui.dirty = 0;
    timer(&app);
    assert(!redraws);
    unlink(path);
    timer(&app);
    assert(redraws == 1 && strstr(app.logs.status->text, "not present"));
    int previous = changes;
    gui_key toggle;
    gui_key_translate(33, GUI_MOD_CTRL | GUI_MOD_SHIFT, 1, &toggle);
    key(&app, &toggle);
    assert(!interval && changes == previous + 1);
    key(&app, &toggle);
    assert(interval == 4 * 700 && changes == previous + 2);
    app.logs.ui.dirty = 0;
    int before = redraws;
    pointer_cancel(&app);
    assert(changes == previous + 2 && redraws == before);
    assert(!mkfifo(path, 0600));
    alarm(3);
    logs_select(&app.logs, missing + 1);
    assert(app.logs.error == EINVAL);
    alarm(0);
    unlink(path);
    char long_name[LOGS_PATH_MAX + 1];
    memset(long_name, 'a', sizeof(long_name));
    strcpy(long_name + 160, ".log");
    assert(!gui_durable_create(long_name, "line", 4));
    logs_select(&app.logs, logs_add_file(&app.logs, long_name));
    assert(!app.logs.error && app.logs.size == 4 && !strcmp(app.logs.path, long_name));
    /* Rotate with an identical timestamp, then overwrite the same inode. */
    struct stat old;
    assert(!stat(long_name, &old));
    const struct timespec dates[] = {old.st_atim, old.st_mtim};
    assert(!gui_durable_create("replacement", "next", 4));
    assert(!utimensat(AT_FDCWD, "replacement", dates, 0) && !rename("replacement", long_name));
    logs_tick(&app.logs);
    assert(app.logs.line_count == 1 && !strcmp(app.logs.lines[0], "next"));
    int logfd = open(long_name, O_WRONLY);
    assert(logfd >= 0 && write(logfd, "last", 4) == 4);
    struct timespec changed[] = {old.st_atim, old.st_mtim};
    changed[1].tv_nsec ^= 1;
    assert(!futimens(logfd, changed));
    logs_tick(&app.logs);
    assert(!strcmp(app.logs.lines[0], "last"));
    app.logs.ui.dirty = 0;
    logs_tick(&app.logs);
    assert(!app.logs.ui.dirty);
    char block[8192];
    memset(block, 'x', sizeof(block));
    assert(lseek(logfd, 0, SEEK_SET) == 0);
    for (int i = 0; i < 2048; i++)
    {
        assert(write(logfd, block, sizeof(block)) == (ssize_t)sizeof(block));
    }
    assert(!futimens(logfd, changed));
    clock_t start = clock();
    logs_tick(&app.logs);
    assert(app.logs.request.length == LOGS_TAIL_BYTES + 1);
    assert(app.logs.line_count == 1 && strlen(app.logs.lines[0]) == 1023 && app.logs.lines[0][0] == 'x');
    printf(
        "logs 16 MiB line: %lu bytes read, %.6f CPU seconds\n",
        (unsigned long)app.logs.request.length,
        (double)(clock() - start) / CLOCKS_PER_SEC
    );
    assert(!ftruncate(logfd, 0));
    /* A sparse, newline-free binary line must still have a visible, bounded tail. */
    assert(!ftruncate(logfd, 16 * 1024 * 1024) && !futimens(logfd, dates) && !close(logfd));
    start = clock();
    logs_tick(&app.logs);
    assert(app.logs.request.length == LOGS_TAIL_BYTES + 1);
    assert(app.logs.line_count == 1 && strlen(app.logs.lines[0]) < 1024 && app.logs.lines[0][0] == '.');
    printf(
        "logs 16 MiB binary: %lu bytes read, %.6f CPU seconds\n",
        (unsigned long)app.logs.request.length,
        (double)(clock() - start) / CLOCKS_PER_SEC
    );
    assert(!gui_durable_write(long_name, "\xff\0\x7f中", 6));
    logs_tick(&app.logs);
    assert(app.logs.line_count == 1 && !strcmp(app.logs.lines[0], "...中"));
    char tiny[4];
    assert(logs_decode_line("OKLB1 0000000000000007", 22, tiny, sizeof(tiny)) == 3);
    assert(!logs_decode_line("x", 1, NULL, 0));
    /* A full tail can start on a line boundary or in the middle of a record. */
    char tail[LOGS_TAIL_BYTES + 1];
    memset(tail, 'a', sizeof(tail));
    memcpy(tail, "\nfirst\n", 7);
    assert(!gui_durable_write(long_name, tail + 1, LOGS_TAIL_BYTES));
    logs_select(&app.logs, app.logs.current);
    assert(app.logs.line_count == 2 && !strcmp(app.logs.lines[0], "first"));
    assert(!gui_durable_write(long_name, tail, sizeof(tail)));
    logs_select(&app.logs, app.logs.current);
    assert(app.logs.line_count == 2 && !strcmp(app.logs.lines[0], "first"));
    tail[0] = 'x';
    assert(!gui_durable_write(long_name, tail, sizeof(tail)));
    logs_select(&app.logs, app.logs.current);
    assert(app.logs.line_count == 1 && app.logs.lines[0][0] == 'a');
    assert(!unlink(long_name));
    memset(long_name, 'a', LOGS_PATH_MAX);
    long_name[LOGS_PATH_MAX] = 0;
    assert(logs_add_file(&app.logs, long_name) < 0);
    logs_free(&app.logs);
    gui_fontset_close(fonts);
    return 0;
}
