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
static char copied[512];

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
    gui_text_state state;
    assert(ed.recent_open && !editor_text_state(&ed, &state));
    press(&ed, 107, 0);
    assert(ed.recent_open && ed.recent_selected > 0);
    press(&ed, 15, 0);
    assert(!ed.recent_selected);
    press(&ed, 15, GUI_MOD_SHIFT);
    press(&ed, 20, 0);
    assert(!ed.recent_selected);
    press(&ed, 1, 0);
    assert(!ed.recent_open && ed.tab_count == 1);
    press(&ed, 18, GUI_MOD_CTRL);
    press(&ed, 28, 0);
    assert(ed.tab_count == 2 && ed.caret == caret && !strcmp(ed.path, "test.cpp"));
    editor_request_quit(&ed);
    assert(!ed.quit && ed.dirty);
    editor_free(&ed);
    assert(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "huge.c");
    assert(ed.code.tags);
    while (ed.code.next < ed.length)
    {
        editor_syntax_step(&ed);
    }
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
    press(&ed, 44, GUI_MOD_ALT);
    assert(ed.wrapped && ed.wrap.count > 100000);
    size_t tail = ed.wrap.breaks[ed.wrap.count - 1].at;
    press(&ed, 111, 0);
    assert(ed.wrap.breaks[ed.wrap.count - 1].at == tail - 1 && ed.code.scanned <= 2048);
    editor_undo(&ed);
    press(&ed, 107, GUI_MOD_CTRL);
    assert(ed.caret == ed.length && ed.view_start == tail && ed.text->offset > 0);
    editor_draw(&ed, &frame);
    press(&ed, 103, 0);
    assert(ed.caret < tail && ed.caret >= ed.wrap.breaks[ed.wrap.count - 2].at);
    press(&ed, 20, GUI_MOD_CTRL);
    assert(ed.wrapped && !ed.wrap.count);
    press(&ed, 15, GUI_MOD_CTRL);
    assert(ed.wrap.count > 100000 && ed.wrap.breaks[ed.wrap.count - 1].at == tail);
    press(&ed, 44, GUI_MOD_ALT);
    assert(!ed.wrapped && !ed.wrap.count);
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
    press(&ed, 32, GUI_MOD_ALT);
    editor_draw(&ed, &frame);
    assert(ed.dark && pixels[y * 560 + x + 320] == OK_THEME_DAI);
    int keyword = 0;
    for (int row = y; row < y + gui_fontset_line_height(fonts); ++row)
    {
        for (int i = x + ed.gutter; i < x + ed.gutter + 36; ++i)
        {
            keyword += pixels[row * 560 + i] == OK_THEME_CODE_KEYWORD_DARK;
        }
    }
    assert(keyword);
    press(&ed, 32, GUI_MOD_ALT);
    editor_draw(&ed, &frame);
    assert(!ed.dark && !memcmp(pixels, colored, 560 * 432 * 4));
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
    const char* multiline[] =
        {"/*\n(\n*/", "/*\n(\n*/", "'''\n(\n'''", "'open\n(\n'", "[[\n(\n]]", "\"(\"", "```\n(\n```", "; ("};
    for (int i = 0; i < 8; ++i)
    {
        const char* line = multiline[i];
        syntax_reset(&s, paths[i], line, strlen(line));
        size_t pos = strchr(line, '(') - line;
        assert(syntax_at(&s, pos) == (i < 2 || i == 7 ? COMMENT : STRING_LITERAL));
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

static void link_controls(void)
{
    static vt grid;
    assert(!vt_init(&grid, 80, 4));
    const char* bad[] =
        {"line\ncommand\n", "a\rb", "a\tb", "a\177", "a\302\205b", "a\233b", "a\342\200\250b", "a\342\200\256b"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i)
    {
        output(&grid, "\033]8;;good\007\033]8;;");
        output(&grid, bad[i]);
        output(&grid, "\033\\X");
        assert(!vt_link(&grid, grid.screen + i));
    }
    output(&grid, "\033]8;;good\007\033]8;;bad\033X\007X");
    assert(!vt_link(&grid, grid.screen + grid.x - 1));
    output(&grid, "\033]2;ok\177bad\302\205你好\007");
    assert(!strcmp(grid.title, "okbad你好"));
    output(&grid, "\033]7;file:///folder\ncommand\007");
    assert(!grid.directory[0]);
    static const char zero[] = "\033]8;;x\0cmd\007Y";
    vt_write(&grid, (const uint8_t*)zero, sizeof(zero) - 1);
    assert(!vt_link(&grid, grid.screen + grid.x - 1));
    output(&grid, "\033]8;;https://example.org/你好\007Z");
    assert(!strcmp(vt_link(&grid, grid.screen + grid.x - 1), "https://example.org/你好"));
    vt_free(&grid);
}

static void quiet(int fd)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    assert(!poll(&p, 1, 0));
}

