#include "history.h"
#include "klondike.h"
#include "window.h"

#include <stdio.h>

enum
{
    CW = 64,
    CH = 70,
    TOP_Y = 62,
    ROW_Y = 142
};

const game_info game = {"org.example.klondike", "Klondike", "纸牌接龙", 564, true};
static table board, past[DEPTH];
static history logbook;
static int number = -1, focus, depth, source, count;
static bool invalid;

static void replay(void)
{
    board = deal(deals[number]);
    logbook = (history){0};
    focus = STOCK;
    source = -1;
    depth = 1;
    invalid = false;
}

void new_game(uint32_t seed)
{
    int next = seed % DEALS;
    number = next == number ? (next + 1) % DEALS : next;
    replay();
}

unsigned score(void)
{
    return card_score(&board);
}

bool finished(void)
{
    return collected(&board) == 52;
}

bool can_undo(void)
{
    return logbook.used > 0;
}

void cancel(void)
{
}

static int file_of(int i)
{
    return i >= COLUMN ? i - COLUMN : i >= BASE ? i + 1 : i;
}

static int x_at(int i)
{
    return 16 + 78 * file_of(i);
}

static int y_at(const pile* p, int pos)
{
    if (pos < p->hidden)
    {
        return ROW_Y + 3 * pos;
    }
    int visible = p->size - p->hidden;
    int room = FOOT - 8 - ROW_Y - CH - 3 * p->hidden;
    int step = visible <= 1 ? 18 : room / (visible - 1);
    return ROW_Y + 3 * p->hidden + (pos - p->hidden) * (step < 18 ? step : 18);
}

static bool play(int from, int n, int to)
{
    table old = board;
    if (from == STOCK ? draw_stock(&board) : transfer(&board, from, n, to))
    {
        remember(&logbook, past, &old, sizeof(old));
        source = -1;
        depth = 1;
        invalid = false;
    }
    else
    {
        invalid = true;
    }
    return true;
}

static bool activate(bool home)
{
    if (finished())
    {
        return false;
    }
    invalid = false;
    pile* p = &board.piles[focus];
    if (focus == STOCK)
    {
        return play(STOCK, 0, 0);
    }
    if (home)
    {
        if (!p->size || (focus >= BASE && focus < COLUMN))
        {
            return false;
        }
        return play(focus, 1, BASE + suit(top(p)));
    }
    if (source < 0)
    {
        if (!p->size)
        {
            return false;
        }
        source = focus;
        count = depth;
    }
    else if (source == focus)
    {
        source = -1;
    }
    else
    {
        return play(source, count, focus);
    }
    return true;
}

