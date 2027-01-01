#include "history.h"
#include "pairs.h"
#include "window.h"

#include <stdio.h>
#include <stdlib.h>

const game_info game = {"org.example.pairs", "Ink Pairs", "合并数字", 472, true};
static grid board, past[DEPTH];
static history logbook;
static int start_x, start_y;
static bool dragging;
static const int arrows[][2] = {{348, 288}, {436, 288}, {392, 245}, {392, 331}};

void cancel(void)
{
    dragging = false;
}

void new_game(uint32_t seed)
{
    board = start_pairs(seed);
    logbook = (history){0};
    cancel();
}

unsigned score(void)
{
    return board.score;
}

bool finished(void)
{
    return stuck(&board);
}

bool can_undo(void)
{
    return logbook.used > 0;
}

static bool move(enum direction d)
{
    grid old = board;
    if (!slide(&board, d))
    {
        return false;
    }
    remember(&logbook, past, &old, sizeof(old));
    return true;
}

bool key(int sym, int ch)
{
    cancel();
    if (ch == 'u')
    {
        return restore(&logbook, past, &board, sizeof(board));
    }
    if (sym == GUI_KEY_LEFT || ch == 'a')
    {
        return move(LEFT);
    }
    if (sym == GUI_KEY_RIGHT || ch == 'd')
    {
        return move(RIGHT);
    }
    if (sym == GUI_KEY_UP || ch == 'w')
    {
        return move(UP);
    }
    if (sym == GUI_KEY_DOWN || ch == 's')
    {
        return move(DOWN);
    }
    return false;
}

bool pointer(int x, int y, bool right, bool press)
{
    if (right)
    {
        return false;
    }
    if (press)
    {
        dragging = inside(x, y, BX, BY, BOARD, BOARD);
        start_x = x;
        start_y = y;
        for (int i = 0; i < 4; i++)
        {
            if (inside(x, y, arrows[i][0] - 19, arrows[i][1] - 19, 38, 38))
            {
                return move(i);
            }
        }
    }
    else if (dragging)
    {
        cancel();
        int dx = x - start_x, dy = y - start_y;
        if (abs(dx) < 12 && abs(dy) < 12)
        {
            return false;
        }
        return move(abs(dx) > abs(dy) ? (dx > 0 ? RIGHT : LEFT) : (dy > 0 ? DOWN : UP));
    }
    return false;
}

static void arrow(gui_canvas* c, int i)
{
    int x = arrows[i][0], y = arrows[i][1];
    int dx = (i == RIGHT) - (i == LEFT), dy = (i == DOWN) - (i == UP);
    gui_box_shadow(c, x - 19, y - 19, 38, 38, 6, 3, OK_THEME_SHADOW);
    gui_box(c, x - 19, y - 19, 38, 38, 6, OK_THEME_PAPER_HI, OK_THEME_INK, 1);
    gui_line(c, x - 8 * dx, y - 8 * dy, x + 8 * dx, y + 8 * dy, 2, OK_THEME_INK);
    for (int s = -1; s <= 1; s += 2)
    {
        gui_line(c, x + 8 * dx, y + 8 * dy, x + s * 8 * dy, y + s * 8 * dx, 2, OK_THEME_INK);
    }
}

void paint(gui_canvas* c)
{
    landscape(c);
    gui_box_shadow(c, BX - 4, BY - 4, 296, 296, 8, 3, OK_THEME_SHADOW);
    gui_fill_round(c, BX - 4, BY - 4, 296, 296, 8, OK_THEME_INK);
    unsigned high = 0;
    for (int i = 0; i < 16; i++)
    {
        int x = BX + 36 + 72 * (i % 4), y = BY + 36 + 72 * (i / 4);
        unsigned n = board.tile[i];
        if (n > high)
        {
            high = n;
        }
        uint32_t fill = !n        ? OK_THEME_DAI
                        : n == 2  ? OK_THEME_PAPER_HI
                        : n == 4  ? OK_THEME_AGED
                        : n == 8  ? OK_THEME_AGED_LINE
                        : n < 64  ? OK_THEME_GAMBOGE
                        : n < 256 ? OK_THEME_CINNABAR
                                  : OK_THEME_CODE_KEYWORD;
        gui_fill_round(c, x - 33, y - 33, 66, 66, 5, fill);
        if (!n)
        {
            continue;
        }
        char digits[16];
        snprintf(digits, sizeof(digits), "%u", n);
        label(c, n >= 10000 ? bold : large, x, y, digits, n < 64 ? OK_THEME_INK : OK_THEME_PAPER_HI);
        if (n >= 32)
        {
            gui_fill_round(c, x - 4, y + 21, 8, 2, 1, n >= 64 ? OK_THEME_PAPER_HI : OK_THEME_INK);
        }
        if (n >= 512)
        {
            gui_frame(c, x - 29, y - 29, 58, 58, 1, OK_THEME_GAMBOGE);
        }
    }
    label(c, normal, 392, 164, gui_text("Goal", "目标"), OK_THEME_MUTED);
    label(c, large, 392, 192, "2048", OK_THEME_INK);
    disc(c, 392, 288, 6, OK_THEME_CINNABAR);
    for (int i = 0; i < 4; i++)
    {
        arrow(c, i);
    }
    if (finished())
    {
        status(c, gui_text("No moves left. Undo or start again.", "无法移动，请撤销或重新开始。"), true);
    }
    else if (high >= 2048)
    {
        status(c, gui_text("Goal reached! Keep playing or press N.", "达到目标！继续游戏或按 N 开始新局。"), true);
    }
    else
    {
        status(
            c,
            gui_text(
                "Drag or use arrows to slide   ·   Match equal numbers",
                "拖动或使用方向键滑动   ·   合并相同数字"
            ),
            false
        );
    }
}
