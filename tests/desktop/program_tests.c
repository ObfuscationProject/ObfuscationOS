/* The actual window callbacks with the display replaced by a damage log. */
#define main terminal_main
#define gui_window_watch watch_fd
#define gui_window_unwatch unwatch_fd
#define gui_window_set_timer set_timer
#define gui_window_set_document set_document
#define gui_window_set_title set_title
#define gui_window_redraw redraw
#define gui_window_damage damage_window
#define gui_window_copy copy_clip
#define gui_window_quit quit_window
#include "../../apps/gui/terminal/main.c"
#undef main
#include "editor.h"
#include "terminal_recordings.h"

#include <assert.h>

static int frames, copies, interval;
static char copied[128];

int watch_fd(gui_window* window, int fd, short events)
{
    return 0;
}

void unwatch_fd(gui_window* window, int fd)
{
}

void set_timer(gui_window* window, int ms)
{
    interval = ms;
}

void set_document(gui_window* window, const char* name, const char* title)
{
}

void set_title(gui_window* window, const char* title)
{
}

void redraw(gui_window* window)
{
    ++frames;
}

void damage_window(gui_window* window, const gui_damage* damage)
{
    assert(damage->count);
    ++frames;
}

void quit_window(gui_window* window, int status)
{
    abort();
}

int copy_clip(gui_window* window, const char* bytes, size_t length)
{
    assert(length < sizeof(copied));
    memcpy(copied, bytes, length);
    copied[length] = 0;
    ++copies;
    return 0;
}

static void output(vt* grid, const char* text)
{
    while (*text)
    {
        vt_write(grid, (const uint8_t*)text++, 1);
    }
}

static void expect_row(vt* grid, int row, const char* expected)
{
    char actual[VT_ROW_BYTES];
    int count;
    vt_row_text(grid, 0, row, actual, sizeof(actual), NULL, 0, &count);
    if (strcmp(actual, expected))
    {
        fprintf(stderr, "row %d got [%s] expected [%s]\n", row, actual, expected);
    }
    assert(!strcmp(actual, expected));
}

static void recordings(void)
{
    static vt grid;
    static const char* htop_rows[] = {
        "",
        "    0]   3]   6]   9]  12[] 15[] 18[] 21[]",
        "    1]   4]   7]  10]  13[] 16[] 19[] 22[]",
        "    2]   5]   8]  11]  14[] 17[] 20[] 23[]",
        "  Mem[|||34.0G/62.8G] Tasks: 3, 0 thr, 0 k",
        "  Swp[||| 407M/16.0G] Load average: 13.50",
        "                      Uptime: 04:06:29",
        "",
        "  [Main] [I/O]",
        "F1Help  F2Setup F3SearchF4FilterF5Tree  F6So"
    };
    for (int i = 0; i < 3; ++i)
    {
        assert(!vt_init(&grid, 44, 10));
        output(&grid, i == 0 ? vim_recording : i == 1 ? nvim_recording : htop_recording);
        assert(grid.alternate_active);
        if (i < 2)
        {
            expect_row(&grid, 0, "int main(void) {");
            expect_row(&grid, 1, "    return 42;");
            expect_row(&grid, 2, "}");
            for (int y = 3; y < 8; ++y)
            {
                expect_row(&grid, y, "~");
            }
            expect_row(&grid, 8, i ? "sample.c                  1,1            All" : "~");
            expect_row(&grid, 9, i ? "" : "\"sample.c\" 3L, 34B");
            assert(grid.x == 0 && grid.y == 0 && grid.cursor_visible && grid.bracketed_paste && grid.focus_events);
            assert(vt_view_cell(&grid, 0, 1, 4)->fg == (i ? 11 : 130));
        }
        else
        {
            for (int y = 0; y < 10; ++y)
            {
                expect_row(&grid, y, htop_rows[y]);
            }
            assert(grid.mouse == 1000 && grid.sgr_mouse && !grid.cursor_visible);
            assert(vt_view_cell(&grid, 0, 9, 2)->bg == 6);
        }
        vt_free(&grid);
    }
    /* Synthetic full-screen editor. The PACE port ships a network service. */
    assert(!vt_init(&grid, 24, 4));
    output(
        &grid,
        "\033[?1049h\033[?2026h\033[2J\033[H\033[1m 1 \033[22mint main()\033[2;1H 2 {"
        "\033[3;1H 3 }\033[4;1H\033[7msample.c     1:1\033[m\033[1;4H\033[5 q\033[?2026l"
    );
    expect_row(&grid, 0, " 1 int main()");
    expect_row(&grid, 1, " 2 {");
    expect_row(&grid, 2, " 3 }");
    expect_row(&grid, 3, "sample.c     1:1");
    assert(grid.x == 3 && grid.y == 0 && grid.cursor_shape == 5 && !grid.synchronized);
    vt_free(&grid);
    /* Synthetic split panes and status line, exercising tmux's DEC graphics. */
    assert(!vt_init(&grid, 12, 4));
    output(
        &grid,
        "sh\033[?1049h\033[Hleft \033(0x\033(Bright\033[2;6H\033(0x\033[3;6Hx\033(B\033[4;1H\033[7m[0] "
        "shell\033[1;2r\033[H"
    );
    expect_row(&grid, 0, "left │right");
    expect_row(&grid, 1, "     │");
    expect_row(&grid, 2, "     │");
    expect_row(&grid, 3, "[0] shell");
    assert(grid.screen[36].attrs & VT_REVERSE);
    output(&grid, "\0337\033[?1049l");
    expect_row(&grid, 0, "sh");
    assert(grid.x == 2);
    vt_free(&grid);
}

