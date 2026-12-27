/* Hold back a draw while a sample and a key release arrive. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>

static int reject;

static int format_line(char* line, size_t size, const char* format, ...)
{
    if (reject && format[0] == 'T' && format[1] == ' ')
    {
        return -1;
    }
    va_list args;
    va_start(args, format);
    int length = vsnprintf(line, size, format, args);
    va_end(args);
    return length;
}

#define snprintf format_line
#define main task_main
#define gui_window_damage queue_damage
#define gui_window_redraw queue_redraw
#define gui_message record_message
#include "../../apps/gui/taskmgr/main.c"
#undef main
#include <assert.h>

static int queued, parts, failed;
static char decoded[65536];
static size_t used;
static char last[32769];

void record_message(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    int size = vsnprintf(last, sizeof(last), format, args);
    va_end(args);
    assert(size > 0 && (size_t)size < sizeof(last));
    if (strstr(last, "fail=sample"))
    {
        ++failed;
    }
    int index, at = 0;
    unsigned long bytes;
    if (sscanf(last, "OK_TASKS part=14 index=%d bytes=%lu data=%n", &index, &bytes, &at) == 2)
    {
        assert(index == ++parts && strlen(last + at) == 2 * bytes + 1 && used + bytes <= sizeof(decoded));
        for (unsigned long i = 0; i < bytes; ++i)
        {
            unsigned value;
            assert(sscanf(last + at + 2 * i, "%2x", &value) == 1);
            decoded[used++] = (char)value;
        }
    }
}

void queue_redraw(gui_window* window)
{
    (void)window; /* the test has none */
}

void queue_damage(gui_window* window, const gui_damage* changed)
{
    assert(changed->count);
    ++queued;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    setenv("OKGUI_TRACE", "1", 1);
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 14);
    static struct app app = {.proc = "/dev/null", .events = 10, .drawn_events = 10};
    tasks_io io = {0};
    assert(fonts && !tasks_init(&app.tasks, fonts, NULL, &io, 600, 452));
    sample(&app);
    assert(queued == 1);
    gui_key release = {.code = 28};
    key(&app, &release);
    assert(!strcmp(last, "OK_TASKS unchanged=12 drawn=11\n"));
    sample(&app);
    assert(queued == 1 && !strcmp(last, "OK_TASKS unchanged=13 drawn=11\n"));
    static tasks_snapshot full = {.count = TASKS_MAX, .uptime = 12345};
    for (int i = 0; i < TASKS_MAX; ++i)
    {
        tasks_row* row = &full.rows[i];
        row->pid = i + 1;
        row->state = 'S';
        row->ticks = 123456789;
        memset(row->name, 'x', sizeof(row->name) - 1);
        memset(row->user, 'y', sizeof(row->user) - 1);
    }
    report_sample(14, &full);
    assert(parts == 16 && used > 16384 && !strcmp(last, "OK_TASKS ev=14 sample-parts=16\n"));
    tasks_sample(&app.tasks, decoded, used);
    assert(app.tasks.count == TASKS_MAX && app.tasks.uptime == full.uptime);
    for (int i = 0; i < TASKS_MAX; ++i)
    {
        assert(app.tasks.rows[i].pid == i + 1 && !strcmp(app.tasks.rows[i].name, full.rows[i].name));
    }
    reject = 1;
    sample(&app);
    assert(failed == 1 && queued == 2 && app.tasks.count == 0);
    char input[GUI_ENTRY_LIMIT + 1];
    memset(input, 'a', sizeof(input));
    memcpy(input + GUI_ENTRY_LIMIT - 3, "\xf0\x9f\x98\x80", 4);
    gui_focus(&app.tasks.ui, app.tasks.search);
    app.tasks.ui.paste_target = (int)(app.tasks.search - app.tasks.ui.widgets);
    paste(&app, input, sizeof(input), 0);
    assert(app.tasks.search->length == GUI_ENTRY_LIMIT - 3 && strstr(last, " bytes=4093 "));
    tasks_free(&app.tasks);
    gui_fontset_close(fonts);
    return 0;
}