bool key(int sym, int ch)
{
    invalid = false;
    if (ch == 'r')
    {
        replay();
    }
    else if (ch == 'u')
    {
        source = -1;
        depth = 1;
        restore(&logbook, past, &board, sizeof(board));
    }
    else if (sym == GUI_KEY_ESCAPE)
    {
        source = -1;
    }
    else if (ch == 'd')
    {
        focus = STOCK;
        return activate(false);
    }
    else if (ch == 'f' || ch == ' ' || sym == GUI_KEY_ENTER)
    {
        return activate(ch == 'f');
    }
    else if (sym == GUI_KEY_LEFT || sym == GUI_KEY_RIGHT)
    {
        int first = focus < COLUMN ? 0 : COLUMN;
        int len = focus < COLUMN ? COLUMN : 7;
        focus = first + (focus - first + (sym == GUI_KEY_LEFT ? len - 1 : 1)) % len;
        depth = 1;
    }
    else if (sym == GUI_KEY_DOWN)
    {
        if (focus < COLUMN)
        {
            focus = COLUMN + file_of(focus);
        }
        else if (depth > 1)
        {
            depth--;
        }
    }
    else if (sym == GUI_KEY_UP && focus >= COLUMN)
    {
        pile* p = &board.piles[focus];
        if (source < 0 && depth < p->size - p->hidden)
        {
            depth++;
        }
        else
        {
            int col = file_of(focus);
            focus = col < 2 ? col : col == 2 ? WASTE : col - 1;
            depth = 1;
        }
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
    if (!right && inside(x, y, 264, 10, 90, 30))
    {
        return key(GUI_KEY_CHAR, 'r');
    }
    for (int i = 0; i < PILES; i++)
    {
        const pile* p = &board.piles[i];
        int bottom = i < COLUMN ? TOP_Y : p->size ? y_at(p, p->size - 1) : ROW_Y;
        int first = i < COLUMN ? TOP_Y : ROW_Y + 3 * p->hidden;
        if (!inside(x, y, x_at(i), first, CW, bottom + CH - first))
        {
            continue;
        }
        focus = i;
        depth = 1;
        if (i >= COLUMN && source < 0 && !right)
        {
            while (depth < p->size - p->hidden && y < y_at(p, p->size - depth))
            {
                depth++;
            }
        }
        return activate(right);
    }
    return key(GUI_KEY_ESCAPE, 0);
}

/* Suits alternate black and red in deck order. */
static void pip(gui_canvas* c, int x, int y, int s, int r, uint32_t color)
{
    if (s == 3)
    {
        for (int i = -r; i <= r; i++)
        {
            int w = (r - (i < 0 ? -i : i)) * 3 / 4;
            gui_fill(c, x - w, y + i, w * 2 + 1, 1, color);
        }
        return;
    }
    int half = r / 2;
    int dir = s == 1 ? 1 : -1;
    disc(c, x - half, y - dir * r / 4, half, color);
    disc(c, x + half, y - dir * r / 4, half, color);
    if (s == 2)
    {
        disc(c, x, y - half, half, color);
    }
    else
    {
        for (int i = 0; i <= r; i++)
        {
            int w = r - i;
            gui_fill(c, x - w, y + dir * (i - 1), 2 * w + 1, 1, color);
        }
    }
    if (s != 1)
    {
        gui_fill(c, x - 1, y, 3, r, color);
        gui_line(c, x - half, y + r, x + half, y + r, 2, color);
    }
}

static void card(gui_canvas* c, int x, int y, int value, bool back, bool exposed)
{
    static const char* ranks[] = {"A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"};
    gui_box(c, x, y, CW, CH, 5, back ? OK_THEME_CINNABAR : OK_THEME_PAPER_HI, OK_THEME_INK, 1);
    if (back)
    {
        gui_frame(c, x + 4, y + 4, CW - 8, CH - 8, 1, OK_THEME_AGED);
        if (exposed)
        {
            for (int i = 0; i < 4; i++)
            {
                int d = 6 + i * 5;
                gui_line(c, x + 32 - d, y + 35, x + 32, y + 35 - d, 1, OK_THEME_PAPER_HI);
                gui_line(c, x + 32, y + 35 - d, x + 32 + d, y + 35, 1, OK_THEME_PAPER_HI);
                gui_line(c, x + 32 + d, y + 35, x + 32, y + 35 + d, 1, OK_THEME_PAPER_HI);
                gui_line(c, x + 32, y + 35 + d, x + 32 - d, y + 35, 1, OK_THEME_PAPER_HI);
            }
        }
        return;
    }
    int s = suit(value);
    uint32_t color = s % 2 ? OK_THEME_CINNABAR : OK_THEME_INK;
    const char* text = ranks[rank(value) - 1];
    label(c, small, x + 12, y + 8, text, color);
    pip(c, x + 27, y + 8, s, 5, color);
    if (exposed)
    {
        pip(c, x + 32, y + 35, s, 13, color);
        label(c, small, x + 52, y + 60, text, color);
    }
}

void paint(gui_canvas* c)
{
    char text[48];
    button(c, 264, 10, 90, gui_text("Retry  R", "重玩  R"), false, true);
    gui_fill(c, 0, HEADER, game.width, FOOT - HEADER, OK_THEME_DAI);
    snprintf(text, sizeof(text), "#%03d", number + 1);
    label(c, bold, 204, 83, text, OK_THEME_PAPER_HI);
    snprintf(text, sizeof(text), "%d / 52", collected(&board));
    label(c, small, 204, 109, text, OK_THEME_AGED);
    for (int i = 0; i < PILES; i++)
    {
        const pile* p = &board.piles[i];
        int x = x_at(i), y = i < COLUMN ? TOP_Y : ROW_Y;
        gui_box(c, x, y, CW, CH, 5, OK_THEME_INK, OK_THEME_LINE_DARK, 1);
        if (!p->size)
        {
            if (i >= BASE && i < COLUMN)
            {
                pip(c, x + 32, y + 35, i - BASE, 13, (i - BASE) % 2 ? 0xff9881 : OK_THEME_SMOKE);
            }
            else
            {
                label(
                    c,
                    bold,
                    x + 32,
                    y + 35,
                    i == STOCK   ? gui_text("Flip", "翻牌")
                    : i == WASTE ? ""
                                 : "K",
                    OK_THEME_SMOKE
                );
            }
        }
        else
        {
            gui_box_shadow(c, x, y, CW, CH, 5, 3, OK_THEME_SHADOW);
            for (int j = i < COLUMN ? p->size - 1 : 0; j < p->size; j++)
            {
                if (i >= COLUMN)
                {
                    y = y_at(p, j);
                }
                card(c, x, y, p->cards[j], i == STOCK || j < p->hidden, j == p->size - 1);
            }
        }
        if (i == focus || i == source)
        {
            int n = i == source ? count : depth;
            int first = i >= COLUMN && p->size ? y_at(p, p->size - n) : y;
            gui_frame(
                c,
                x - 3,
                first - 3,
                CW + 6,
                y + CH - first + 6,
                3,
                i == source ? OK_THEME_CINNABAR : OK_THEME_GAMBOGE
            );
        }
    }
    if (finished())
    {
        status(c, gui_text("All four suits complete!", "四组纸牌全部完成！"), true);
    }
    else if (invalid)
    {
        status(
            c,
            gui_text(
                "Cannot move there   ·   Esc or click the source to cancel",
                "无法移动到这里   ·   按 Esc 或点击原位取消"
            ),
            false
        );
    }
    else if (source >= 0)
    {
        status(
            c,
            gui_text("Click destination or press Enter   ·   Esc cancels", "点击目标或按回车放下   ·   Esc 取消"),
            false
        );
    }
    else
    {
        status(
            c,
            gui_text(
                "Click or Enter to pick   ·   Arrows to move   ·   D draw   ·   F or right click to send up",
                "点击或回车选牌   ·   方向键移动   ·   D 翻牌   ·   F 或右键收牌"
            ),
            false
        );
    }
}
