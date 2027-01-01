/* The terminal's side of a text field: the kernel decides who may get text. */
#define _GNU_SOURCE
#include <sys/ioctl.h>

int window_ioctl(int fd, unsigned long command, void* record);

#define ioctl window_ioctl
#define gui_message test_message
#define gui_reporting test_reporting
#define main terminal_main
#include "../../apps/gui/terminal/main.c"
#undef main
#undef ioctl
#include "../idle_clock.h"

#include <assert.h>

static int reports, interval, watched;

size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step)
{
    (void)fonts, (void)text, (void)length, (void)caret, (void)anchor, (void)step;
    abort();
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    (void)fonts;
    return 16;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    (void)fonts;
    return 12;
}

int gui_text_caret_x(gui_fontset* fonts, const char* text, size_t length, size_t offset)
{
    (void)fonts, (void)text, (void)length;
    return (int)offset;
}

static void search_field(void)
{
    struct terminal t = {.view = {.width = 560, .height = 400}};
    assert(!vt_init(&t.term, 10, 3));
    assert(!term_search_init(&t.search, &t.view, &t.term, &t.select, &t.scrollback));
    const char* line = "你好\r\nnext\r\nthird\r\nlast";
    vt_write(&t.term, (const uint8_t*)line, strlen(line));
    open_search(&t);
    gui_text_state state = {0};
    assert(text_state(&t, &state) && !state.terminal && !state.length);
    gui_text_edit edit = {.preedit = "ni", .preedit_length = 2};
    text_edit(&t, &edit);
    assert(!t.preedit.length && t.search.ui.preedit.length == 2);
    edit = (gui_text_edit){.commit = "你", .commit_length = 3, .preedit = ""};
#ifdef OK_GUI_NATIVE
    assert(gui_ui_text_reserve(&t.search.ui, &edit));
    edit.prepared = 1;
#endif
    text_edit(&t, &edit);
    assert(t.search.bar.count == 1 && t.scrollback == 1 && t.select.from.col == 0 && t.select.to.col == 2);
    assert(text_state(&t, &state) && state.length == 3 && !strcmp(state.text, "你"));
    assert(!t.queue && !t.pending_length);
    assert(gui_find_key(&t.search.bar, &(gui_key){.sym = GUI_KEY_ESCAPE, .pressed = 1}));
    assert(!t.search.bar.mode && !text_state(&t, &state));
    term_search_free(&t.search);
    vt_free(&t.term);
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
    watched = events;
    return 0;
}

void gui_window_set_timer(gui_window* window, int interval_ms)
{
    (void)window;
    interval = interval_ms;
}

void gui_window_redraw(gui_window* window)
{
    (void)window;
}

void gui_window_quit(gui_window* window, int status)
{
    (void)window;
    (void)status;
}