static void protocols(void)
{
    static vt grid;
    assert(!vt_init(&grid, 8, 4));
    output(&grid, "\033[H界\033[3;1Hthird\033[1;2H");
    assert(!vt_resize(&grid, 6, 2));
    expect_row(&grid, 0, "界");
    assert(grid.x == 1 && grid.y == 0);
    vt_free(&grid);
    assert(!vt_init(&grid, 8, 3));
    output(&grid, "\033[1;3;4:3;9;38:2::1:2:3;48;5;245mA\033[23;24;29mB");
    assert(grid.screen[0].attrs == (VT_BOLD | VT_ITALIC | VT_UNDERLINE | VT_STRIKE) && grid.screen[0].underline == 3);
    assert(grid.screen[0].fg == (VT_DIRECT | 66051) && grid.screen[0].bg == 245);
    assert(grid.screen[1].attrs == VT_BOLD && !grid.screen[1].underline);
    output(&grid, "\033[6 q\033[?1002;1006;1004;2004;2026h");
    assert(grid.cursor_shape == 6 && grid.focus_events && grid.bracketed_paste && grid.synchronized);
    char mouse[40];
    assert(vt_mouse(&grid, 3, 2, 0, 1, 0, GUI_MOD_CTRL, mouse) && !strcmp(mouse, "\033[<48;4;3M"));
    assert(vt_mouse(&grid, 0, 0, 2, 0, 1, 0, mouse) && !strcmp(mouse, "\033[<2;1;1m"));
    assert(!vt_mouse(&grid, 0, 0, 3, 1, 0, 0, mouse));
    output(&grid, "\033[?1003h\033[?2026l\033]8;id=1;https://example.org\033\\Z\033]8;;\007!\033]2;test\007");
    assert(vt_mouse(&grid, 0, 0, 3, 1, 0, 0, mouse) && !grid.synchronized && !strcmp(grid.title, "test"));
    assert(!strcmp(vt_link(&grid, grid.screen + 2), "https://example.org") && !vt_link(&grid, grid.screen + 3));
    output(&grid, "\033]52;c;?\007\033]52;c;bad!\007");
    assert(!grid.clipboard_pending && !grid.response_length);
    output(&grid, "\033cabcde\314\201界🙂xyz");
    assert(grid.screen[4].marks[0] == 769 && grid.screen[7].attrs & VT_WRAP_PAD);
    assert(vt_width(0x1fae8) == 2 && vt_width(0x200d) == 0 && vt_width(0xfe0f) == 0);
    assert(!vt_resize(&grid, 6, 4));
    expect_row(&grid, 0, "abcde\314\201");
    expect_row(&grid, 1, "界🙂xy");
    expect_row(&grid, 2, "z");
    assert(grid.x == 1 && grid.y == 2);
    output(&grid, "\033[?1049h\033[Heditor");
    assert(!vt_resize(&grid, 12, 3));
    expect_row(&grid, 0, "editor");
    output(&grid, "\033[?1049l");
    expect_row(&grid, 0, "abcde\314\201界🙂xyz");
    assert(grid.wrap_pending);
    for (int i = 0; i < 300; ++i)
    {
        output(&grid, "\r\n123456789");
    }
    assert(grid.history_count == VT_SCROLLBACK);
    assert(!vt_resize(&grid, 5, 3) && grid.history_count == VT_SCROLLBACK);
    expect_row(&grid, 2, "6789");
    assert(!vt_resize(&grid, 12, 3));
    expect_row(&grid, 2, "123456789");
    vt_free(&grid);
}

