/* Feed one ready descriptor without a Wayland connection. */
#define main terminal_main
#include "../../apps/gui/terminal/main.c"
#undef main

#include <assert.h>

static int redraws, titles;

void gui_window_damage(gui_window* window, const gui_damage* damage)
{
    assert(damage->count);
    ++redraws;
}

void gui_window_redraw(gui_window* window)
{
    ++redraws;
}

void gui_window_set_title(gui_window* window, const char* title)
{
    ++titles;
}

void gui_window_unwatch(gui_window* window, int fd)
{
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    return 0;
}

void gui_window_quit(gui_window* window, int status)
{
    assert(0);
}

int main(void)
{
    setenv("OKGUI_TRACE", "0", 1);
    int fd[2];
    assert(pipe(fd) == 0);
    struct terminal t = {.master = fd[0], .view = {.width = 576, .height = 442, .cell_height = 22}};
    assert(vt_init(&t.term, 80, 18) == 0);
    vt_cell cells[80 * 18];
    t.picture.cells = cells;
    gui_damage initial = {0};
    term_view_damage(&t.view, &t.term, 0, &t.select, &t.picture, &initial);

    char data[2048];
    memset(data, 'a', sizeof(data));
    assert(write(fd[1], data, sizeof(data)) == (ssize_t)sizeof(data));
    ready(&t, fd[0], POLLIN);
    assert(t.term.bytes == sizeof(data) && redraws == 1 && titles == 0);
    const char colour[] = "\033[31m";
    assert(write(fd[1], colour, sizeof(colour) - 1) == sizeof(colour) - 1);
    ready(&t, fd[0], POLLIN);
    assert(redraws == 1 && titles == 0);
    const char title[] = "\033]2;test\007";
    for (int i = 0; i < 2; ++i)
    {
        assert(write(fd[1], title, sizeof(title) - 1) == sizeof(title) - 1);
        ready(&t, fd[0], POLLIN);
        assert(redraws == 2 && titles == 1);
    }
    close(fd[0]);
    close(fd[1]);
    vt_free(&t.term);
    return 0;
}
