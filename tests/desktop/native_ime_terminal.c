#define main terminal_main
#include "../../apps/gui/terminal/main.c"
#undef main
#include <assert.h>

static int master = 8;
static pid_t group = 17;
static int echo = 1, reports;

int tcgetattr(int fd, struct termios* state)
{
    assert(fd == master);
    state->c_lflag = echo ? ECHO : 0;
    return echo < 0 ? -1 : 0;
}

pid_t tcgetpgrp(int fd)
{
    assert(fd == master);
    return group;
}

void gui_message(const char* format, ...)
{
    (void)format;
    reports++;
}

int gui_reporting(void)
{
    return 0;
}

void gui_window_unwatch(gui_window* window, int fd)
{
    (void)window;
    (void)fd;
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    (void)window;
    (void)fd;
    (void)events;
    return 0;
}

void gui_window_damage(gui_window* window, const gui_damage* damage)
{
    (void)window;
    (void)damage;
}

void term_view_damage(
    const term_view* view,
    const vt* term,
    int back,
    const term_select* select,
    term_picture* before,
    gui_damage* damage
)
{
    (void)view;
    (void)term;
    (void)back;
    (void)select;
    (void)before;
    (void)damage;
}

int main(void)
{
    struct terminal term = {.master = 8, .view = {.cols = 80}};
    gui_text_state state;
    echo = 0;
    assert(!text_state(&term, &state));
    echo = -1;
    assert(!text_state(&term, &state));
    echo = 1;
#ifdef OK_GUI_NATIVE
    assert(!text_state(&term, &state));
#else
    assert(text_state(&term, &state));
    gui_text_edit spelling = {.preedit = "ni", .preedit_length = 2};
    gui_text_edit commit = {.commit = "你", .commit_length = 3, .preedit = ""};
    text_edit(&term, &spelling);
    assert(term.preedit.length == 2);
    group++;
    text_edit(&term, &commit);
    assert(!term.preedit.length && !term.queue && term.text_field != state.field);
    assert(text_state(&term, &state));
    text_edit(&term, &spelling);
    term.term.history_count = 1;
    scroll_view(&term, 1);
    assert(!term.preedit.length && !text_state(&term, &state));
    scroll_view(&term, 0);
    assert(text_state(&term, &state));
    text_edit(&term, &spelling);
    echo = 0;
    text_edit(&term, &commit);
    assert(!term.preedit.length && !term.queue && !text_state(&term, &state));
    echo = 1;
    assert(text_state(&term, &state));
    text_edit(&term, &spelling);
    term.queue_length = QUEUE_LIMIT;
    text_edit(&term, &commit);
    assert(reports == 1 && term.preedit.length == 2 && term.queue_length == QUEUE_LIMIT);
    int sink[2];
    assert(!pipe(sink));
    term.master = master = sink[1];
    term.queue_length = 0;
    text_edit(&term, &(gui_text_edit){.preedit = ""});
    struct pollfd p = {.fd = sink[0], .events = POLLIN};
    char bytes[4];
    assert(
        !term.preedit.length && poll(&p, 1, 0) == 1 && read(sink[0], bytes, sizeof(bytes)) == 3
        && !memcmp(bytes, "你", 3)
    );
    text_edit(&term, &spelling);
    term.queue_length = QUEUE_LIMIT;
    text_edit(&term, &commit);
    term.queue_length = 0;
    group++;
    text_edit(&term, &commit);
    assert(!term.preedit.length && !poll(&p, 1, 0));
    close(sink[0]);
    close(sink[1]);
    free(term.queue);
    group = -1;
    echo = 1;
    assert(!text_state(&term, &state));
#endif
    puts("terminal privacy passed");
}
