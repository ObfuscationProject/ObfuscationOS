/* Feed one ready descriptor without a Wayland connection. */
#define _GNU_SOURCE
#include <sys/wait.h>

static pid_t check_wait(pid_t child, int* status, int flags);
#define waitpid check_wait
#define main terminal_main
#include "../../apps/gui/terminal/main.c"
#undef main
#undef waitpid

#include <assert.h>

static int redraws, titles, timer_ms, unwatched, exits, finished;

static pid_t check_wait(pid_t child, int* status, int flags)
{
    assert(child == 123 && flags == WNOHANG);
    *status = 0;
    return finished ? child : 0;
}

void gui_window_set_timer(gui_window* window, int ms)
{
    timer_ms = ms;
}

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
    ++unwatched;
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    return 0;
}

void gui_window_quit(gui_window* window, int status)
{
    assert(!status);
    ++exits;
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
    t.select.dragging = 1;
    end_drag(&t);
    assert(!t.select.dragging && redraws == 2);
    int messages[2];
    assert(pipe(messages) == 0 && dup2(messages[1], 1) == 1);
    close(messages[1]);
    paste(&t, NULL, 0, EIO);
    t.queue_length = QUEUE_LIMIT;
    paste(&t, "private", 7, 0);
    gui_operation_error("OK_TERM", "copy", EACCES);
    gui_operation_error("OK_TERM", "copy", 0);
    close(1);
    char expected[256], actual[256] = {0};
    int size = snprintf(
        expected,
        sizeof(expected),
        "OK_TERM paste error=%d\nOK_TERM paste error=%d\nOK_TERM error=copy errno=%d\n",
        EIO,
        EAGAIN,
        EACCES
    );
    assert(read(messages[0], actual, sizeof(actual)) == size && !strcmp(expected, actual));
    close(messages[0]);
    /* The slave went away while the child was still running. */
    close(fd[1]);
    t.child = 123;
    ready(&t, fd[0], POLLHUP);
    assert(unwatched == 1 && timer_ms > 0 && !exits);
    assert(send_bytes(&t, "x", 1) == -1);
    reap_child(&t);
    assert(!exits && timer_ms > 0);
    finished = 1;
    reap_child(&t);
    assert(exits == 1 && !timer_ms && t.child < 0);
    /* The harness must still be able to wait for real PTY children. */
    assert(waitpid(getpid(), NULL, WNOHANG) == -1 && errno == ECHILD);
    vt_free(&t.term);
    return 0;
}
