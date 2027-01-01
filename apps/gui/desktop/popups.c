/* The launcher, the power menu, the confirmation and notices (desktop.h).
 * Popups are paper cards with a hard shadow on a transparent surface. */
#include "desktop.h"
#include "workspace.h"

#include <stdio.h>
#include <string.h>

#define SHADOW OK_THEME_SHADOW_WINDOW
#define PAD 16
#define CELL_WIDTH 112
#define CELL_HEIGHT 104
#define COLUMNS 3
#define PAGE (3 * COLUMNS)
#define TILE 60
#define ROW 38

static int middle(gui_fontset* fonts, int y, int height)
{
    return y + (height - gui_fontset_line_height(fonts)) / 2 + gui_fontset_ascent(fonts);
}

static void card(gui_canvas* canvas, uint32_t fill, uint32_t border)
{
    int width = canvas->width - SHADOW, height = canvas->height - SHADOW;
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, GUI_TRANSPARENT);
    gui_box_shadow(canvas, 0, 0, width, height, OK_THEME_RADIUS_WINDOW, SHADOW, OK_THEME_SHADOW);
    gui_box(canvas, 0, 0, width, height, OK_THEME_RADIUS_WINDOW, fill, border, OK_THEME_BORDER_WINDOW);
}

#include "inbox.h"

/* ---- launcher -------------------------------------------------------------------- */

static int menu_rows(const dk_menu* menu)
{
    int count = menu->count > PAGE ? PAGE : menu->count;
    return count ? (count + COLUMNS - 1) / COLUMNS : 1;
}

void dk_menu_size(const dk_menu* menu, int* width, int* height)
{
    *width = 2 * PAD + COLUMNS * CELL_WIDTH + SHADOW;
    *height = 2 * PAD + menu_rows(menu) * CELL_HEIGHT + SHADOW + (menu->count > PAGE ? ROW : 0);
}

int dk_menu_page(dk_menu* menu, int step)
{
    int next = menu->selected / PAGE + step;
    if (!step || next < 0 || next * PAGE >= menu->count)
    {
        return 0;
    }
    menu->selected = next * PAGE;
    return 1;
}

int dk_menu_pager(const dk_menu* menu, int x, int y)
{
    y -= PAD + menu_rows(menu) * CELL_HEIGHT;
    x -= PAD;
    if (menu->count <= PAGE || y < 0 || y >= ROW || x < 0 || x >= COLUMNS * CELL_WIDTH)
    {
        return 0;
    }
    return x < CELL_WIDTH ? -1 : x >= 2 * CELL_WIDTH ? 1 : 0;
}

int dk_menu_hit(const dk_menu* menu, int x, int y)
{
    x -= PAD;
    y -= PAD;
    if (x < 0 || y < 0 || y >= menu_rows(menu) * CELL_HEIGHT || x >= COLUMNS * CELL_WIDTH)
    {
        return -1;
    }
    int index = menu->selected / PAGE * PAGE + y / CELL_HEIGHT * COLUMNS + x / CELL_WIDTH;
    return index < menu->count ? index : -1;
}

static const char* program_name(void* context, int row)
{
    dk_menu* menu = context;
    return dk_entry_name(&menu->entries[row]);
}

int dk_menu_key(dk_menu* menu, const gui_key* key)
{
    int next = menu->selected;
    if (!key->pressed)
    {
        return 0;
    }
    if (key->sym != GUI_KEY_CHAR || key->utf8[0] != ' ')
    {
        int match = gui_prefix_key(&menu->prefix, key, next, menu->count, program_name, menu);
        if (match >= 0)
        {
            menu->selected = match;
        }
    }
    switch (key->sym)
    {
        case GUI_KEY_ESCAPE:
            return -1;
        case GUI_KEY_ENTER:
            return key->pressed == 1 && menu->selected < menu->count;
        case GUI_KEY_LEFT:
            --next;
            break;
        case GUI_KEY_RIGHT:
            ++next;
            break;
        case GUI_KEY_TAB:
            next = (next + ((key->mods & GUI_MOD_SHIFT) ? menu->count - 1 : 1)) % (menu->count ? menu->count : 1);
            break;
        case GUI_KEY_UP:
            next -= COLUMNS;
            break;
        case GUI_KEY_DOWN:
            next += COLUMNS;
            break;
        case GUI_KEY_PAGE_UP:
        case GUI_KEY_PAGE_DOWN:
            dk_menu_page(menu, key->sym == GUI_KEY_PAGE_UP ? -1 : 1);
            return 0;
        case GUI_KEY_HOME:
            next = 0;
            break;
        case GUI_KEY_END:
            next = menu->count - 1;
            break;
        case GUI_KEY_CHAR:
            return key->pressed == 1 && key->utf8[0] == ' ' && menu->selected < menu->count;
        default:
            return 0;
    }
    if (next >= 0 && next < menu->count)
    {
        menu->selected = next;
    }
    return 0;
}