enum drag_case
{
    OUTSIDE,
    CANCEL,
    BLUR,
    SWITCH,
    REPEATS,
    LOCAL,
    RESET,
    TRACKING,
    SATURATED,
    BACKPRESSURE
};

static void mouse_reports(enum drag_case which)
{
    static struct terminal t, other;
    t = (struct terminal){0};
    struct tab_set tabs = {.active = &t, .items = {&t}, .count = 1, .search = &t.search};
    t.tabs = &tabs;
    t.chrome.focused = 1;
    t.view = (term_view){.cell_width = 8, .cell_height = 16, .cols = 10, .rows = 3, .tab_height = 20};
    assert(!vt_init(&t.term, 10, 3));
    int fds[2];
    assert(!pipe2(fds, O_NONBLOCK | O_CLOEXEC));
    t.master = fds[1];
    int x = GUI_CONTENT_X + TERM_PAD, y = TERM_HEADER + 20 + TERM_PAD;
    output(&t.term, "\033[?1002;1006h");
    if (which == LOCAL)
    {
        tabs.mods = GUI_MOD_SHIFT;
        pointer_button(&t, x, y, 0x110, 1);
        tabs.mods = 0;
        pointer_button(&t, x, y, 0x110, 0);
        assert(!t.select.dragging);
        quiet(fds[0]);
    }
    else if (which == BACKPRESSURE || which == SATURATED)
    {
        output(&t.term, "\033[?1003h");
        char filler[4096] = {0};
        while (write(t.master, filler, sizeof(filler)) > 0)
        {
        }
        if (which == SATURATED)
        {
            pointer_button(&t, x, y, 0x110, 1);
            char* packet = calloc(QUEUE_LIMIT, 1);
            assert(packet && t.mouse_button);
            send_bytes(&t, packet, QUEUE_LIMIT - t.queue_length);
            free(packet);
            pointer_button(&t, x, y, 0x110, 0);
            const char* release = "\033[<0;1;1m";
            assert(
                t.queue_length >= strlen(release)
                && !memcmp(t.queue + t.queue_length - strlen(release), release, strlen(release))
            );
        }
        else
        {
            for (int i = 0; i < 1500; ++i)
            {
                pointer_motion(&t, x + (i % 10) * 8, y);
            }
            terminal_press(&t, 45, 0);
            assert(t.queue_length <= 4200 && t.queue_length && t.queue[t.queue_length - 1] == 'x');
        }
    }
    else
    {
        pointer_button(&t, x, y, 0x110, 1);
        receive(fds[0], "\033[<0;1;1M");
        if (which == OUTSIDE)
        {
            pointer_button(&t, x + 88, TERM_HEADER + 1, 0x110, 0);
            assert(!t.mouse_button);
            receive(fds[0], "\033[<0;10;1m");
            pointer_motion(&t, x + 8, y);
            quiet(fds[0]);
            pointer_button(&t, x, y, 0x111, 1);
            receive(fds[0], "\033[<2;1;1M");
            t.scrollback = 1;
            t.search.bar.mode = GUI_FIND;
            tabs.mods = GUI_MOD_SHIFT;
            pointer_button(&t, -6, y + 90, 0x111, 0);
            assert(!t.mouse_button);
            receive(fds[0], "\033[<2;1;3m");
        }
        else if (which == REPEATS)
        {
            for (int i = 0; i < 32; ++i)
            {
                pointer_motion(&t, x + 8 + i % 8, y + i % 16);
            }
            receive(fds[0], "\033[<32;2;1M");
            quiet(fds[0]);
            pointer_button(&t, x + 8, y, 0x110, 0);
            receive(fds[0], "\033[<0;2;1m");
            output(&t.term, "\033[?1003h");
            for (int i = 0; i < 32; ++i)
            {
                pointer_motion(&t, x + 8 + i % 8, y);
            }
            receive(fds[0], "\033[<35;2;1M");
            quiet(fds[0]);
            pointer_motion(&t, x + 16, y);
            receive(fds[0], "\033[<35;3;1M");
        }
        else if (which == TRACKING)
        {
            output(&t.term, "\033[?1003h");
            pointer_button(&t, x, y, 0x110, 0);
            receive(fds[0], "\033[<0;1;1m");
        }
        else if (which == RESET)
        {
            output(&t.term, "\033[?1002l\033[?1002h");
            pointer_motion(&t, x + 8, y);
            assert(!t.mouse_button);
            quiet(fds[0]);
        }
        else
        {
            if (which == CANCEL)
            {
                end_drag(&t);
            }
            if (which == BLUR)
            {
                focus(&t, 0);
            }
            if (which == SWITCH)
            {
                other.tabs = &tabs;
                other.default_title = "Terminal";
                activate(&other);
            }
            assert(!t.mouse_button);
            receive(fds[0], "\033[<0;1;1m");
            end_drag(&t);
            quiet(fds[0]);
        }
    }
    close(fds[0]);
    free_tab(&t);
}

