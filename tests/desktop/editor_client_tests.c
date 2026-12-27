/* The compositor need not deliver Enter's release after a focus change. */
#define main editor_main
#define gui_window_damage queue_damage
#define gui_window_quit quit_window
#include "../../apps/gui/editor/main.c"
#undef main
#include <assert.h>

static int exits, draws;

void queue_damage(gui_window* window, const gui_damage* damage)
{
    ++draws;
}

void quit_window(gui_window* window, int status)
{
    assert(!status);
    ++exits;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    setenv("OKGUI_TRACE", "0", 1);
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 15);
    static struct app app;
    editor_io io = {0};
    assert(fonts && !editor_init(&app.ed, fonts, NULL, &io, 560, 432));
    unsigned keys[] = {68, 107, 28};
    for (int i = 0; i < 3; ++i)
    {
        gui_key down;
        gui_key_translate(keys[i], 0, 1, &down);
        key(&app, &down);
    }
    assert(app.ed.quit && exits == 1 && draws == 2);
    editor_free(&app.ed);
    gui_fontset_close(fonts);
    return 0;
}