static void picture(gui_canvas* canvas, const dk_entry* entry, int x, int y)
{
    unsigned side = entry->width > entry->height ? entry->width : entry->height;
    int w = (int)((entry->width * TILE + side - 1) / side);
    int h = (int)((entry->height * TILE + side - 1) / side);
    x += (TILE - w) / 2;
    y += (TILE - h) / 2;
    for (int j = 0; j < h; ++j)
    {
        for (int i = 0; i < w; ++i)
        {
            int dx = x + i, dy = y + j;
            if (dx < canvas->clip_x0 || dx >= canvas->clip_x1 || dy < canvas->clip_y0 || dy >= canvas->clip_y1)
            {
                continue;
            }
            uint32_t src = entry->pixels[(j * entry->height / h) * entry->width + i * entry->width / w];
            uint32_t* dest = &canvas->pixels[dy * canvas->stride + dx];
            unsigned alpha = 255 - (src >> 24);
            uint32_t rgb = src & 0x00ffffffu;
            for (int shift = 0; shift < 24; shift += 8)
            {
                rgb += (((*dest >> shift) & 255) * alpha / 255) << shift;
            }
            // That one colour means a hole.
            *dest = rgb == GUI_TRANSPARENT ? rgb ^ 1 : rgb;
        }
    }
}

void dk_menu_draw(const dk_menu* menu, const dk_fonts* fonts, gui_canvas* canvas)
{
    card(canvas, OK_THEME_PAPER, OK_THEME_INK);
    if (!menu->count)
    {
        const char* none = gui_text("No programs found. Esc to close.", "未找到程序。按 Esc 关闭。");
        gui_draw_text(
            canvas,
            fonts->ui,
            PAD + 8,
            middle(fonts->ui, PAD, CELL_HEIGHT),
            none,
            strlen(none),
            OK_THEME_MUTED
        );
    }
    int first = menu->selected / PAGE * PAGE;
    if (menu->count > PAGE)
    {
        char page[32];
        snprintf(page, sizeof(page), "%d / %d", first / PAGE + 1, (menu->count + PAGE - 1) / PAGE);
        const char* labels[] = {gui_text("← Previous", "← 上一页"), page, gui_text("Next →", "下一页 →")};
        int top = PAD + menu_rows(menu) * CELL_HEIGHT;
        for (int i = 0; i < COLUMNS; ++i)
        {
            const char* label = labels[i];
            int x = PAD + i * CELL_WIDTH;
            int active = i == 0 ? first > 0 : i == 2 && first + PAGE < menu->count;
            if (active)
            {
                gui_fill_round(canvas, x, top + 3, CELL_WIDTH, ROW - 6, OK_THEME_RADIUS_WINDOW, OK_THEME_AGED);
            }
            int inset = (CELL_WIDTH - gui_text_width(fonts->small, label, strlen(label))) / 2;
            gui_draw_text(
                canvas,
                fonts->small,
                x + inset,
                middle(fonts->small, top, ROW),
                label,
                strlen(label),
                active ? OK_THEME_INK : OK_THEME_MUTED
            );
        }
    }
    for (int index = first; index < menu->count && index < first + PAGE; ++index)
    {
        const dk_entry* entry = &menu->entries[index];
        int x = PAD + index % COLUMNS * CELL_WIDTH, y = PAD + (index - first) / COLUMNS * CELL_HEIGHT;
        const char* name = dk_entry_name(entry);
        if (index == menu->selected)
        {
            gui_box(
                canvas,
                x + 4,
                y + 2,
                CELL_WIDTH - 8,
                CELL_HEIGHT - 4,
                OK_THEME_RADIUS_WINDOW,
                OK_THEME_AGED,
                OK_THEME_CINNABAR,
                OK_THEME_BORDER_FOCUS
            );
        }
        int left = x + (CELL_WIDTH - TILE) / 2;
        if (entry->pixels)
        {
            picture(canvas, entry, left, y + 10);
        }
        else
        {
            gui_icon_tile(canvas, gui_icon_find(entry->icon), left, y + 10, TILE);
        }
        int width = gui_text_width(fonts->small, name, strlen(name));
        dk_draw_cut(
            canvas,
            fonts->small,
            width < CELL_WIDTH - 12 ? x + (CELL_WIDTH - width) / 2 : x + 6,
            middle(fonts->small, y + 74, 24),
            CELL_WIDTH - 12,
            name,
            OK_THEME_TEXT
        );
    }
}

