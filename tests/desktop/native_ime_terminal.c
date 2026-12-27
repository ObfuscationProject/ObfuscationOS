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

static int blocked = 1;

static uint64_t generation(int fd)
{
    return fd == master && echo == 1 ? (uint64_t)group << 32 : 0;
}

static uint64_t bind_field(int fd, uint64_t token, int windows, uint32_t window)
{
    assert(token == generation(fd) && windows == 3 && window == 5);
    return 7;
}

static ssize_t guarded(int fd, uint64_t token, const char* bytes, size_t length)
{
    assert(token && token == generation(fd));
    if (blocked)
    {
        errno = blocked > 0 ? EAGAIN : EIO;
        return -1;
    }
    return write(fd, bytes, length);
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
    assert(!text_state(&term, &state));
    gui_text_edit commit = {.commit = "你", .commit_length = 3, .preedit = ""};
    text_edit(&term, &commit);
    assert(!term.queue && !term.pending_length && !term.preedit.length);
    int sink[2];
    assert(!pipe(sink));
    term.master = master = sink[1];
    term.generation = generation;
    term.bind_field = bind_field;
    term.enqueue = guarded;
    int applied = 0;
    commit.prepared = 1;
    commit.applied = &applied;
    assert(text_state(&term, &state) && field.begin(&term, 3, 5) == 7);
    assert(field.reserve(&term, &commit));
    text_edit(&term, &commit);
    assert(applied && term.pending_length == 3 && term.queue_watched && !field.reserve(&term, &commit));
    assert(!send_bytes(&term, "a", 1));
    group++;
    blocked = 0;
    assert(flush_queue(&term) < 0 && !term.pending_length);
    char out[8];
    assert(read(sink[0], out, sizeof(out)) == 1 && *out == 'a');
    assert(text_state(&term, &state));
    blocked = 1;
    assert(field.reserve(&term, &commit));
    text_edit(&term, &commit);
    blocked = 0;
    assert(!flush_queue(&term) && read(sink[0], out, sizeof(out)) == 3 && !memcmp(out, "你", 3));
    blocked = -1;
    applied = 0;
    assert(field.reserve(&term, &commit));
    text_edit(&term, &commit);
    assert(!applied && reports == 1 && !term.pending_length);
    assert(text_state(&term, &state));
    term.term.history_count = 1;
    scroll_view(&term, 1);
    assert(!text_state(&term, &state));
    close(master);
    assert(send_bytes(&term, "b", 1) < 0 && errno == EBADF);
    close(sink[0]);
    free(term.queue);
    puts("terminal privacy passed");
}
