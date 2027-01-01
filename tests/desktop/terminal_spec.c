/* ECMA-48 section 8.3, DEC VT100/VT220 and XTerm Control Sequences (ctlseqs).
 * Coordinates in expected results are zero-based. A | ends a physical row. */
#include "../../apps/gui/terminal/select.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CSI "\033["
#define OSC "\033]"
#define ST "\033\\"
#define REGION CSI "2;3r"
#define ORIGIN REGION CSI "?6h"
#define EDGE "12345678"

static const struct example
{
    const char *name, *bytes, *screen;
    int x, y;
    const char* reply;
} examples[] = {
    {"DECSTBM IND", "a\r\nb\r\nc\r\nd" REGION CSI "3H\033D!", "a|c|!|d", 1, 2, ""},
    {"DECSTBM RI", "a\r\nb\r\nc\r\nd" REGION CSI "2H\033M!", "a|!|b|d", 1, 1, ""},
    {"DECOM CUP", ORIGIN CSI "9;2HX" CSI "HY", "|Y| X|", 1, 1, ""},
    {"DECOM VPA", ORIGIN CSI "2dX" CSI "1dY" CSI "?6l!", "!| Y|X|", 1, 0, ""},
    {"DECOM margins", CSI "?6h" REGION "X" CSI "3;3rY", "|XY||", 2, 1, ""},
    {"relative limits", REGION CSI "2H" CSI "99BX" CSI "99AY", "| Y|X|", 2, 1, ""},
    {"outside margins", REGION CSI "4;2H" CSI "L" CSI "MX", "||| X", 2, 3, ""},
    {"CNL CPL", REGION CSI "2;2H" CSI "9EX" CSI "9FY", "|Y|X|", 1, 1, ""},
    {"IL DL", "a\r\nb\r\nc\r\nd" REGION CSI "2;3H" CSI "LX" CSI "M", "a|b||d", 0, 1, ""},
    {"SU SD", "a\r\nb\r\nc\r\nd" REGION CSI "S" CSI "T", "a||c|d", 0, 0, ""},
    {"LNM", CSI "20hab\nx" CSI "20l\ny", "ab|x| y|", 2, 2, ""},
    {"pending SGR", EDGE CSI "31mX", EDGE "|X||", 1, 1, ""},
    {"pending BS", EDGE "\bX", "123456X8|||", 7, 0, ""},
    {"pending CHT", EDGE CSI "IX", "1234567X|||", 7, 0, ""},
    {"pending CPR", EDGE CSI "6nX", EDGE "|X||", 1, 1, CSI "1;8R"},
    {"pending DECSC", EDGE "\0337\r\0338X", EDGE "|X||", 1, 1, ""},
    {"DECAWM off", CSI "?7l" EDGE "x\314\201", "1234567x\314\201|||", 7, 0, ""},
    {"HTS TBC CBT", CSI "3g" CSI "3G\033H" CSI "6G\033H\r\tA\tB" CSI "2Z" CSI "g\r\tC", "  A  C|||", 6, 0, ""},
    {"IRM", "ab界d\r" CSI "4hX" CSI "4lY", "XYb界d|||", 2, 0, ""},
    {"DCH split", "a界b界c" CSI "3G" CSI "3P", "a  c|||", 2, 0, ""},
    {"ECH split", "a界b" CSI "3G" CSI "X", "a  b|||", 2, 0, ""},
    {"wide wrap", "1234567界\314\201", "1234567|界\314\201||", 2, 1, ""},
    {"REP marks", "e\314\201" CSI "2b", "e\314\201e\314\201e\314\201|||", 3, 0, ""},
    {"SCS SI SO", "\033)0\016lqk\017q\033(A#", "┌─┐q£|||", 5, 0, ""},
    {"SS2 SS3", "\033*0\033+A\033Nqq\033O##", "─q£#|||", 4, 0, ""},
    {"DECSC charset", "\033(0\0337\033(B\0338q", "─|||", 1, 0, ""},
    {"47 retained", "a" CSI "?47h\rX" CSI "?47l" CSI "?47h", "X|||", 1, 0, ""},
    {"1047 clear on exit", CSI "?47hX" CSI "?1047l" CSI "?47h", "|||", 1, 0, ""},
    {"1049 clear on entry", CSI "?47hX" CSI "?47l" CSI "?1049h", "|||", 1, 0, ""},
    {"separate saves", "a\0337b" CSI "?1049h\r\0337" CSI "?1049l\0338X", "aX|||", 2, 0, ""},
    {"1048 modes", ORIGIN CSI "?1048h" CSI "?6l" CSI "?1048l" CSI "H!", "|!||", 1, 1, ""},
    {"CPR DECXCPR", ORIGIN CSI "2;3H" CSI "6n" CSI "?6n", "|||", 2, 2, CSI "2;3R" CSI "?2;3R"},
    {"DSR DA", CSI "5n" CSI "c" CSI ">c" CSI ">1c", "|||", 0, 0, CSI "0n" CSI "?1;2c" CSI ">0;10;0c"},
    {"window size", CSI "18t", "|||", 0, 0, CSI "8;4;8t"},
    {"DECRQM",
     CSI "?2004h" CSI "?2004$p" CSI "4$p" CSI "?999$p",
     "|||",
     0,
     0,
     CSI "?2004;1$y" CSI "4;2$y" CSI "?999;0$y"},
    {"sync", CSI "?2026h" CSI "?2026$p" CSI "?2026l" CSI "?2026$p", "|||", 0, 0, CSI "?2026;1$y" CSI "?2026;2$y"},
    {"DECRQSS", CSI "5 q\033P$q q" ST REGION "\033P$qr" ST, "|||", 0, 0, "\033P1$r5 q" ST "\033P1$r2;3r" ST},
    {"CAN SUB", "a" CSI "2\030J\033Pab\032c", "aJc|||", 3, 0, ""},
    {"CSI ignore", "ab" CSI "2?J" CSI "1:2H" CSI "??25lX", "abX|||", 3, 0, ""},
    {"C0 in ESC", "a\033\r[2CB", "a B|||", 3, 0, ""},
    {"DCS BEL", "\033Pignored\007text" ST "X", "X|||", 1, 0, ""},
    {"DECRQSS rendition", CSI "1;4:3;31;48;2;1;2;3m\033P$qm" ST, "|||", 0, 0, "\033P1$r0;1;4:3;38;5;1;48;2;1;2;3m" ST},
    {"blink mode", CSI "3 q" CSI "?12$p" CSI "?12l" CSI "?12$p", "|||", 0, 0, CSI "?12;1$y" CSI "?12;2$y"},
    {"default colour", OSC "11;?" ST, "|||", 0, 0, OSC "11;rgb:1b1b/2020/3030" ST},
};