/* ---- power menu --------------------------------------------------------------------- */

static const char* const power_icons[DK_POWERS] = {"lockscreen", "logout", "restart", "shutdown"};

static const char* power_label(int what)
{
    switch (what)
    {
        case DK_LOCK:
            return gui_text("Lock", "锁屏");
        case DK_LOGOUT:
            return gui_text("Log out", "注销");
        case DK_RESTART:
            return gui_text("Restart", "重启");
        default:
            return gui_text("Shut down", "关机");
    }
}

void dk_power_size(int* width, int* height)
{
    *width = 180 + SHADOW;
    *height = 16 + DK_POWERS * ROW + SHADOW;
}

int dk_power_hit(int x, int y)
{
    return x >= 8 && x < 172 && y >= 8 && y < 8 + DK_POWERS * ROW ? (y - 8) / ROW : -1;
}

static const char* power_name(void* context, int row)
{
    (void)context;
    return power_label(row);
}

int dk_power_key(dk_powermenu* menu, const gui_key* key)
{
    if (!key->pressed)
    {
        return 0;
    }
    int match = gui_prefix_key(&menu->prefix, key, menu->selected, DK_POWERS, power_name, NULL);
    if (match >= 0)
    {
        menu->selected = match;
        return 0;
    }
    switch (key->sym)
    {
        case GUI_KEY_ESCAPE:
            return -1;
        case GUI_KEY_ENTER:
            return key->pressed == 1;
        case GUI_KEY_CHAR:
            return key->pressed == 1 && key->utf8[0] == ' ';
        case GUI_KEY_HOME:
        case GUI_KEY_PAGE_UP:
            menu->selected = 0;
            break;
        case GUI_KEY_END:
        case GUI_KEY_PAGE_DOWN:
            menu->selected = DK_POWERS - 1;
            break;
        case GUI_KEY_UP:
            menu->selected = (menu->selected + DK_POWERS - 1) % DK_POWERS;
            break;
        case GUI_KEY_DOWN:
            menu->selected = (menu->selected + 1) % DK_POWERS;
            break;
        case GUI_KEY_TAB:
            menu->selected = (menu->selected + ((key->mods & GUI_MOD_SHIFT) ? DK_POWERS - 1 : 1)) % DK_POWERS;
            break;
        default:
            break;
    }
    return 0;
}

void dk_power_draw(const dk_powermenu* menu, const dk_fonts* fonts, gui_canvas* canvas)
{
    card(canvas, OK_THEME_PAPER, OK_THEME_INK);
    for (int index = 0; index < DK_POWERS; ++index)
    {
        int y = 8 + index * ROW;
        const char* label = power_label(index);
        if (index == menu->selected)
        {
            gui_box(
                canvas,
                8,
                y + 1,
                164,
                ROW - 2,
                OK_THEME_RADIUS_CONTROL,
                OK_THEME_AGED,
                OK_THEME_CINNABAR,
                OK_THEME_BORDER_FOCUS
            );
        }
        gui_icon_draw(
            canvas,
            gui_icon_find(power_icons[index]),
            20,
            y + (ROW - 20) / 2,
            20,
            OK_THEME_TEXT,
            OK_THEME_CINNABAR
        );
        gui_draw_text(canvas, fonts->ui, 52, middle(fonts->ui, y, ROW), label, strlen(label), OK_THEME_TEXT);
    }
}