static void missing_folder(int home)
{
    static struct terminal t;
    char cwd[512], line[1024] = {0};
    assert(getcwd(cwd, sizeof(cwd)));
    char* previous = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    assert(!setenv("HOME", home ? cwd : "/missing-home-for-wlterm", 1));
    gui_names_configure(GUI_NAMES_PLAIN, home ? GUI_LOCALE_EN : GUI_LOCALE_ZH);
    strcpy(t.directory, "/missing-folder-for-wlterm (deleted)");
    char* program[] = {"/bin/sh", "-c", "printf 'PWD=%s\\n' \"$PWD\"", NULL};
    assert(!vt_init(&t.term, 80, 18));
    t.child = spawn(&t, program);
    assert(t.child > 0);
    if (previous)
    {
        setenv("HOME", previous, 1);
        free(previous);
    }
    else
    {
        unsetenv("HOME");
    }
    int status;
    pid_t done;
    do
    {
        done = waitpid(t.child, &status, 0);
    } while (done < 0 && errno == EINTR);
    assert(done == t.child && WIFEXITED(status) && !WEXITSTATUS(status));
    size_t used = 0;
    for (;;)
    {
        ssize_t n = read(t.master, line + used, sizeof(line) - used - 1);
        if (n <= 0)
        {
            break;
        }
        used += (size_t)n;
    }
    const char* pwd = strstr(line, "PWD=");
    assert(pwd && pwd > line && pwd[-1] == '\n' && strchr(line, '\n') == pwd - 1);
    assert(strstr(line, home ? "home" : "根目录"));
    assert(!strncmp(pwd + 4, home ? cwd : "/", home ? strlen(cwd) : 1));
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    close(t.master);
    vt_free(&t.term);
}