const char* gui_text(const char* english, const char* chinese)
{
    (void)chinese;
    return english;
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

#ifdef OK_GUI_NATIVE
static char shown_title[128];

void gui_window_set_document(gui_window* window, const char* name, const char* document)
{
    (void)window, (void)name;
    snprintf(shown_title, sizeof(shown_title), "%s", document ? document : "");
}

/* The kernel's half: one live field, the errors it answers. */
static uint64_t live, generation = 6;
static int refusal, begins, writes, failure;

int window_ioctl(int fd, unsigned long command, void* data)
{
    assert(fd == 3);
    if (command == OK_WINDOW_IOC_BEGIN_PTY_FIELD)
    {
        struct ok_window_pty_field* record = data;
        assert(record->size == sizeof(*record) && !record->reserved && record->window == 5 && !record->field);
        ++begins;
        live = 0;
        if (refusal)
        {
            errno = refusal;
            return -1;
        }
        record->field = live = ++generation;
        return 0;
    }
    struct ok_window_pty_text* record = data;
    assert(command == OK_WINDOW_IOC_WRITE_PTY_TEXT && record->size == sizeof(*record) && !record->reserved);
    assert(record->length && record->length <= OK_WINDOW_MAX_PTY_TEXT);
    ++writes;
    if (failure || record->field != live)
    {
        errno = failure ? failure : ENXIO;
        return -1;
    }
    assert(write(record->master_fd, record->text, record->length) == (ssize_t)record->length);
    return 0;
}

static struct terminal term = {.view = {.cols = 80}};
static int sink[2];

static int commit(const char* text)
{
    int applied = 0;
    gui_text_edit edit =
        {.prepared = 1, .commit = text, .commit_length = strlen(text), .preedit = "", .applied = &applied};
    if (field.reserve(&term, &edit))
    {
        text_edit(&term, &edit);
    }
    return applied;
}

static int arrived(const char* text)
{
    char out[64];
    size_t size = strlen(text);
    ssize_t count = read(sink[0], out, sizeof(out));
    return size ? count == (ssize_t)size && !memcmp(out, text, size) : count < 0 && errno == EAGAIN;
}

int main(void)
{
    search_field();
    gui_text_state state;
    term.master = -1;
    assert(!text_state(&term, &state));
    assert(!pipe2(sink, O_NONBLOCK));
    term.master = sink[1];
    assert(text_state(&term, &state) && state.terminal && state.field == term.text_field);

    /* Without a field nothing converted is accepted. A hidden line has none. */
    assert(!commit("你"));
    refusal = ENXIO;
    assert(!field.begin(&term, 3, 5) && errno == ENXIO && term.hidden && !commit("你"));
    refusal = EBUSY;
    assert(!field.begin(&term, 3, 5) && errno == EBUSY && !term.hidden);
    refusal = 0;
    assert(field.begin(&term, 3, 5) == live && commit("你") && arrived("你"));

    /* No line end, no command, no more than the kernel takes at once. */
    char longer[258];
    memset(longer, 'x', sizeof(longer) - 1);
    longer[sizeof(longer) - 1] = 0;
    assert(!commit("好\n") && !commit("\033[A") && !commit("\177") && !commit(longer) && arrived(""));

    /* No room: one waits in its place, keys behind it, without a busy loop. */
    failure = EAGAIN;
    assert(!send_bytes(&term, "a", 1) && commit("你") && !commit("好"));
    assert(interval == 10 && watched != (POLLIN | POLLOUT));
    assert(!send_bytes(&term, "b", 1) && arrived("a"));
    timer(&term);
    int before = writes;
    for (int i = 0; i < 20; ++i)
    {
        timer(&term);
    }
    assert(interval == 640 && writes == before + 20 && arrived(""));
    failure = 0;
    timer(&term);
    assert(!interval && !term.queue_length && !term.pending_length && arrived("你b"));
    idle_quiet(interval ? interval : -1);

    /* A key without converted text is no second conversion: it goes behind. */
    failure = EAGAIN;
    assert(commit("你") && commit("") && term.pending_length);
    assert(!send_bytes(&term, "\r", 1));
    failure = 0;
    timer(&term);
    assert(!term.pending_length && arrived("你\r"));

    /* Ctrl+Q lets a stopped terminal go on. Only Ctrl+Shift+Q asks to close. */
    term.child = 1;
    gui_key resume = {.sym = GUI_KEY_CHAR, .code = 16, .utf8 = "q", .mods = GUI_MOD_CTRL, .pressed = 1};
    assert(!confirm_close(&term, &resume) && !term.asking);
    resume.mods |= GUI_MOD_SHIFT;
    assert(confirm_close(&term, &resume) && term.asking);
    term.asking = 0;
    term.child = 0;

    /* The program ended meanwhile: dropped, and never for the next one. */
    failure = EAGAIN;
    assert(commit("你"));
    failure = 0;
    assert(field.begin(&term, 3, 5));
    unsigned number = term.text_field;
    timer(&term);
    assert(!term.pending_length && !interval && reports == 1 && term.text_field == number && arrived(""));
    live = 0;
    assert(!commit("你") && reports == 2 && term.text_field == number + 1 && arrived(""));
    assert(field.begin(&term, 3, 5) && commit("好") && arrived("好"));

    /* Private: no field until the user leaves it. The history has none. */
    gui_key toggle = {.sym = GUI_KEY_CHAR, .utf8 = "P", .mods = GUI_MOD_CTRL | GUI_MOD_SHIFT, .pressed = 1};
    assert(private_key(&term, &toggle) && !text_state(&term, &state) && !strcmp(shown_title, "Private input"));
    strcpy(term.term.title, "a remote program");
    name_window(&term);
    assert(!strcmp(shown_title, "Private input"));
    toggle.pressed = 2;
    assert(private_key(&term, &toggle) && term.private_input);
    toggle.pressed = 1;
    assert(private_key(&term, &toggle) && text_state(&term, &state) && !strcmp(shown_title, "a remote program"));
    term.term.title[0] = 0;
    term.term.history_count = 1;
    scroll_view(&term, 1);
    assert(!text_state(&term, &state));
    scroll_view(&term, 0);
    assert(text_state(&term, &state));
    close(sink[1]);
    assert(send_bytes(&term, "b", 1) < 0 && errno == EBADF);
    close(sink[0]);
    free(term.queue);
    puts("terminal text field passed");
}
#else
int window_ioctl(int fd, unsigned long command, void* record)
{
    (void)fd, (void)command, (void)record;
    abort();
}

/* The compositor's text input cannot see a hidden line, so it gets no field. */
int main(void)
{
    search_field();
    struct terminal term = {.master = 8, .view = {.cols = 80}};
    gui_text_state state;
    assert(!text_state(&term, &state));
    gui_text_edit commit = {.commit = "你", .commit_length = 3, .preedit = ""};
    text_edit(&term, &commit);
    assert(!term.queue && !term.pending_length && !term.preedit.length && !reports && !interval && !watched);
    puts("terminal privacy passed");
}
#endif