/* ---- confirmation ---------------------------------------------------------------------- */

#define CONFIRM_WIDTH 380
#define CONFIRM_HEIGHT 172

enum dk_leave dk_leave_policy(int windows, int processes, uint64_t now, uint64_t deadline)
{
    if (!windows && processes <= 0)
    {
        return processes == 0 ? DK_PROCEED : DK_OFFER_FORCE;
    }
    return now < deadline ? DK_WAIT : DK_OFFER_FORCE;
}

static const char* affirmative(const dk_confirm* confirm)
{
    if (confirm->windows == -2)
    {
        return gui_text("Force exit", "强制退出");
    }
    if (confirm->windows)
    {
        return gui_text("Ask to close", "请求关闭");
    }
    return power_label((int)confirm->what);
}

void dk_confirm_size(int* width, int* height)
{
    *width = CONFIRM_WIDTH + SHADOW;
    *height = CONFIRM_HEIGHT + SHADOW;
}

static void answer_no(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    ((dk_confirm*)user)->answer = -1;
}

static void answer_yes(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    ((dk_confirm*)user)->answer = 1;
}

int dk_confirm_open(dk_confirm* confirm, const dk_fonts* fonts, enum dk_power what, int windows)
{
    memset(confirm, 0, sizeof(*confirm));
    confirm->what = what;
    confirm->windows = windows;
    gui_ui_init(&confirm->ui, fonts->ui);
    confirm->ui.bold = fonts->bold;
    const int y = CONFIRM_HEIGHT - 24 - 38;
    gui_widget* no = gui_button(
        &confirm->ui,
        CONFIRM_WIDTH - 24 - 2 * 120 - 12,
        y,
        120,
        38,
        gui_text("Cancel", "取消"),
        answer_no,
        confirm
    );
    gui_widget* yes =
        gui_button(&confirm->ui, CONFIRM_WIDTH - 24 - 120, y, 120, 38, affirmative(confirm), answer_yes, confirm);
    if (!no || !yes)
    {
        return -1;
    }
    yes->primary = 1;
    /* Enter alone must not end the session. */
    gui_focus(&confirm->ui, no);
    return 0;
}

void dk_confirm_close(dk_confirm* confirm)
{
    gui_ui_free(&confirm->ui);
}

void dk_confirm_key(dk_confirm* confirm, const gui_key* key)
{
    if (confirm->windows == -2 && (!confirm->presented || key->pressed > 1) && key->sym != GUI_KEY_ESCAPE)
    {
        return;
    }
    if (key->pressed && key->sym == GUI_KEY_ESCAPE)
    {
        confirm->answer = -1;
    }
    else if (key->pressed && (key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_RIGHT))
    {
        gui_focus(&confirm->ui, &confirm->ui.widgets[key->sym == GUI_KEY_RIGHT]);
    }
    else
    {
        gui_ui_key(&confirm->ui, key);
    }
}

void dk_confirm_button(dk_confirm* confirm, int x, int y, uint32_t button, int pressed)
{
    if (confirm->windows != -2 || confirm->presented)
    {
        gui_ui_pointer_button(&confirm->ui, x, y, button, pressed);
    }
}

