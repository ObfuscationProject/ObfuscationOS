#include "mines.h"
#include "window.h"

#include <stdio.h>

const game_info game = {"org.example.mines", "Mines", "扫雷", 472, false};
static field board;
static int cursor;
static bool marking;

void new_game(uint32_t seed)
{
    board = (field){.seed = seed};
    cursor = CELLS / 2;
    marking = false;
}

unsigned score(void)
{
    return mine_score(&board);
}

bool finished(void)
{
    return board.lost || board.cleared == CELLS - MINES;
}

bool can_undo(void)
{
    return false;
}

void cancel(void)
{
}

bool key(int sym, int ch)
{
    if (sym == GUI_KEY_LEFT && cursor % SIDE)
    {
        cursor--;
    }
    else if (sym == GUI_KEY_RIGHT && cursor % SIDE < SIDE - 1)
    {
        cursor++;
    }
    else if (sym == GUI_KEY_UP && cursor >= SIDE)
    {
        cursor -= SIDE;
    }
    else if (sym == GUI_KEY_DOWN && cursor < CELLS - SIDE)
    {
        cursor += SIDE;
    }
    else if (ch == 'm')
    {
        marking = !marking;
    }
    else if (ch == 'f' || ch == ' ' || sym == GUI_KEY_ENTER)
    {
        return sweep(&board, cursor, ch == 'f' || marking);
    }
    else
    {
        return false;
    }
    return true;
}

bool pointer(int x, int y, bool right, bool press)
{
    if (!press)
    {
        return false;
    }
    if (inside(x, y, 328, 310, 128, 30))
    {
        return key(GUI_KEY_CHAR, 'm');
    }
    if (!inside(x, y, BX, BY, BOARD, BOARD))
    {
        return false;
    }
    cursor = (x - BX) / 32 + SIDE * ((y - BY) / 32);
    sweep(&board, cursor, right || marking);
    return true;
}

static void flag(gui_canvas* c, int x, int y)
{
    gui_line(c, x - 5, y - 9, x - 5, y + 8, 2, OK_THEME_INK);
    gui_line(c, x - 9, y + 8, x + 4, y + 8, 2, OK_THEME_INK);
    for (int i = 0; i < 11; i++)
    {
        gui_fill(c, x - 4, y - 9 + i, 13 - 2 * (i < 5 ? 5 - i : i - 5), 1, OK_THEME_CINNABAR);
    }
}

static void mine(gui_canvas* c, int x, int y, uint32_t color)
{
    gui_line(c, x - 9, y, x + 9, y, 2, color);
    gui_line(c, x, y - 9, x, y + 9, 2, color);
    gui_line(c, x - 6, y - 6, x + 6, y + 6, 2, color);
    gui_line(c, x + 6, y - 6, x - 6, y + 6, 2, color);
    disc(c, x, y, 7, color);
    disc(c, x - 2, y - 2, 2, OK_THEME_PAPER_HI);
}

void paint(gui_canvas* c)
{
    bool won = board.cleared == CELLS - MINES;
    landscape(c);
    gui_box_shadow(c, BX - 4, BY - 4, 296, 296, 6, 3, OK_THEME_SHADOW);
    gui_fill_round(c, BX - 4, BY - 4, 296, 296, 6, OK_THEME_DAI);
    for (int i = 0; i < CELLS; i++)
    {
        int x = BX + 16 + 32 * (i % SIDE), y = BY + 16 + 32 * (i / SIDE);
        const square* s = &board.board[i];
        if (!s->open && !(s->mine && board.lost))
        {
            gui_fill_round(c, x - 15, y - 15, 30, 30, 3, OK_THEME_AGED_LINE);
            gui_fill_round(c, x - 15, y - 15, 30, 27, 3, OK_THEME_PAPER_HI);
        }
        if (board.lost && s->mine)
        {
            mine(c, x, y, s->open ? OK_THEME_CINNABAR : OK_THEME_SMOKE);
        }
        else if (s->flag || (won && s->mine))
        {
            flag(c, x, y);
            if (board.lost)
            {
                gui_line(c, x - 9, y + 9, x + 9, y - 9, 2, OK_THEME_INK);
            }
        }
        else if (s->open && s->adjacent)
        {
            char n[] = {'0' + s->adjacent, 0};
            label(
                c,
                bold,
                x,
                y,
                n,
                s->adjacent == 1   ? OK_THEME_PAPER_HI
                : s->adjacent == 2 ? OK_THEME_GAMBOGE
                                   : 0xff9881
            );
        }
        if (i == cursor && !won && !board.lost)
        {
            gui_frame(c, x - 16, y - 16, 32, 32, 3, OK_THEME_CINNABAR);
        }
    }
    char left[16];
    snprintf(left, sizeof(left), "%d", won ? 0 : MINES - board.flags);
    flag(c, 370, 184);
    label(c, large, 409, 184, left, OK_THEME_INK);
    label(c, normal, 392, 213, gui_text("Flags left", "剩余标记"), OK_THEME_MUTED);
    gui_fill(c, 344, 240, 96, 1, OK_THEME_AGED_LINE);
    label(c, normal, 392, 272, gui_text("Right click / F", "右键 / F 标记"), OK_THEME_INK);
    button(c, 328, 310, 128, gui_text("Flag mode  M", "标记模式  M"), marking, true);
    if (won)
    {
        status(c, gui_text("Field clear!", "全部排除！"), true);
    }
    else if (board.lost)
    {
        status(c, gui_text("Mine hit. Press N to try again.", "踩到地雷，按 N 再试。"), true);
    }
    else
    {
        status(
            c,
            marking ? gui_text("Flag mode   ·   Click or Enter to mark", "标记模式   ·   点击或回车标记")
                    : gui_text(
                          "Click or Enter to open   ·   Arrows to move   ·   F to flag",
                          "点击或回车打开   ·   方向键移动   ·   F 标记"
                      ),
            false
        );
    }
}