static void frame_work(gui_fontset* mono)
{
    static vt grid;
    assert(!vt_init(&grid, 80, 18));
    term_view v;
    term_view_init(&v, NULL, mono, 80, 18);
    term_select selection = {0};
    term_picture before = {.cells = calloc(80 * 18, sizeof(vt_cell))};
    gui_canvas frame;
    uint32_t* pixels = calloc((size_t)v.width * v.height, 4);
    gui_canvas_init(&frame, pixels, v.width, v.height, v.width);
    unsigned work = 0;
    term_cache cache = {0};
    v.cache = &cache;
    v.painted = &work;
    output(&grid, "\033[?25l");
    for (int i = 0; i < 4; ++i)
    {
        if (i == 3)
        {
            for (int col = 0; col < 40; col += 2)
            {
                grid.screen[col].codepoint = 65;
            }
        }
        if (i == 1)
        {
            output(&grid, "\033[2;5H\033[48;2;1;2;3;1;3;4:2;9mA");
        }
        gui_damage damage = {0};
        term_view_damage(&v, &grid, 0, &selection, &before, &damage);
        work = 0;
        for (int j = 0; j < damage.count; ++j)
        {
            frame.bounds = damage.rects[j];
            gui_canvas_unclip(&frame);
            term_view_draw(&v, &grid, 0, &selection, &frame, NULL);
        }
        printf("terminal frame %d painted %u cells\n", i, work);
        assert(work == (i == 0 ? 1440 : i == 1 ? 1 : i == 3 ? 20 : 0));
    }
    assert(
        pixels[(TERM_HEADER + TERM_PAD + v.cell_height) * v.width + GUI_CONTENT_X + TERM_PAD + 4 * v.cell_width]
        == 66051
    );
    v.cache = NULL;
    v.painted = NULL;
    gui_canvas expected;
    uint32_t* all = calloc((size_t)v.width * v.height, 4);
    gui_canvas_init(&expected, all, v.width, v.height, v.width);
    term_view_draw(&v, &grid, 0, &selection, &expected, NULL);
    assert(!memcmp(pixels, all, (size_t)v.width * v.height * 4));
    term_cache_free(&cache);
    free(all);
    free(before.cells);
    free(pixels);
    vt_free(&grid);
}

static void press(editor* ed, int code, int mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    editor_key(ed, &key);
}

static int sample(void* context, const char* path, char** data, size_t* length)
{
    if (!strcmp(path, "huge.c"))
    {
        *length = 10u << 20;
        *data = malloc(*length);
        memset(*data, 'x', *length);
    }
    else
    {
        *data = strdup(!strcmp(path, "demo.py") ? "if True:\r\n    pass\r\n" : "int f(\")\") {\n  return 1;\n}\n");
        *length = strlen(*data);
    }
    return 0;
}

static void ask(void* data)
{
    ++*(int*)data;
}