void dk_confirm_draw(dk_confirm* confirm, const dk_fonts* fonts, gui_canvas* canvas)
{
    const char* title = confirm->what == DK_LOGOUT    ? gui_text("Log out?", "要注销吗？")
                        : confirm->what == DK_RESTART ? gui_text("Restart?", "要重启吗？")
                                                      : gui_text("Shut down?", "要关机吗？");
    char body[160];
    if (confirm->windows == -2)
    {
        snprintf(body, sizeof(body), "%s", gui_text("Force exit loses unsaved work.", "强制退出会丢失未保存的内容。"));
    }
    else if (confirm->windows < 0)
    {
        snprintf(
            body,
            sizeof(body),
            "%s",
            gui_text("Check for open windows. Save your work.", "请检查打开的窗口，保存好文件。")
        );
    }
    else if (!confirm->windows)
    {
        snprintf(
            body,
            sizeof(body),
            "%s",
            gui_text("Apps may still be running. Save your work.", "可能还有程序在运行，请先保存文件。")
        );
    }
    else if (gui_names_locale() == GUI_LOCALE_ZH)
    {
        snprintf(body, sizeof(body), "有 %d 个窗口开着，请保存工作。", confirm->windows);
    }
    else
    {
        snprintf(
            body,
            sizeof(body),
            "%d window%s open. Save your work.",
            confirm->windows,
            confirm->windows == 1 ? " is" : "s are"
        );
    }
    card(canvas, OK_THEME_PAPER, OK_THEME_INK);
    gui_icon_draw(canvas, gui_icon_find(power_icons[confirm->what]), 24, 24, 28, OK_THEME_TEXT, OK_THEME_CINNABAR);
    gui_draw_text(canvas, fonts->heading, 64, middle(fonts->heading, 24, 28), title, strlen(title), OK_THEME_TEXT);
    gui_draw_text(canvas, fonts->ui, 24, middle(fonts->ui, 66, 24), body, strlen(body), OK_THEME_MUTED);
    /* The language may have changed since the question was opened. */
    gui_set_text(&confirm->ui.widgets[0], gui_text("Cancel", "取消"));
    gui_set_text(&confirm->ui.widgets[1], affirmative(confirm));
    gui_ui_draw(&confirm->ui, canvas);
}

/* ---- notices ------------------------------------------------------------------------------ */

#define NOTICE_WIDTH 300
#define NOTICE_TEXT (NOTICE_WIDTH - 52 - 14)
#define LINE 20

/* The bytes of `text` that fit a line, broken after a space or, in CJK text,
 * anywhere. */
static size_t fit(gui_fontset* fonts, const char* text)
{
    size_t length = strlen(text), best = 0;
    if (gui_text_width(fonts, text, length) <= NOTICE_TEXT)
    {
        return length;
    }
    for (size_t at = 0; at < length;)
    {
        uint32_t codepoint;
        gui_utf8_next(text + at, length - at, &codepoint);
        size_t next = gui_cluster_next(text, length, at);
        if (gui_text_width(fonts, text, next) > NOTICE_TEXT)
        {
            return best ? best : at ? at : next;
        }
        if (codepoint == ' ' || codepoint >= 0x2e80)
        {
            best = next;
        }
        at = next;
    }
    return length;
}

static int notice_lines(const dk_notice* notice, const dk_fonts* fonts)
{
    int lines = 0;
    for (const char* at = notice->body; *at && lines < 4; ++lines)
    {
        at += fit(fonts->small, at);
    }
    return lines;
}

enum dk_action dk_notice_hit(int x, int y)
{
    if (y < 64 || y >= 94)
    {
        return DK_NONE;
    }
    return x >= 52 && x < 152 ? DK_DISMISS : x >= 160 && x < 286 ? DK_REOPEN : DK_NONE;
}

static void action(gui_canvas* canvas, gui_fontset* font, int x, int width, const char* label, int pressed)
{
    int left = x + (width - gui_text_width(font, label, strlen(label))) / 2;
    gui_fill_round(canvas, x, 64, width, 30, OK_THEME_RADIUS_CONTROL, pressed ? OK_THEME_GAMBOGE : OK_THEME_LINE_DARK);
    gui_draw_text(
        canvas,
        font,
        left,
        middle(font, 64, 30),
        label,
        strlen(label),
        pressed ? OK_THEME_INK : OK_THEME_PAPER
    );
}

