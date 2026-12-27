/* Hold back a draw while a sample and a key release arrive. */
#define main task_main
#define gui_window_damage queue_damage
#define gui_message record_message
#include "../../apps/gui/taskmgr/main.c"
#undef main
#include <assert.h>

static int queued;
static char last[32769];

void record_message(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    int size = vsnprintf(last, sizeof(last), format, args);
    va_end(args);
    assert(size > 0 && (size_t)size < sizeof(last));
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
    tasks_free(&app.tasks);
    gui_fontset_close(fonts);
    return 0;
}