static void feed(vt* t, const char* s)
{
    vt_write(t, (const uint8_t*)s, strlen(s));
}

static int table(void)
{
    int failures = 0;
    for (size_t i = 0; i < sizeof(examples) / sizeof(*examples); ++i)
    {
        const struct example* e = examples + i;
        for (int split = 0; split < 2; ++split)
        {
            vt t;
            assert(!vt_init(&t, 8, 4));
            if (split)
            {
                for (const char* p = e->bytes; *p; ++p)
                {
                    vt_write(&t, (const uint8_t*)p, 1);
                }
            }
            else
            {
                feed(&t, e->bytes);
            }
            char text[4 * VT_ROW_BYTES], reply[sizeof(t.response) + 1];
            size_t n = 0;
            for (int y = 0; y < t.rows; ++y)
            {
                int count;
                if (y)
                {
                    text[n++] = '|';
                }
                n += vt_row_text(&t, 0, y, text + n, sizeof(text) - n, NULL, 0, &count);
            }
            reply[vt_take_response(&t, reply, sizeof(reply) - 1)] = 0;
            if (strcmp(text, e->screen) || t.x != e->x || t.y != e->y || strcmp(reply, e->reply) || !t.cursor_visible)
            {
                fprintf(stderr, "%s: [%s] (%d,%d), %zu reply bytes\n", e->name, text, t.x, t.y, strlen(reply));
                ++failures;
                vt_free(&t);
                break;
            }
            vt_free(&t);
        }
    }
    return failures;
}