void dk_notice_size(const dk_notice* notice, const dk_fonts* fonts, int* width, int* height)
{
    int lines = notice_lines(notice, fonts);
    *width = NOTICE_WIDTH + SHADOW;
    *height = (notice->fault || notice->review ? 106 : 12 + 24 + lines * LINE + 12) + SHADOW;
}

void dk_notice_draw(const dk_notice* notice, const dk_fonts* fonts, gui_canvas* canvas)
{
    const int seal = OK_THEME_SEAL_SIZE;
    card(canvas, OK_THEME_DAI, OK_THEME_LINE_DARK);
    gui_fill_round(canvas, 12, 12, seal, seal, 5, OK_THEME_CINNABAR);
    gui_seal(canvas, fonts->seal_large, 12, 12, seal, "哄", OK_THEME_PAPER);
    dk_draw_cut(canvas, fonts->bold, 52, middle(fonts->bold, 12, 24), NOTICE_TEXT, notice->title, OK_THEME_PAPER);
    if (notice->review)
    {
        action(canvas, fonts->ui, 52, 100, gui_text("Eject", "弹出"), notice->pressed == DK_DISMISS);
        action(canvas, fonts->ui, 160, 126, gui_text("Open", "打开"), notice->pressed == DK_REOPEN);
    }
    else if (notice->fault)
    {
        action(canvas, fonts->ui, 52, 100, gui_text("Close", "关闭"), notice->pressed == DK_DISMISS);
        action(canvas, fonts->ui, 160, 126, gui_text("Open again", "重新打开"), notice->pressed == DK_REOPEN);
    }
    const char* at = notice->body;
    for (int line = 0; *at && line < 4; ++line)
    {
        size_t length = fit(fonts->small, at);
        gui_draw_text(
            canvas,
            fonts->small,
            52,
            middle(fonts->small, 36 + line * LINE, LINE),
            at,
            length,
            OK_THEME_NOTE_TEXT
        );
        at += length;
    }
}

int dk_volume_hit(int x, int y)
{
    if (y >= 42 && y < 76 && x >= 12 && x <= 224)
    {
        return x <= 18 ? 0 : x >= 218 ? 100 : (x - 18) / 2;
    }
    if (y >= 8 && y < 40 && x >= 130 && x < 220)
    {
        return -2;
    }
    return -1;
}

void dk_volume_draw(int volume, int muted, const dk_fonts* fonts, gui_canvas* canvas)
{
    card(canvas, OK_THEME_PAPER, OK_THEME_INK);
    char label[48];
    snprintf(label, sizeof label, "%s  %d%%", gui_text("Volume", "音量"), volume);
    gui_draw_text(canvas, fonts->bold, 16, middle(fonts->bold, 8, 32), label, strlen(label), OK_THEME_TEXT);
    const char* action = muted ? gui_text("Unmute", "取消静音") : gui_text("Mute", "静音");
    gui_fill_round(canvas, 130, 8, 90, 32, 4, OK_THEME_DAI);
    gui_draw_text(
        canvas,
        fonts->ui,
        175 - gui_text_width(fonts->ui, action, strlen(action)) / 2,
        middle(fonts->ui, 8, 32),
        action,
        strlen(action),
        OK_THEME_PAPER
    );
    gui_fill_round(canvas, 18, 56, 200, 6, 3, OK_THEME_AGED_LINE);
    uint32_t color = muted ? OK_THEME_MUTED : OK_THEME_CINNABAR;
    gui_fill(canvas, 18, 56, volume * 2, 6, color);
    gui_fill_round(canvas, 10 + volume * 2, 51, 16, 16, 8, color);
}

void dk_volume_focus(gui_canvas* canvas, int mute)
{
    if (mute)
    {
        gui_frame(canvas, 126, 4, 98, 40, OK_THEME_BORDER_FOCUS, OK_THEME_CINNABAR);
    }
    else
    {
        gui_frame(canvas, 6, 44, 224, 30, OK_THEME_BORDER_FOCUS, OK_THEME_CINNABAR);
    }
}

static int first_row(const dk_sheet* sheet)
{
    return sheet->selected / DK_ROWS * DK_ROWS;
}

