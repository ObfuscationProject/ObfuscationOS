/* The log viewer's program with a log that is not there. */
#define main logs_main
#define gui_window_set_timer set_timer
#define gui_window_redraw queue_redraw
#define gui_operation_error record_error
#include "../../apps/gui/logs/main.c"
#undef main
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
    /* Said once in the program's log, however long the window stays open. */
    const int missing = logs_add_file(&app.logs, "/no/such/log");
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