static void link_question(const char* fonts, int mouse)
{
    static struct terminal t;
    t = (struct terminal){0};
    struct tab_set tabs = {.active = &t, .count = 1, .items = {&t}, .search = &t.search, .mods = GUI_MOD_CTRL};
    t.tabs = &tabs;
    t.default_title = "Terminal";
    t.mono = gui_chrome_open_app(&t.chrome, fonts, t.default_title, GUI_FACE_MONO, 14);
    assert(t.mono && !vt_init(&t.term, 80, 18));
    term_view_init(&t.view, &t.chrome, t.mono, 80, 18);
    assert(!term_search_init(&t.search, &t.view, &t.term, &t.select, &t.scrollback));
    int fds[2];
    assert(!pipe2(fds, O_NONBLOCK | O_CLOEXEC));
    t.master = fds[1];
    copies = 0;
    int x = GUI_CONTENT_X + TERM_PAD, y = TERM_HEADER + TERM_PAD;
    gui_canvas canvas;
    uint32_t* pixels = calloc((size_t)t.view.width * t.view.height, 4);
    gui_canvas_init(&canvas, pixels, t.view.width, t.view.height, t.view.width);
    char uri[512] = "https://example.org/";
    memset(uri + strlen(uri), 'W', sizeof(uri) - strlen(uri) - 1);
    if (mouse)
    {
        output(&t.term, "\033[?1002;1006h");
    }
    uint32_t digest = 0;
    for (int i = 0; i < 3; ++i)
    {
        gui_names_configure(GUI_NAMES_PLAIN, mouse ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        uri[510] = i ? 'B' : 'A';
        output(&t.term, "\r\033]8;;");
        output(&t.term, uri);
        output(&t.term, "\007X\033]8;;\007");
        if (i == 1)
        {
            terminal_press(&t, 50, GUI_MOD_CTRL | GUI_MOD_SHIFT);
            terminal_press(&t, 102, 0);
            assert(t.marking && t.select.from.col == 0 && t.select.to.col == 1);
            terminal_press(&t, 28, 0);
            assert(!t.marking);
        }
        else
        {
            pointer_button(&t, x, y, 0x110, 1);
            pointer_button(&t, x, y, 0x110, 0);
        }
        assert(!copies);
        quiet(fds[0]);
        if (i == 1)
        {
            gui_canvas clipped;
            gui_canvas_init(&clipped, pixels, t.view.width, TERM_HEADER + 96, t.view.width);
            assert(!draw_link(&t, &clipped));
            clipped = canvas;
            clipped.bounds = (gui_rect){0, 0, 12, 12};
            gui_canvas_unclip(&clipped);
            draw(&t, &clipped);
            presented(&t, 2, 0);
            assert(!t.link_shown);
        }
        draw(&t, &canvas);
        uint32_t next = gui_canvas_digest(&canvas);
        if (i == 1)
        {
            assert(next != digest);
        }
        digest = next;
        if (i != 1)
        {
            presented(&t, i + 1, 0);
        }
        if (i == 2)
        {
            /* Evict the link before the user confirms the snapshot. */
            for (int j = 0; j <= VT_LINKS; ++j)
            {
                output(&t.term, "\033]8;;different\007");
            }
        }
        terminal_press(&t, i ? 21 : 1, i ? GUI_MOD_CTRL | GUI_MOD_SHIFT : 0);
        assert(copies == (i == 2));
        quiet(fds[0]);
    }
    assert(!strcmp(copied, uri));
    output(&t.term, "\rabc中");
    terminal_press(&t, 50, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    terminal_press(&t, 105, 0);
    assert(t.marking && t.select.from.col == 3 && t.select.to.col == 5);
    key(&t, &(gui_key){.pressed = 2, .sym = GUI_KEY_ENTER});
    assert(t.marking && copies == 1);
    terminal_press(&t, 102, GUI_MOD_SHIFT);
    terminal_press(&t, 46, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    assert(!t.marking && !strcmp(copied, "abc中"));
    int prior = copies;
    key(&t, &(gui_key){.pressed = 2, .sym = GUI_KEY_CHAR, .mods = GUI_MOD_CTRL | GUI_MOD_SHIFT, .utf8 = "C"});
    assert(copies == prior);
    terminal_press(&t, 50, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    terminal_press(&t, 1, 0);
    quiet(fds[0]);
    assert(!t.marking && term_select_empty(&t.select));
    terminal_press(&t, 50, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    terminal_press(&t, 109, 0);
    terminal_press(&t, 107, 0);
    assert(t.point.col == t.term.cols - 1 && t.point.line == (long long)t.term.history_total + t.term.rows - 1);
    terminal_press(&t, 104, 0);
    assert(t.point.line >= (long long)t.term.history_total - t.term.history_count);
    focus(&t, 0);
    assert(!t.marking && term_select_empty(&t.select));
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    free(pixels);
    close(fds[0]);
    term_cache_free(&tabs.cache);
    term_search_free(&t.search);
    free_tab(&t);
    gui_chrome_close(&t.chrome);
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
    gui_damage initial = {0};
    term_view_damage(&t.view, &t.term, 0, &t.select, &t.picture, &initial);
    gui_canvas canvas;
    uint32_t* pixels = calloc((size_t)tabs.width * tabs.height, 4);
    gui_canvas_init(&canvas, pixels, tabs.width, tabs.height, tabs.width);
    draw(&t, &canvas);
    uint32_t empty = gui_canvas_digest(&canvas);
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
    draw(&t, &canvas);
    assert(gui_canvas_digest(&canvas) == empty);
    terminal_press(&t, 45, 0);
    receive(slave, "x");
    assert(poll(&p, 1, 2000) == 1);
    tab_timer(&t);
    assert(frames == 1 && !interval);
    draw(&t, &canvas);
    assert(gui_canvas_digest(&canvas) != empty);
    output(&t.term, "\033[?2026h");
    tab_ready(&t, t.master, POLLIN);
    tab_timer(&t);
    assert(t.pending_frame && frames == 1 && interval == 16);
    output(&t.term, "\033[?2026l");
    tab_timer(&t);
    assert(!t.pending_frame && frames == 2);
    output(&t.term, "\033[?2026hX");
    t.pending_frame = 1;
    for (int i = 0; i < 62; ++i)
    {
        tab_timer(&t);
        assert(t.pending_frame && t.term.synchronized);
    }
    tab_timer(&t);
    assert(!t.pending_frame && !t.term.synchronized);
    output(&t.term, "\033[20h");
    terminal_press(&t, 28, 0);
    receive(slave, "\r\n");
    output(&t.term, "\033[20l");
    output(&t.term, "\033[?1004h\033[?1006;1000h");
    t.chrome.focused = 0;
    focus(&t, 1);
    receive(slave, "\033[I");
    output(&t.term, "\033[5 q");
    t.pending_frame = 1;
    tab_timer(&t);
    assert(interval == 500 && !t.view.blink_off);
    tab_timer(&t);
    assert(t.picture.blink_off && !t.picture.cursor);
    output(&t.term, "\033[6 q");
    t.pending_frame = 1;
    schedule(&t, 16);
    assert(interval == 16);
    tab_timer(&t);
    assert(!interval && !t.view.blink_off && t.picture.cursor);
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
    assert(!copies);
    terminal_press(&t, 21, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    assert(!copies);
    wheel(&t, 0, 0, -2);
    assert(t.font_size == 16 && t.term.cols < 80);
    struct winsize ws;
    assert(!ioctl(slave, TIOCGWINSZ, &ws) && ws.ws_col == t.term.cols && ws.ws_row == t.term.rows);
    tabs.mods = 0;
    const int confirm = GUI_MOD_CTRL | GUI_MOD_SHIFT;
    output(&t.term, "\033]52;c;aGVsbG8=\007");
    assert(t.term.clipboard_pending);
    terminal_press(&t, 21, confirm);
    assert(!copies);
    gui_canvas_init(&canvas, pixels, tabs.width, tabs.height, tabs.width);
    output(&t.term, "\033]52;c;aGVsbG8=\007");
    canvas.bounds = (gui_rect){0, 0, 12, 12};
    gui_canvas_unclip(&canvas);
    draw(&t, &canvas);
    presented(&t, 1, 0);
    assert(!t.clip_shown);
    terminal_press(&t, 21, confirm);
    assert(!copies);
    gui_canvas_init(&canvas, pixels, tabs.width, tabs.height, tabs.width);
    output(&t.term, "\033]52;c;aGVsbG8=\007");
    draw(&t, &canvas);
    presented(&t, 1, 0);
    output(&t.term, "\033c\033]52;c;YQ==\007");
    terminal_press(&t, 21, confirm);
    assert(!copies);
    for (int i = 0; i < 2; ++i)
    {
        output(&t.term, "\033]52;c;aGVsbG8=\007");
        draw(&t, &canvas);
        presented(&t, i + 1, 0);
        assert(t.clip_shown);
        terminal_press(&t, i ? 21 : 1, i ? confirm : 0);
        assert(!t.term.clipboard_pending && copies == i);
    }
    assert(!strcmp(copied, "hello"));
    t.child = getpid();
    close_request(&t);
    assert(t.asking);
    canvas.bounds = (gui_rect){0, 0, 12, 12};
    gui_canvas_unclip(&canvas);
    draw(&t, &canvas);
    presented(&t, 3, 0);
    assert(!t.shown_warning);
    free(pixels);
    terminal_press(&t, 1, 0);
    assert(!t.asking);
    close_request(&t);
    terminal_press(&t, 28, 0);
    assert(!t.asking);
    quiet(slave);
    int original_size = t.font_size;
    terminal_press(&t, 13, GUI_MOD_CTRL);
    assert(t.font_size == original_size + 1);
    key(&t, &(gui_key){.pressed = 2, .mods = GUI_MOD_CTRL, .code = 13, .sym = GUI_KEY_CHAR, .utf8 = "="});
    assert(t.font_size == original_size + 1);
    terminal_press(&t, 12, GUI_MOD_CTRL);
    assert(t.font_size == original_size);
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
    link_controls();
    link_question(argv[1], 0);
    link_question(argv[1], 1);
    for (int i = OUTSIDE; i <= BACKPRESSURE; ++i)
    {
        mouse_reports(i);
    }
    missing_folder(1);
    missing_folder(0);
    tokens();
    editing(ui);
    drawing_and_quit(ui);
    gui_fontset_close(mono);
    gui_fontset_close(ui);
    return 0;
}