int dk_sheet_hit(const dk_sheet* sheet, int x, int y)
{
    if (x < 8 || x >= 288)
    {
        return -1;
    }
    if (sheet->kind == DK_DATE)
    {
        if (y >= 268 && y < 302 && x >= 14 && x < 282)
        {
            return 2;
        }
        if (y < 8 || y >= 40)
        {
            return -1;
        }
        return x < 48 ? 0 : x >= 248 ? 1 : -1;
    }
    if (sheet->kind == DK_PREVIEW || sheet->kind == DK_SWITCH)
    {
        return 0;
    }
    if (y < 44 || y >= 44 + DK_ROWS * 32)
    {
        return -1;
    }
    int i = first_row(sheet) + (y - 44) / 32;
    return i < sheet->count ? i : -1;
}

static void centred(gui_canvas* c, gui_fontset* font, int x, int y, const char* label, uint32_t ink)
{
    gui_draw_text(
        c,
        font,
        x - gui_text_width(font, label, strlen(label)) / 2,
        middle(font, y, 30),
        label,
        strlen(label),
        ink
    );
}

static void calendar(const dk_sheet* sheet, const dk_fonts* fonts, gui_canvas* c)
{
    int zh = gui_names_locale() == GUI_LOCALE_ZH;
    gui_box(
        c,
        14,
        268,
        268,
        34,
        OK_THEME_RADIUS_CONTROL,
        OK_THEME_PAPER_HI,
        sheet->selected == 2 ? OK_THEME_CINNABAR : OK_THEME_AGED_LINE,
        2
    );
    centred(c, fonts->bold, 148, 270, gui_text("Open Clock", "打开时钟"), OK_THEME_INK);
    const struct tm* date = &sheet->date;
    char text[48];
    int year = date->tm_year + 1900;
    snprintf(text, sizeof(text), gui_text("%04d / %02d", "%d 年 %d 月"), year, date->tm_mon + 1);
    centred(c, fonts->bold, 148, 9, text, OK_THEME_TEXT);
    for (int i = 0; i < 2; ++i)
    {
        int x = i ? 266 : 30;
        gui_box(
            c,
            x - 17,
            8,
            34,
            32,
            OK_THEME_RADIUS_CONTROL,
            OK_THEME_PAPER_HI,
            sheet->selected == i ? OK_THEME_CINNABAR : OK_THEME_AGED_LINE,
            2
        );
        centred(c, fonts->bold, x, 9, i ? ">" : "<", OK_THEME_INK);
    }
    for (int i = 0; i < 7; ++i)
    {
        centred(c, fonts->small, 34 + 38 * i, 44, calendar_heading(i, zh), OK_THEME_MUTED);
    }
    int start = calendar_start(date, zh);
    for (int day = 1; day <= dk_calendar_days(year, date->tm_mon); ++day)
    {
        int cell = start + day - 1;
        int x = 34 + 38 * (cell % 7), y = 76 + 31 * (cell / 7);
        int today = sheet->today == day;
        if (today)
        {
            gui_fill_round(c, x - 16, y, 32, 30, OK_THEME_RADIUS_CONTROL, OK_THEME_CINNABAR);
        }
        snprintf(text, sizeof(text), "%d", day);
        centred(c, fonts->ui, x, y, text, today ? OK_THEME_PAPER_HI : OK_THEME_TEXT);
    }
}

