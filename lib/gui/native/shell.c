/* Version 1 has no shell role. A program window cannot stand in for a lock layer. */
#include "shell.h"

#include <errno.h>

gui_shell* gui_shell_open(const gui_shell_handlers* handlers, void* user)
{
    (void)handlers, (void)user;
    errno = ENOTSUP;
    return NULL;
}

void gui_shell_close(gui_shell* shell)
{
    (void)shell;
}

void gui_shell_output(const gui_shell* shell, int* width, int* height)
{
    (void)shell;
    *width = *height = 0;
    errno = ENOTSUP;
}

int gui_shell_list_toplevels(gui_shell* shell)
{
    (void)shell;
    errno = ENOTSUP;
    return -1;
}

void gui_shell_activate(gui_shell* shell, uint32_t id)
{
    (void)shell, (void)id;
    errno = ENOTSUP;
}

void gui_shell_minimize(gui_shell* shell, uint32_t id)
{
    (void)shell, (void)id;
    errno = ENOTSUP;
}

void gui_shell_close_toplevel(gui_shell* shell, uint32_t id)
{
    (void)shell, (void)id;
    errno = ENOTSUP;
}

int gui_shell_watch(gui_shell* shell, int fd, short events)
{
    (void)shell, (void)fd, (void)events;
    errno = ENOTSUP;
    return -1;
}

void gui_shell_unwatch(gui_shell* shell, int fd)
{
    (void)shell, (void)fd;
    errno = ENOTSUP;
}

void gui_shell_set_timer(gui_shell* shell, int interval_ms)
{
    (void)shell, (void)interval_ms;
    errno = ENOTSUP;
}

int gui_shell_run(gui_shell* shell)
{
    (void)shell;
    errno = ENOTSUP;
    return 1;
}

void gui_shell_quit(gui_shell* shell, int status)
{
    (void)shell, (void)status;
    errno = ENOTSUP;
}

gui_layer* gui_layer_open(
    gui_shell* shell,
    const gui_layer_options* options,
    const gui_layer_handlers* handlers,
    void* user
)
{
    (void)shell, (void)options, (void)handlers, (void)user;
    errno = ENOTSUP;
    return NULL;
}

void gui_layer_close(gui_layer* layer)
{
    (void)layer;
}

void gui_layer_redraw(gui_layer* layer)
{
    (void)layer;
    errno = ENOTSUP;
}

void gui_layer_damage(gui_layer* layer, int x, int y, int width, int height)
{
    (void)layer, (void)x, (void)y, (void)width, (void)height;
    errno = ENOTSUP;
}