static void rendition(void)
{
    vt t;
    assert(!vt_init(&t, 8, 4));
    /* Programs count columns. A step back never skips half of a glyph. */
    feed(&t, "a界b\b\b");
    assert(t.x == 2);
    feed(&t, CSI "D" CSI "D");
    assert(!t.x);
    feed(&t, CSI "C");
    assert(t.x == 1);
    /* Two repeated letters stay two cells, although the pair is a flag. */
    feed(
        &t,
        "\033c"
        "🇯" CSI "b"
    );
    assert(t.x == 4 && t.screen[2].codepoint == 0x1f1ef && !t.screen[0].marks[0]);
    /* A heart that grows in the last column moves down and pushes the row. */
    feed(
        &t,
        "\033c\nxy" CSI "4h" CSI "1;8H"
        "❤\xef\xb8\x8f"
    );
    assert(
        t.y == 1 && t.x == 2 && t.screen[8].width == 2 && t.screen[10].codepoint == 'x' && t.screen[11].codepoint == 'y'
    );
    static const char* erases[] = {CSI "2J", CSI "2K", CSI "X", CSI "P", CSI "@", CSI "4M", CSI "L", CSI "T", CSI "4S"};
    for (size_t i = 0; i < sizeof(erases) / sizeof(*erases); ++i)
    {
        feed(&t, "\033c" CSI "1;7;31;48:2::1:2:3m界\r");
        feed(&t, erases[i]);
        const vt_cell* blank = t.screen;
        assert(blank->width == 1 && blank->codepoint == ' ' && blank->bg == (VT_DIRECT | 0x010203));
        assert(!blank->attrs && !blank->link && !blank->marks[0]);
    }
    feed(&t, "\033c" CSI "31;mA" CSI "38;5;255;48;5;0;4:5;3;9mB" CSI "4:0;23;29;39;49mC");
    assert(t.screen[0].fg == VT_DEFAULT && t.screen[1].fg == 255 && !t.screen[1].bg);
    assert(t.screen[1].underline == 5 && t.screen[1].attrs == (VT_ITALIC | VT_STRIKE | VT_UNDERLINE));
    assert(!t.screen[2].attrs && t.screen[2].fg == VT_DEFAULT && t.screen[2].bg == VT_DEFAULT);
    for (int i = 0; i <= 6; ++i)
    {
        char seq[] = CSI "0 q";
        seq[2] = (char)('0' + i);
        feed(&t, seq);
        assert(t.cursor_shape == i);
    }
    feed(&t, CSI "7 q" CSI "?25l");
    assert(!t.cursor_visible && t.cursor_shape == 6);
    feed(&t, CSI "4h" CSI "?1;6h" CSI "!p");
    assert(t.cursor_visible && !t.insert_mode && !t.origin && !t.app_cursor);
    vt_free(&t);
}

static void input(void)
{
    static const struct
    {
        const char* mode;
        int button, motion, release;
        unsigned mods;
        const char* expected;
    } cases[] = {
        {"9", 0, 0, 0, 0, "\033[M !!"},
        {"9", 0, 0, 1, 0, ""},
        {"1000", 1, 0, 1, 0, "\033[M#!!"},
        {"1000", 0, 1, 0, 0, ""},
        {"1000;1006", 64, 0, 0, 0, CSI "<64;1;1M"},
        {"1002;1006", 1, 1, 0, GUI_MOD_CTRL, CSI "<49;1;1M"},
        {"1002;1006", 3, 1, 0, 0, ""},
        {"1003;1006", 3, 1, 0, 0, CSI "<35;1;1M"},
        {"1003;1006", 2, 0, 1, GUI_MOD_ALT, CSI "<10;1;1m"},
        {"1003;1006", 0, 0, 0, GUI_MOD_SHIFT, ""}
    };

    vt t;
    assert(!vt_init(&t, 8, 4));
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
    {
        feed(&t, "\033c" CSI "?");
        feed(&t, cases[i].mode);
        feed(&t, "h");
        char bytes[40];
        size_t n = vt_mouse(&t, 0, 0, cases[i].button, cases[i].motion, cases[i].release, cases[i].mods, bytes);
        assert(n == strlen(cases[i].expected) && !memcmp(bytes, cases[i].expected, n));
    }
    feed(&t, CSI "?1;2004;1004h");
    assert(t.app_cursor && t.focus_events && t.bracketed_paste);
    char key[16];
    assert(vt_key_bytes(&(gui_key){.sym = GUI_KEY_UP}, t.app_cursor, key) == 3 && !memcmp(key, "\033OA", 3));
    static const char data[] = "a\r\nb" CSI "201~\t";
    size_t n;
    char* paste = term_paste_bytes(data, sizeof(data) - 1, t.bracketed_paste, &n);
    const char* expected = CSI "200~a\rb[201~\t" CSI "201~";
    assert(paste && n == strlen(expected) && !memcmp(paste, expected, n));
    free(paste);
    feed(&t, CSI "?1;2004;1004l");
    assert(!t.app_cursor && !t.focus_events && !t.bracketed_paste);
    vt_free(&t);
}