void dk_sheet_draw(const dk_sheet* sheet, const dk_fonts* fonts, gui_canvas* c)
{
    card(c, OK_THEME_PAPER, OK_THEME_INK);
    if (sheet->kind == DK_DATE)
    {
        calendar(sheet, fonts, c);
        return;
    }
    dk_draw_cut(
        c,
        fonts->bold,
        16,
        middle(fonts->bold, 6, 34),
        sheet->count > DK_ROWS || sheet->pages > 1 ? 202 : 264,
        sheet->heading,
        OK_THEME_TEXT
    );
    if (sheet->count > DK_ROWS || sheet->pages > 1)
    {
        char page[32];
        snprintf(
            page,
            sizeof(page),
            "%d/%d",
            sheet->pages ? sheet->page : sheet->selected / DK_ROWS + 1,
            sheet->pages ? sheet->pages : (sheet->count + DK_ROWS - 1) / DK_ROWS
        );
        centred(c, fonts->small, 251, 8, page, OK_THEME_MUTED);
    }
    if (sheet->kind == DK_PREVIEW || sheet->kind == DK_SWITCH)
    {
        gui_box(
            c,
            10,
            40,
            276,
            160,
            OK_THEME_RADIUS_CONTROL,
            OK_THEME_DAI,
            sheet->kind == DK_SWITCH ? OK_THEME_CINNABAR : OK_THEME_INK,
            2
        );
        centred(c, fonts->ui, 148, 105, gui_text("No preview", "暂无预览"), OK_THEME_PAPER);
        return;
    }
    for (int row = 0; row < DK_ROWS && row + first_row(sheet) < sheet->count; ++row)
    {
        int i = first_row(sheet) + row, y = 44 + row * 32, focused = i == sheet->selected;
        if (focused)
        {
            gui_box(c, 8, y, 280, 32, OK_THEME_RADIUS_CONTROL, OK_THEME_INK, OK_THEME_CINNABAR, OK_THEME_BORDER_FOCUS);
        }
        dk_draw_cut(
            c,
            fonts->ui,
            16,
            middle(fonts->ui, y, 32),
            264,
            sheet->rows[i].label,
            focused ? OK_THEME_PAPER_HI : OK_THEME_TEXT
        );
    }
}

void dk_sheet_describe(const dk_sheet* sheet, char* out, size_t size)
{
    int first = first_row(sheet), count = sheet->count - first;
    if (count > DK_ROWS)
    {
        count = DK_ROWS;
    }
    size_t used = snprintf(
        out,
        size,
        "kind=%d selected=%d date=%d,%d,%d,%d today=%d rows=%d page=%d/%d",
        sheet->kind,
        sheet->selected - first,
        sheet->date.tm_year,
        sheet->date.tm_mon,
        sheet->date.tm_mday,
        sheet->date.tm_wday,
        sheet->today,
        count,
        sheet->selected / DK_ROWS + 1,
        (sheet->count + DK_ROWS - 1) / DK_ROWS
    );
    for (int i = -1; i < count && used < size; ++i)
    {
        const char* label = i < 0 ? sheet->heading : sheet->rows[first + i].label;
        char hex[256];
        gui_hex(hex, label, strlen(label));
        used += (size_t)snprintf(out + used, size - used, " %s", *hex ? hex : "-");
    }
}

int dk_sheet_restore(dk_sheet* sheet, const char* state)
{
    int n;
    if (sscanf(
            state,
            "kind=%d selected=%d date=%d,%d,%d,%d today=%d rows=%d page=%d/%d%n",
            &sheet->kind,
            &sheet->selected,
            &sheet->date.tm_year,
            &sheet->date.tm_mon,
            &sheet->date.tm_mday,
            &sheet->date.tm_wday,
            &sheet->today,
            &sheet->count,
            &sheet->page,
            &sheet->pages,
            &n
        ) != 10
        || (unsigned)sheet->count > DK_ROWS || (unsigned)sheet->selected >= DK_ROWS
        || (unsigned)sheet->date.tm_mon >= 12 || sheet->date.tm_year < -1899 || sheet->date.tm_year > 8099
        || (unsigned)sheet->date.tm_mday > 31 || (unsigned)sheet->date.tm_wday > 6)
    {
        return -1;
    }
    state += n;
    for (int i = -1; i < sheet->count; ++i)
    {
        if (*state++ != ' ')
        {
            return -1;
        }
        char* label = i < 0 ? sheet->heading : sheet->rows[i].label;
        int used = 0;
        if (*state == '-')
        {
            ++state;
        }
        else
        {
            while (*state && *state != ' ')
            {
                unsigned byte;
                if (used >= 127 || !state[1] || sscanf(state, "%2x", &byte) != 1)
                {
                    return -1;
                }
                label[used++] = (char)byte;
                state += 2;
            }
        }
        label[used] = 0;
    }
    return *state ? -1 : 0;
}