static void editing(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = sample};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "demo.py");
    assert(syntax_at(&ed.code, 0) == KEYWORD && syntax_at(&ed.code, 14) == KEYWORD);
    press(&ed, 107, 0);
    press(&ed, 28, 0);
    assert(!strcmp(ed.data, "if True:\r\n    \r\n    pass\r\n") && ed.change_count == 1);
    editor_undo(&ed);
    assert(ed.caret == 8 && !ed.dirty);
    press(&ed, 30, GUI_MOD_CTRL);
    press(&ed, 53, GUI_MOD_CTRL);
    assert(!strcmp(ed.data, "# if True:\r\n    # pass\r\n") && ed.change_count == 1);
    press(&ed, 53, GUI_MOD_CTRL);
    assert(!strcmp(ed.data, "if True:\r\n    pass\r\n"));
    editor_undo(&ed);
    assert(ed.data[0] == '#');
    int asks = 0;
    ed.ui.clipboard = (gui_clipboard){.context = &asks, .paste = ask};
    press(&ed, 47, GUI_MOD_CTRL);
    editor_open_tab(&ed, "test.cpp");
    press(&ed, 30, 0);
    assert(asks == 1 && ed.tab_count == 1);
    editor_paste(&ed, "ok", 2);
    assert(ed.tab_count == 2 && ed.tab == 1 && !strcmp(ed.path, "test.cpp") && ed.data[0] == 'a');
    assert(ed.code.lines == 1);
    editor_undo(&ed);
    size_t open = 5;
    assert(syntax_match(&ed.code, ed.data, ed.length, &open) == 9);
    press(&ed, 15, GUI_MOD_CTRL);
    assert(!ed.tab && !strncmp(ed.data, "ok", 2));
    editor_undo(&ed);
    assert(ed.data[0] == '#');
    editor_pointer_button(&ed, ed.width - 32, GUI_CONTENT_Y + 44, 0x110, 1);
    assert(ed.tab == 1 && !ed.dirty);
    press(&ed, 107, 0);
    size_t caret = ed.caret;
    press(&ed, 17, GUI_MOD_CTRL);
    assert(ed.tab_count == 1 && ed.dirty);
    press(&ed, 18, GUI_MOD_CTRL);
    press(&ed, 2, 0);
    assert(ed.tab_count == 2 && ed.caret == caret && !strcmp(ed.path, "test.cpp"));
    editor_request_quit(&ed);
    assert(!ed.quit && ed.dirty);
    editor_free(&ed);
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "huge.c");
    assert(ed.length == 10u << 20);
    press(&ed, 107, 0);
    assert(ed.caret == ed.length && ed.view_start >= ed.length - 8);
    press(&ed, 14, 0);
    assert(ed.code.scanned <= 1024);
    press(&ed, 102, 0);
    press(&ed, 28, 0);
    assert(ed.code.scanned < 2048 && ed.caret == 1 && ed.length == EDITOR_MAX_DOCUMENT);
    gui_canvas frame;
    uint32_t* pixels = calloc(560 * 432, 4);
    gui_canvas_init(&frame, pixels, 560, 432, 560);
    editor_draw(&ed, &frame);
    assert(ed.gutter && ed.text->content_height > 2 * gui_fontset_line_height(fonts));
    printf("10 MiB line, insertion scanned %zu bytes\n", ed.code.scanned);
    free(pixels);
    editor_free(&ed);
}

