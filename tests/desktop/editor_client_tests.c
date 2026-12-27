/* The compositor need not deliver Enter's release after a focus change. */
#define main editor_main
#define gui_window_damage queue_damage
#define gui_window_redraw queue_redraw
#define gui_window_copy refuse_copy
#define gui_window_quit quit_window
#include "../../apps/gui/editor/main.c"
#undef main
#include <assert.h>

static int exits, draws;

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

int main(int argc, char** argv)
{
    assert(argc == 2);
    setenv("OKGUI_TRACE", "0", 1);
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 15);
    static struct app app;
    editor_io io = {0};
    assert(fonts && !editor_init(&app.ed, fonts, NULL, &io, 560, 432));
    char path[512];
    assert(snprintf(path, sizeof(path), "%s/editor-XXXXXX", getenv("TMPDIR")) < (int)sizeof(path));
    int fd = mkstemp(path);
    assert(fd >= 0 && !ftruncate(fd, EDITOR_MAX_DOCUMENT));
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
    static uint32_t pixels[560 * 432];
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
    key(&app, &down);
    assert(app.ed.quit && exits == 2);
    editor_free(&app.ed);
    gui_fontset_close(fonts);
    return 0;
}