static void limits(void)
{
    vt t;
    assert(!vt_init(&t, VT_MAX_COLS, VT_MAX_ROWS));
    feed(&t, OSC "0;A\177中\342\200\256" ST CSI "22;2t" OSC "2;next\007" CSI "23;2t");
    assert(!strcmp(t.title, "A中"));
    feed(&t, OSC "2;");
    for (int i = 0; i < 128; ++i)
    {
        feed(&t, "中");
    }
    feed(&t, ST);
    assert(strlen(t.title) == 126 && !strcmp(t.title + 123, "中"));
    feed(&t, OSC "52;c;?\007" OSC "52;c;AA==\007" OSC "52;c;G1s=\007" OSC "52;c;/w==\007" OSC "52;c;YR==\007");
    assert(!t.clipboard_pending && !t.response_length);
    for (int extra = 1; extra >= 0; --extra)
    {
        feed(&t, OSC "52;c;");
        for (int i = 0; i < VT_CLIPBOARD / 3 + extra; ++i)
        {
            feed(&t, "YWJj");
        }
        feed(&t, ST);
        assert(!!t.clipboard_pending == !extra);
    }
    feed(&t, OSC "52;c;YQ==\007");
    assert(t.clipboard_length == VT_CLIPBOARD && !strcmp(t.clipboard + VT_CLIPBOARD - 3, "abc"));
    vt_cell* storage = t.storage;
    feed(&t, OSC "2;");
    for (int i = 0; i < 65536; ++i)
    {
        feed(&t, "flood");
    }
    feed(&t, ST CSI "?25");
    for (int i = 0; i < 1024; ++i)
    {
        feed(&t, ";1");
    }
    feed(&t, "lX" CSI "999999999999b");
    assert(t.cursor_visible && !t.app_cursor && strlen(t.title) == 126 && t.storage == storage);
    assert(t.y * t.cols + t.x + t.wrap_pending == VT_REPEAT_LIMIT + 1);
    for (int i = 0; i < 1024; ++i)
    {
        feed(&t, CSI "6n");
    }
    assert(t.response_length <= sizeof(t.response) && t.response_length > sizeof(t.response) - 16);
    feed(&t, CSI "999999S" CSI "999999T" CSI "999999P" CSI "999999@");
    assert(t.history_count == t.rows && t.storage == storage);
    vt_free(&t);
}

static void resize(void)
{
    vt t;
    assert(!vt_init(&t, 8, 4));
    feed(&t, "ab界c\314\201def\0337ghi");
    assert(!vt_resize(&t, 4, 5));
    feed(&t, "\0338X");
    assert(t.y == 2 && t.x == 1 && t.screen[8].codepoint == 'X' && t.screen[4].marks[0] == 769);
    feed(&t, "\033c1\r\n2\r\n3\r\n4\r\n" EDGE CSI "?1049h" CSI "?7l" CSI "Hab界");
    assert(!t.history_count);
    assert(!vt_resize(&t, 3, 5) && t.screen[2].width == 1);
    assert(!vt_resize(&t, 8, 5));
    feed(&t, CSI "?1049l");
    assert(t.autowrap && t.wrap_pending && t.y == 4 && t.screen[0].codepoint == '1');
    feed(&t, "X");
    assert(t.history_count == 1 && t.screen[32].codepoint == 'X');
    feed(&t, CSI "3J");
    assert(!t.history_count && t.screen[32].codepoint == 'X');
    vt_free(&t);
}

/* Feed bounded PTY reads, returning the replies before the next read.
 * A zero length requests the final screen. */
static int session(void)
{
    vt t;
    assert(!vt_init(&t, 44, 10));
    unsigned n;
    while (scanf("%u", &n) == 1 && n)
    {
        uint8_t bytes[512];
        assert(n <= sizeof(bytes) && getchar() == '\n' && fread(bytes, 1, n, stdin) == n);
        vt_write(&t, bytes, n);
        char reply[VT_REPLIES];
        size_t size = vt_take_response(&t, reply, sizeof(reply));
        printf("%zu\n", size);
        fwrite(reply, 1, size, stdout);
        fflush(stdout);
    }
    for (int row = 0; row < t.rows; ++row)
    {
        char text[VT_ROW_BYTES];
        int count;
        vt_row_text(&t, 0, row, text, sizeof(text), NULL, 0, &count);
        puts(text);
    }
    vt_free(&t);
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "--pty"))
    {
        return session();
    }
    rendition();
    input();
    limits();
    resize();
    return table() != 0;
}