static void drawing_and_quit(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = sample};
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "test.cpp");
    for (int i = 0; i < 5; ++i)
    {
        press(&ed, 106, 0);
    }
    assert(ed.caret == 5);
    gui_canvas frame;
    uint32_t* pixels = calloc(560 * 432, 4);
    gui_canvas_init(&frame, pixels, 560, 432, 560);
    editor_draw(&ed, &frame);
    int y = ed.text->y + 10, x = ed.text->x;
    assert(pixels[y * 560 + x + 320] == OK_THEME_PAPER);
    assert(pixels[(y + gui_fontset_line_height(fonts) + 4) * 560 + x + 320] != OK_THEME_PAPER);
    int gutter = 0, brackets = 0;
    for (int row = y; row < y + gui_fontset_line_height(fonts); ++row)
    {
        for (int i = x + 5; i < x + ed.gutter; ++i)
        {
            gutter += pixels[row * 560 + i] != OK_THEME_PAPER;
        }
        for (int i = x + ed.gutter; i < x + 200; ++i)
        {
            brackets += pixels[row * 560 + i] == OK_THEME_GAMBOGE;
        }
    }
    assert(gutter && brackets);
    uint32_t* colored = malloc(560 * 432 * 4);
    memcpy(colored, pixels, 560 * 432 * 4);
    uint8_t* tags = ed.code.tags;
    ed.code.tags = NULL;
    editor_draw(&ed, &frame);
    ed.code.tags = tags;
    int differences = 0;
    for (int row = y; row < y + gui_fontset_line_height(fonts); ++row)
    {
        for (int i = x + ed.gutter + 8; i < x + ed.gutter + 24; ++i)
        {
            differences += colored[row * 560 + i] != pixels[row * 560 + i];
        }
    }
    assert(differences);
    free(colored);
    free(pixels);
    press(&ed, 30, 0);
    press(&ed, 20, GUI_MOD_CTRL);
    assert(ed.tab_count == 2 && !ed.dirty && !ed.path[0]);
    editor_request_quit(&ed);
    assert(!ed.tab && ed.dirty && ed.quit_armed && !ed.quit);
    press(&ed, 1, 0);
    press(&ed, 15, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    press(&ed, 48, 0);
    press(&ed, 16, GUI_MOD_CTRL);
    assert(ed.tab == 1 && ed.quit_armed && !ed.quit);
    ed.quit_shown = ed.quit_warning;
    press(&ed, 16, GUI_MOD_CTRL);
    assert(ed.tab_count == 1 && ed.quit_armed && ed.dirty && !ed.quit);
    press(&ed, 16, GUI_MOD_CTRL);
    assert(!ed.quit);
    ed.quit_shown = ed.quit_warning;
    press(&ed, 16, GUI_MOD_CTRL);
    assert(ed.quit);
    editor_free(&ed);
}

static void tokens(void)
{
    syntax s = {0};
    const char* paths[] = {"a.c", "b.cpp", "c.py", "d.sh", "e.lua", "f.json", "g.md", "h.ini"};
    const char* lines[] = {"int x;", "class X", "def f():", "if true", "local n", "true", "# Heading", "[Fonts]"};
    for (int i = 0; i < 8; ++i)
    {
        syntax_reset(&s, paths[i], lines[i], strlen(lines[i]));
        assert(s.language == (enum language)(i + 1) && syntax_at(&s, 0) == (i < 6 ? KEYWORD : HEADING));
    }
    const char* before = "ab\nint a;\n*/\nint b;\n";
    const char* after = "/*\nint a;\n*/\nint b;\n";
    syntax_reset(&s, "a.c", before, strlen(before));
    syntax_change(&s, after, strlen(after), 0, 2, 2);
    assert(s.lines == 3 && syntax_at(&s, 3) == COMMENT && syntax_at(&s, 13) == KEYWORD);
    syntax_change(&s, before, strlen(before), 0, 2, 2);
    assert(s.lines == 3 && syntax_at(&s, 3) == KEYWORD);
    char long_string[1031];
    memset(long_string, 'a', sizeof(long_string));
    memcpy(long_string, "\"\\\"", 3);
    syntax_reset(&s, "a.c", long_string, sizeof(long_string));
    long_string[1026] = 'z';
    syntax_change(&s, long_string, sizeof(long_string), 1026, 1, 1);
    assert(syntax_at(&s, 1026) == STRING_LITERAL);
    char word[8192];
    memset(word, 'x', sizeof(word));
    syntax_reset(&s, "a.c", word, sizeof(word) - 1);
    syntax_change(&s, word, sizeof(word), 0, 0, 1);
    assert(s.scanned <= 1024);
    size_t at = 0;
    syntax_reset(&s, "a.c", "([)]", 4);
    assert(syntax_match(&s, "([)]", 4, &at) == 4);
    free(s.tags);
}

static void terminal_press(struct terminal* t, int code, int mods)
{
    gui_key k;
    gui_key_translate(code, mods, 1, &k);
    key(t, &k);
}

