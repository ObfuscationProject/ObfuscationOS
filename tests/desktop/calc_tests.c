#include "calc.h"

#include <errno.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(const char* text, int base, int degrees, const char* expected)
{
    calc_value value;
    char actual[CALC_SPACE] = "";
    calc_error error = calc_evaluate(text, base, degrees, NULL, &value);
    if (!error)
    {
        calc_format(value, base, 0, actual);
    }
    if (error || strcmp(actual, expected))
    {
        fprintf(stderr, "%s (base %d) got %s error %d, expected %s\n", text, base, actual, error, expected);
        abort();
    }
}

static void invalid(const char* text, int base, calc_error error)
{
    calc_value value = {.word = 42};
    assert(calc_evaluate(text, base, 0, NULL, &value) == error && value.word == 42);
}

static void expressions(void)
{
    check("0.1+0.2", 0, 0, "0.3");
    check("1/3*3", 0, 0, "1");
    check("1/3", 0, 0, "0.3333333333333333333333333333333333");
    check("1.0000000000000000000000000000000005", 0, 0, "1");
    check("1.0000000000000000000000000000000015", 0, 0, "1.000000000000000000000000000000002");
    check("1e33+1", 0, 0, "1000000000000000000000000000000001");
    check("-5.75 % 0.3", 0, 0, "-0.05");
    check("1e900%3", 0, 0, "1");
    check("2^3^2-(-2)^2", 0, 0, "508");
    check("-2^2+2^-3", 0, 0, "-3.875");
    check("9^.5", 0, 0, "3");
    check("（２．５＋４）×３－６÷２", 0, 0, "16.5");
    check("１２０％７＋２＾３", 0, 0, "9");
    check("sin(pi/2)+cos(pi)+tan(0)", 0, 0, "0");
    check("sin(pi)", 0, 0, "0");
    check("sin(pi+1e-20)", 0, 0, "-1e-20");
    check("cos(pi/2-1e-20)", 0, 0, "1e-20");
    check("tan(pi-1e-20)", 0, 0, "-1e-20");
    check("sin(-270)+cos(-180)+tan(-135)", 0, 1, "1");
    check("ln(1.00000000000000001)", 0, 0, "1e-17");
    check("log(0.99999999999999999)", 0, 0, "-4.34294481903252e-18");
    check("acos(0.99999999999999999999)", 0, 0, "1.4142135623731e-10");
    check("sin(1e100)", 0, 1, "-0.984807753012208");
    check("sin(30)+cos(60)+tan(45)", 0, 1, "2");
    check("asin(1)+acos(0)+atan(1)", 0, 1, "225");
    check("sqrt(4)+ln(e)+log(1000)", 0, 0, "6");
    check("sqrt(2)", 0, 0, "1.414213562373095048801688724209698");
    check("sqrt(2)^2", 0, 0, "2");
    check("sqrt(152415787532388367501905199875019052100)", 0, 0, "12345678901234567890");
    check("sqrt(0)+sqrt(1e-200)", 0, 0, "1e-100");
    check("sqrt(1e998)", 0, 0, "1e499");
    check("sqrt(4e-999)", 0, 0, "6.324555320336758663997787088865437e-500");
    invalid("sqrt(-1e999)", 0, CALC_DOMAIN);
    check("asin(0.9999999999999999)", 0, 1, "89.9999991897153");
    check("asin(-0.99999999999999999999)", 0, 1, "-89.9999999918972");
    check("asin(1)", 0, 1, "90");
    invalid("exp(1)", 0, CALC_SYNTAX);
    invalid("abs(-1)", 0, CALC_SYNTAX);
    check("not 0", 16, 0, "FFFFFFFFFFFFFFFF");
    check("FF and (A xor 8) or 1", 16, 0, "3");
    check("0x80 >> 4", 10, 0, "8");
    check("1 << 63", 10, 0, "9223372036854775808");
    check("18446744073709551615+1", 10, 0, "0");
    check("~0 >> 63", 10, 0, "1");
    check("１１１１ ＆ １０１０", 2, 0, "1010");
    check("77^7", 8, 0, "70");
    check("0x10 + 0b11 + 0o10", 10, 0, "27");
    invalid("1+", 0, CALC_INCOMPLETE);
    invalid("sqrt(", 0, CALC_INCOMPLETE);
    invalid("1/0", 0, CALC_ZERO);
    invalid("1%0", 10, CALC_ZERO);
    invalid("sqrt(-1)", 0, CALC_DOMAIN);
    invalid("asin(1.00000000000000000001)", 0, CALC_DOMAIN);
    invalid("tan(pi/2)", 0, CALC_DOMAIN);
    invalid("ln(0)", 0, CALC_DOMAIN);
    invalid("0^-2", 0, CALC_ZERO);
    invalid("1e999*10", 0, CALC_RANGE);
    invalid("1e-999/10", 0, CALC_RANGE);
    invalid("1,000", 0, CALC_SYNTAX);
    invalid("2 2", 0, CALC_SYNTAX);
    invalid("1e+", 0, CALC_NUMBER);
    invalid("ans", 0, CALC_NO_ANS);
    invalid("1<<64", 10, CALC_SHIFT);
    invalid("1>>-1", 10, CALC_SHIFT);
    invalid("18446744073709551616", 10, CALC_NUMBER);
    invalid("102", 2, CALC_NUMBER);
    invalid("8", 8, CALC_NUMBER);
    invalid("----------------------------------------------------------------------1", 0, CALC_DEPTH);
}

