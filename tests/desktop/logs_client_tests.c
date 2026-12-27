/* The log viewer's program with a log that is not there. */
#define main logs_main
#define gui_window_redraw queue_redraw
#define gui_operation_error record_error
#include "../../apps/gui/logs/main.c"
#undef main
#include <assert.h>

static int redraws, messages;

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
    logs_select(&app.logs, missing);
    assert(messages == 1 && strstr(app.logs.status->text, "not present"));
    app.logs.ui.dirty = 0;
    for (int tick = 0; tick < 100; ++tick)
    {
        timer(&app);
    }
    assert(messages == 1 && !redraws);
    /* An empty file goes: no line and no size changes, only the status. */
    char path[] = "logs-client-XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    logs_select(&app.logs, logs_add_file(&app.logs, path));
    assert(strstr(app.logs.status->text, "0 bytes") && app.logs.line_count == 0);
    app.logs.ui.dirty = 0;
    timer(&app);
    assert(!redraws);
    unlink(path);
    timer(&app);
    assert(redraws == 1 && strstr(app.logs.status->text, "not present"));
    logs_free(&app.logs);
    gui_fontset_close(fonts);
    return 0;
}