static void receive(int fd, const char* text)
{
    char buffer[64];
    size_t n = strlen(text);
    struct pollfd p = {.fd = fd, .events = POLLIN};
    assert(n <= sizeof(buffer) && poll(&p, 1, 2000) == 1);
    assert(read(fd, buffer, n) == (ssize_t)n && !memcmp(buffer, text, n));
}

static void callbacks(const char* fonts)
{
    static struct terminal t;
    struct tab_set tabs = {.active = &t, .count = 1, .items = {&t}, .search = &t.search};
    t.tabs = &tabs;
    t.default_title = "Terminal";
    t.font_size = 14;
    t.mono = gui_chrome_open_app(&t.chrome, fonts, t.default_title, GUI_FACE_MONO, 14);
    assert(t.mono && !vt_init(&t.term, 80, 18));
    term_view_init(&t.view, &t.chrome, t.mono, 80, 18);
    tabs.width = t.view.width;
    tabs.height = t.view.height;
    assert(!term_search_init(&t.search, &t.view, &t.term, &t.select, &t.scrollback));
    t.picture.cells = calloc(80 * 18, sizeof(vt_cell));
    t.master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
    assert(t.master >= 0 && !grantpt(t.master) && !unlockpt(t.master));
    int slave = open(ptsname(t.master), O_RDWR | O_NOCTTY | O_CLOEXEC);
    struct termios raw;
    assert(slave >= 0 && !tcgetattr(slave, &raw));
    cfmakeraw(&raw);
    assert(!tcsetattr(slave, TCSANOW, &raw));
    char burst[4096];
    memset(burst, 'a', sizeof(burst));
    assert(write(slave, burst, sizeof(burst)) == sizeof(burst));
    struct pollfd p = {.fd = t.master, .events = POLLIN};
    assert(poll(&p, 1, 2000) == 1);
    tab_ready(&t, t.master, POLLIN);
    assert(t.term.bytes > 0 && t.term.bytes <= 2048 && t.pending_frame && !frames && interval == 16);
    terminal_press(&t, 45, 0);
    receive(slave, "x");
    assert(poll(&p, 1, 2000) == 1);
    tab_timer(&t);
    assert(frames == 1 && !interval);
    output(&t.term, "\033[?2026h");
    tab_ready(&t, t.master, POLLIN);
    tab_timer(&t);
    assert(t.pending_frame && frames == 1 && interval == 16);
    output(&t.term, "\033[?2026l");
    tab_timer(&t);
    assert(!t.pending_frame && frames == 2);
    output(&t.term, "\033[?1004h\033[?1006;1000h");
    t.chrome.focused = 0;
    focus(&t, 1);
    receive(slave, "\033[I");
    pointer_button(&t, GUI_CONTENT_X + TERM_PAD, TERM_HEADER + TERM_PAD, 0x110, 1);
    receive(slave, "\033[<0;1;1M");
    pointer_button(&t, GUI_CONTENT_X + TERM_PAD, TERM_HEADER + TERM_PAD, 0x110, 0);
    receive(slave, "\033[<0;1;1m");
    focus(&t, 0);
    receive(slave, "\033[O");
    output(&t.term, "\033[?2004h");
    paste(&t, "abc", 3, 0);
    receive(slave, "\033[200~abc\033[201~");
    output(&t.term, "\033c\033]8;;https://example.org\007A\033]8;;\007");
    tabs.mods = GUI_MOD_CTRL;
    pointer_button(&t, GUI_CONTENT_X + TERM_PAD, TERM_HEADER + TERM_PAD, 0x110, 1);
    assert(copies == 1 && !strcmp(copied, "https://example.org"));
    wheel(&t, 0, 0, -2);
    assert(t.font_size == 16 && t.term.cols < 80);
    struct winsize ws;
    assert(!ioctl(slave, TIOCGWINSZ, &ws) && ws.ws_col == t.term.cols && ws.ws_row == t.term.rows);
    tabs.mods = 0;
    const int confirm = GUI_MOD_CTRL | GUI_MOD_SHIFT;
    output(&t.term, "\033]52;c;aGVsbG8=\007");
    assert(t.term.clipboard_pending);
    terminal_press(&t, 21, confirm);
    assert(copies == 1);
    gui_canvas canvas;
    uint32_t* pixels = calloc((size_t)tabs.width * tabs.height, 4);
    gui_canvas_init(&canvas, pixels, tabs.width, tabs.height, tabs.width);
    output(&t.term, "\033]52;c;aGVsbG8=\007");
    draw(&t, &canvas);
    presented(&t, 1, 0);
    output(&t.term, "\033c\033]52;c;YQ==\007");
    terminal_press(&t, 21, confirm);
    assert(copies == 1);
    for (int i = 0; i < 2; ++i)
    {
        output(&t.term, "\033]52;c;aGVsbG8=\007");
        draw(&t, &canvas);
        presented(&t, i + 1, 0);
        assert(t.clip_shown);
        terminal_press(&t, i ? 21 : 1, i ? confirm : 0);
        assert(!t.term.clipboard_pending && copies == i + 1);
    }
    assert(!strcmp(copied, "hello"));
    free(pixels);
    t.child = getpid();
    close_request(&t);
    assert(t.asking);
    terminal_press(&t, 1, 0);
    assert(!t.asking);
    terminal_press(&t, 20, confirm);
    struct terminal* second = tabs.active;
    assert(tabs.count == 2 && second != &t && second->shell && second->child > 0);
    char cwd[512];
    assert(getcwd(cwd, sizeof(cwd)) && !strcmp(second->directory, cwd));
    p.fd = second->master;
    assert(poll(&p, 1, 3000) == 1 && tcgetpgrp(second->master) == second->child);
    terminal_press(&t, 15, GUI_MOD_CTRL);
    assert(tabs.active == &t);
    pointer_button(&t, GUI_CONTENT_X + tab_width(&tabs) + 1, TERM_HEADER + 1, 0x110, 1);
    assert(tabs.active == second);
    pointer_button(&t, GUI_CONTENT_X + tab_width(&tabs) + 1, TERM_HEADER + 1, 0x112, 1);
    assert(!second->asking && second->master < 0);
    if (second->child > 0)
    {
        int status;
        assert(waitpid(second->child, &status, 0) == second->child);
        second->child = -1;
    }
    tab_timer(&t);
    assert(tabs.count == 1 && tabs.active == &t);
    close(slave);
    term_cache_free(&tabs.cache);
    term_search_free(&t.search);
    free_tab(&t);
    gui_chrome_close(&t.chrome);
}