static void press(calculator* c, unsigned code, unsigned mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    calc_key(c, &key);
}

static void click(calculator* c, gui_widget* w)
{
    int x = w->x + w->width / 2, y = w->y + w->height / 2;
    calc_button(c, x, y, 0x110, 1);
    calc_button(c, x, y, 0x110, 0);
}

static int copied(void* user, const char* text, size_t n)
{
    assert(n < CALC_SPACE);
    memcpy(user, text, n);
    ((char*)user)[n] = 0;
    return 0;
}

static void ui(const char* dir, int zh)
{
    static calculator app;
    calculator* c = &app;
    gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
    gui_chrome chrome;
    gui_fontset* fonts = gui_chrome_open_app(&chrome, dir, "Calculator", GUI_FACE_UI, 14);
    assert(fonts && !calc_init(c, fonts, &chrome, zh ? 480 : 580, GUI_CONTENT_Y + (zh ? 360 : 390)));
    assert(c->list->empty_text && gui_focused(&c->ui) == c->entry);
    press(c, 15, GUI_MOD_SHIFT);
    assert(gui_focused(&c->ui) == c->keys[24]);
    press(c, 103, 0);
    press(c, 105, 0);
    assert(gui_focused(&c->ui) == c->keys[18]);
    press(c, 1, 0);
    char clipboard[CALC_SPACE] = "";
    c->ui.clipboard = (gui_clipboard){.copy = copied, .context = clipboard};
    click(c, c->keys[10]);
    click(c, c->keys[18]);
    click(c, c->keys[12]);
    click(c, c->keys[24]);
    assert(!strcmp(c->plain, "4") && !c->dirty && c->count == 1);
    calc_paste(c, "Ans*1000", 8);
    press(c, 28, 0);
    assert(!strcmp(c->display, "4,000") && !strcmp(c->entry->text, "Ans*1000"));
    click(c, c->copy);
    assert(!strcmp(clipboard, "4000"));
    calc_paste(c, "1/0", 3);
    press(c, 28, 0);
    assert(c->error == CALC_ZERO && !*c->plain && c->count == 2);
    click(c, c->keys[9]);
    calc_paste(c, "Ans+1", 5);
    press(c, 28, 0);
    assert(!strcmp(c->plain, "4001"));
    press(c, 103, 0);
    press(c, 103, 0);
    assert(!strcmp(c->plain, "4000") && !strcmp(c->entry->text, "Ans*1000"));
    calc_button(c, c->list->x + 8, c->list->y + 4, 0x110, 1);
    assert(!strcmp(c->plain, "4001"));
    int height = c->list->height;
    c->list->height = gui_row_height(&c->ui) + 10;
    calc_button(c, c->list->x + 8, c->list->y + c->list->height - 3, 0x110, 1);
    assert(!strcmp(c->plain, "4001") && c->list->selected == 0);
    c->list->height = height;
    click(c, c->keys[9]);
    click(c, c->angle);
    click(c, c->more);
    click(c, c->keys[0]);
    calc_paste(c, "30)", 3);
    press(c, 28, 0);
    assert(!strcmp(c->plain, "0.5"));
    press(c, 62, 0);
    calc_paste(c, "not 0", 5);
    press(c, 28, 0);
    const char* row = c->list->items[0];
    assert(strlen(c->plain) == 64 && strstr(row, "…"));
    assert(gui_text_width(fonts, row, strlen(row)) <= c->list->width - 12);
    press(c, 103, 0);
    assert(strlen(c->plain) == 64 && !strcmp(c->entry->text, "not 0"));
    calc_paste(c, "1111", 4);
    press(c, 28, 0);
    press(c, 62, 0);
    assert(!strcmp(c->plain, "17"));
    press(c, 62, 0);
    assert(!strcmp(c->plain, "15"));
    press(c, 62, 0);
    assert(!strcmp(c->plain, "F"));
    press(c, 62, 0);
    const char* wide = "２＋３";
    gui_text_edit edit = {.commit = wide, .commit_length = strlen(wide), .preedit = ""};
    calc_text(c, &edit);
    press(c, 28, 0);
    assert(!strcmp(c->plain, "5"));
    edit.prepared = 1;
    assert(gui_ui_text_reserve(&c->ui, &edit));
    calc_text(c, &edit);
    assert(!strcmp(c->entry->text, wide));
    press(c, 28, 0);
    edit.commit = "＋７";
    edit.commit_length = strlen(edit.commit);
    assert(gui_ui_text_reserve(&c->ui, &edit));
    calc_text(c, &edit);
    press(c, 28, 0);
    assert(!strcmp(c->plain, "12"));
    press(c, 103, 0);
    press(c, 103, 0);
    press(c, 14, 0);
    assert(c->dirty && !c->plain[0] && !strcmp(c->entry->text, "２＋"));
    press(c, 4, 0);
    press(c, 28, 0);
    assert(!strcmp(c->plain, "5"));
    press(c, 71, 0);
    press(c, 98, 0);
    press(c, 80, 0);
    press(c, 96, 0);
    assert(!strcmp(c->plain, "3.5"));
    for (int i = 0; i < CALC_HISTORY + 2; ++i)
    {
        press(c, 28, 0);
    }
    assert(c->count == CALC_HISTORY && c->list->item_count == CALC_HISTORY);
    press(c, 3, 0);
    assert(c->dirty && !strcmp(c->entry->text, "2"));
    char huge[GUI_ENTRY_LIMIT + 1];
    memset(huge, '9', sizeof(huge));
    calc_paste(c, huge, sizeof(huge));
    assert(c->error == CALC_LENGTH && !strcmp(c->entry->text, "2"));
    calc_paste(c, "1\0002", 3);
    assert(c->error == CALC_PASTE && !strcmp(c->entry->text, "2"));
    calc_paste(c, "1\302\2002", 4);
    assert(c->error == CALC_PASTE && !strcmp(c->entry->text, "2"));
    calc_close(c);
    calc_close(c);
    assert(c->warning && !c->quit && gui_focused(&c->ui) == c->copy);
    press(c, 15, GUI_MOD_SHIFT);
    assert(gui_focused(&c->ui) == c->paste);
    press(c, 28, 0);
    assert(!c->quit && c->warning);
    press(c, 105, 0);
    press(c, 28, 0);
    assert(!c->warning && gui_focused(&c->ui) == c->entry);
    calc_close(c);
    c->shown = c->warning;
    calc_close(c);
    assert(!c->quit);
    press(c, 1, 0);
    assert(!c->warning && !c->quit);
    press(c, 16, GUI_MOD_CTRL);
    c->shown = c->warning;
    press(c, 16, GUI_MOD_CTRL);
    assert(c->quit);
    gui_ui_free(&c->ui);
    gui_chrome_close(&chrome);
}

int main(int argc, char** argv)
{
    if (argc == 1)
    {
        char line[512], buf[CALC_SPACE];
        while (fgets(line, sizeof(line), stdin))
        {
            calc_value value;
            if (calc_evaluate(line, 0, 0, NULL, &value))
            {
                puts("error");
                continue;
            }
            calc_format(value, 0, 0, buf);
            puts(buf);
        }
        return 0;
    }
    expressions();
    ui(argv[1], 0);
    ui(argv[1], 1);
    puts("PASS calculator expressions and controls");
    return 0;
}
