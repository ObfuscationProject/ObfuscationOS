/* Feed one ready descriptor without a Wayland connection. */
#define _GNU_SOURCE
#include <sys/wait.h>

static pid_t check_wait(pid_t child, int* status, int flags);
#define waitpid check_wait
int test_kill(pid_t child, int sig);
#define kill test_kill
#define main terminal_main
#include "../../apps/gui/terminal/main.c"
#undef main
#undef waitpid
#include "../idle_clock.h"

#include <assert.h>
#include <locale.h>
#include <wchar.h>

static int redraws, titles, hangups, timer_ms, unwatched, exits, finished;

int test_kill(pid_t pid, int sig)
{
    assert(pid == 17 && sig == SIGHUP);
    ++hangups;
    return 0;
}

static pid_t check_wait(pid_t child, int* status, int flags)
{
    assert((child == 17 || child == 123) && flags == WNOHANG);
    if (finished == 1)
    {
        ++finished;
        errno = EINTR;
        return -1;
    }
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

static void feed_bytes(vt* term, const char* input)
{
    for (; *input; ++input)
    {
        vt_write(term, (const uint8_t*)input, 1);
    }
}

static void wide_edits(void)
{
    vt term;
    assert(vt_init(&term, 5, 3) == 0);
    feed_bytes(&term, "界ab\r\033[@");
    assert(term.screen[1].width == 2 && term.screen[2].width == 0);
    feed_bytes(&term, "\033[P\033[2G\033[@");
    assert(term.screen[0].width == 1 && term.screen[2].width == 1);

    feed_bytes(&term, "\033cabc界\xcc\x81");
    assert(term.wrap_pending && term.x == 4 && term.y == 0);
    feed_bytes(&term, "e\xcc\x81𠀀XY好");
    assert(term.y == 2 && term.x == 2);
    term_select selection = {0};
    term_select_press(&selection, &term, 0, 0, 0, 0, 1);
    term_select_drag(&selection, &term, 0, 2, 1, 2);
    size_t bytes;
    char* copy = term_select_text(&selection, &term, &bytes);
    assert(
        copy
        && !strcmp(
            copy,
            "abc界\xcc\x81"
            "e\xcc\x81𠀀XY好"
        )
    );
    free(copy);

    feed_bytes(&term, "\033c1234界\xcc\x81\r\033[4hX");
    assert(term.screen[4].attrs & VT_WRAP_PAD);
    char text[32];
    int wide[5], count;
    vt_row_text(&term, 0, 1, text, sizeof(text), wide, 5, &count);
    assert(!strcmp(text, "X界\xcc\x81") && count == 1 && wide[0] == 1);
    feed_bytes(&term, "\033[3G\033[P");
    vt_row_text(&term, 0, 1, text, sizeof(text), wide, 5, &count);
    assert(!strcmp(text, "X") && !count);
    vt_free(&term);
}

static void resize_child(char* self)
{
    struct terminal t = {.term = {.cols = 40, .rows = 12}};
    char* program[] = {self, "--check-size", NULL};
    setenv("COLUMNS", "80", 1);
    setenv("LINES", "24", 1);
    pid_t child = spawn(&t, program);
    assert(child > 0);
    struct pollfd input = {.fd = t.master, .events = POLLIN};
    assert(poll(&input, 1, 5000) == 1);
    char ready_byte;
    assert(read(t.master, &ready_byte, 1) == 1 && ready_byte == '!');
    struct winsize size = {.ws_row = 8, .ws_col = 20};
    assert(ioctl(t.master, TIOCSWINSZ, &size) == 0);
    assert(write(t.master, "\n", 1) == 1);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    close(t.master);
}

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "--check-size"))
    {
        struct winsize size;
        assert(ioctl(0, TIOCGWINSZ, &size) == 0 && size.ws_col == 40 && size.ws_row == 12);
        assert(write(1, "!", 1) == 1 && getchar() == '\n');
        assert(ioctl(0, TIOCGWINSZ, &size) == 0 && size.ws_col == 20 && size.ws_row == 8);
        assert(!strcmp(getenv("TERM"), "wlterm-256color") && !strcmp(getenv("COLORTERM"), "truecolor"));
        return getenv("COLUMNS") || getenv("LINES");
    }
    resize_child(argv[0]);
    assert(gui_wcwidth(0x754c) == 2 && gui_wcwidth(0x0301) == 0);
    assert(setlocale(LC_CTYPE, "C.UTF-8"));
    for (uint32_t c = 0; c <= 0x10ffff; ++c)
    {
        if (c < 0xd800 || c > 0xdfff)
        {
            assert(gui_wcwidth(c) == wcwidth((wchar_t)c));
        }
    }
    wide_edits();
    unsetenv("LANG");
    unsetenv("PS1");
    unsetenv("EDITOR");
    unsetenv("VISUAL");
    shell_defaults();
    assert(!strcmp(getenv("LANG"), "C.UTF-8"));
    assert(!strcmp(getenv("PS1"), geteuid() ? "\\[\033[33m\\]$ \\[\033[0m\\]" : "\\[\033[33m\\]# \\[\033[0m\\]"));
    assert(!strcmp(getenv("EDITOR"), "vim") && !strcmp(getenv("VISUAL"), "vim"));
    setenv("EDITOR", "ed", 1);
    setenv("VISUAL", "view", 1);
    setenv("PS1", "custom> ", 1);
    shell_defaults();
    assert(!strcmp(getenv("PS1"), "custom> "));
    assert(!strcmp(getenv("EDITOR"), "ed") && !strcmp(getenv("VISUAL"), "view"));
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
    /* Closing the simulated child must leave the test pipe for the EOF case. */
    t.master = -1;
    t.child = 17;
    gui_key quit = {.sym = GUI_KEY_CHAR, .mods = GUI_MOD_SHIFT | GUI_MOD_CTRL, .utf8 = "Q", .pressed = 1};
    close_request(&t);
    close_request(&t);
    assert(!hangups && confirm_close(&t, &quit) && !hangups);
    t.drawn_warning = t.warning;
    assert(confirm_close(&t, &(gui_key){.sym = GUI_KEY_ESCAPE, .pressed = 1}));
    close_request(&t);
    presented(&t, 1, 0);
    assert(confirm_close(&t, &quit) && !hangups);
    t.drawn_warning = t.warning;
    presented(&t, 2, 0);
    close_request(&t);
    quit.pressed = 2;
    assert(confirm_close(&t, &quit) && !hangups);
    quit.pressed = 1;
    assert(confirm_close(&t, &quit) && hangups == 1 && !t.asking && timer_ms == 50);
    t.master = fd[0];
    t.leaving = 0;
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
    assert(unwatched == 1 && !timer_ms && !exits);
    assert(send_bytes(&t, "x", 1) == -1);
    char signals[64];
    while (read(child_pipe[0], signals, sizeof signals) > 0)
    {
    }
    assert(errno == EAGAIN);
    idle_quiet(timer_ms ? timer_ms : -1);
    finished = 1;
    child_signal(SIGCHLD);
    struct pollfd event = {.fd = child_pipe[0], .events = POLLIN};
    assert(poll(&event, 1, 0) == 1 && event.revents == POLLIN);
    ready(&t, child_pipe[0], POLLIN);
    assert(exits == 1 && !timer_ms && t.child < 0);
    /* The harness must still be able to wait for real PTY children. */
    assert(waitpid(getpid(), NULL, WNOHANG) == -1 && errno == ECHILD);
    vt_free(&t.term);
    return 0;
}