/* Additional captures can travel separately from the hosted build. */
static void replay(const char* raw, const char* screen)
{
    FILE* stream = fopen(raw, "rb");
    FILE* expected = fopen(screen, "r");
    static vt grid;
    assert(stream && expected && !vt_init(&grid, 44, 10));
    uint8_t buffer[257];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), stream)))
    {
        vt_write(&grid, buffer, n);
    }
    assert(!ferror(stream));
    for (int i = 0; i < 10; ++i)
    {
        char line[VT_ROW_BYTES + 2];
        assert(fgets(line, sizeof(line), expected));
        line[strcspn(line, "\r\n")] = 0;
        expect_row(&grid, i, line);
    }
    assert(fgetc(expected) == EOF && !ferror(expected));
    fclose(stream);
    fclose(expected);
    vt_free(&grid);
}

int main(int argc, char** argv)
{
    if (argc == 3)
    {
        replay(argv[1], argv[2]);
        return 0;
    }
    assert(argc == 2);
    setenv("OKGUI_TRACE", "0", 1);
    gui_fontset* mono = gui_open_mono_fonts(argv[1], 14);
    gui_fontset* ui = gui_open_ui_fonts(argv[1], 15);
    assert(mono && ui);
    recordings();
    protocols();
    frame_work(mono);
    callbacks(argv[1]);
    tokens();
    editing(ui);
    drawing_and_quit(ui);
    gui_fontset_close(mono);
    gui_fontset_close(ui);
    return 0;
}
