/* The panel along the top edge (desktop.h). */
#include "access.h"
#include "desktop.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEIGHT OK_THEME_PANEL_HEIGHT
#define TASK_MIN 104
#define TASK_MAX 190
#define TASK_GAP 4
#define MORE_WIDTH 40
#define SLOT 30 /* the icons on the right */

int dk_fonts_open(dk_fonts* fonts, const gui_font_data* data)
{
    memset(fonts, 0, sizeof(*fonts));
    fonts->data = data;
    int extra = 0;
#ifdef OK_GUI_NATIVE
    extra = gui_access_read() & GUI_LARGE_TEXT ? 2 : 0;
#endif
    fonts->ui = gui_font_data_open(data, GUI_FACE_UI, OK_THEME_FONT_UI + extra);
    fonts->bold = gui_font_data_open(data, GUI_FACE_BOLD, OK_THEME_FONT_UI + extra);
    fonts->small = gui_font_data_open(data, GUI_FACE_UI, OK_THEME_FONT_STATUS + 1 + extra);
    fonts->heading = gui_font_data_open(data, GUI_FACE_BOLD, OK_THEME_FONT_HEADING - 4);
    fonts->seal = gui_font_data_open(data, GUI_FACE_BOLD, OK_THEME_SEAL_PANEL - 7);
    fonts->seal_large = gui_font_data_open(data, GUI_FACE_BOLD, OK_THEME_SEAL_SIZE - 11);
    if (fonts->ui && fonts->bold && fonts->small && fonts->heading && fonts->seal && fonts->seal_large)
    {
        return 0;
    }
    dk_fonts_close(fonts);
    return -1;
}

void dk_fonts_close(dk_fonts* fonts)
{
    gui_fontset* sets[] = {fonts->ui, fonts->bold, fonts->small, fonts->heading, fonts->seal, fonts->seal_large};
    for (size_t index = 0; index < sizeof(sets) / sizeof(sets[0]); ++index)
    {
        if (sets[index])
        {
            gui_fontset_close(sets[index]);
        }
    }
    memset(fonts, 0, sizeof(*fonts));
}

/* ---- tasks ---------------------------------------------------------------------- */

int dk_find_task(const dk_panel* panel, uint32_t id)
{
    for (int index = 0; index < panel->task_count; ++index)
    {
        if (panel->tasks[index].id == id)
        {
            return index;
        }
    }
    return -1;
}

/* At most capacity - 1 bytes, cut between characters. */
static void copy_text(char* out, size_t capacity, const char* text)
{
    size_t length = strlen(text);
    if (length >= capacity)
    {
        length = capacity - 1;
        while (length && ((unsigned char)text[length] & 0xc0u) == 0x80u)
        {
            --length;
        }
    }
    memcpy(out, text, length);
    memset(out + length, 0, capacity - length);
}

int dk_panel_task(dk_panel* panel, uint32_t id, uint32_t state, const char* app_id, const char* title)
{
    dk_task next = {.id = id, .state = state};
    copy_text(next.app_id, sizeof(next.app_id), app_id);
    copy_text(next.title, sizeof(next.title), title);
    int index = dk_find_task(panel, id);
    if (index < 0)
    {
        if (panel->task_count == DK_MAX_TASKS)
        {
            return -1;
        }
        index = panel->task_count++;
    }
    else if (!memcmp(&panel->tasks[index], &next, sizeof(next)))
    {
        return 0;
    }
    panel->tasks[index] = next;
    return 1;
}

int dk_panel_task_gone(dk_panel* panel, uint32_t id)
{
    int index = dk_find_task(panel, id);
    if (index < 0)
    {
        return 0;
    }
    memmove(
        &panel->tasks[index],
        &panel->tasks[index + 1],
        (size_t)(--panel->task_count - index) * sizeof(panel->tasks[0])
    );
    if (panel->first && panel->first >= panel->task_count)
    {
        panel->first = panel->task_count ? panel->task_count - 1 : 0;
    }
    return 1;
}

/* ---- geometry -------------------------------------------------------------------- */

static const char* menu_caption(void)
{
    return gui_display_name("desktop", "Desktop");
}

static void clock_text(const struct tm* now, int width, char* out, size_t capacity)
{
    static const char* const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char* const months[] =
        {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    static const char* const week[] = {"日", "一", "二", "三", "四", "五", "六"};
    int day = now->tm_wday >= 0 && now->tm_wday < 7 ? now->tm_wday : 0;
    int month = now->tm_mon >= 0 && now->tm_mon < 12 ? now->tm_mon : 0;
    if (width < 800)
    {
        snprintf(out, capacity, "%02d:%02d", now->tm_hour, now->tm_min);
    }
    else if (gui_names_locale() == GUI_LOCALE_ZH)
    {
        snprintf(
            out,
            capacity,
            "%d月%d日 周%s  %02d:%02d",
            month + 1,
            now->tm_mday,
            week[day],
            now->tm_hour,
            now->tm_min
        );
    }
    else
    {
        snprintf(
            out,
            capacity,
            "%s %d %s  %02d:%02d",
            days[day],
            now->tm_mday,
            months[month],
            now->tm_hour,
            now->tm_min
        );
    }
}

struct dk_layout dk_panel_layout(const dk_panel* panel, const dk_fonts* fonts)
{
    struct dk_layout p = {.width = panel->width};
    char clock[64];
    const char* caption = menu_caption();
    p.menu_width = 10 + OK_THEME_SEAL_PANEL + 8 + gui_text_width(fonts->bold, caption, strlen(caption)) + 12;
    clock_text(&panel->now, panel->width, clock, sizeof(clock));
    p.power_x = panel->width - SLOT - 6;
    p.clock_width = gui_text_width(fonts->ui, clock, strlen(clock)) + 20;
    p.clock_x = p.power_x - p.clock_width;
    p.net_x = p.clock_x - SLOT;
    p.sound_x = p.net_x - SLOT;
    p.im_x = panel->im[0] ? p.sound_x - SLOT : p.sound_x;
    p.pin_x = p.menu_width + (panel->desktops ? 44 : 0);
    p.pin_count = panel->pin_count;
    p.pin_width = SLOT;
    if (p.pin_count && p.pin_x + SLOT * p.pin_count + TASK_MIN + MORE_WIDTH + 18 > p.im_x)
    {
        int available = p.im_x - p.pin_x - TASK_MIN - MORE_WIDTH - 18;
        if (available < 0)
        {
            available = 0;
        }
        if (p.pin_count > available / 16)
        {
            p.pin_count = available / 16;
        }
        if (p.pin_count)
        {
            p.pin_width = available / p.pin_count;
        }
    }
    p.tasks_x = p.pin_x + p.pin_width * p.pin_count + 8;
    int room = p.im_x - 10 - p.tasks_x;
    p.more_x = -1;
    p.first = 0;
    for (int i = 0; i < panel->task_count; ++i)
    {
        if (!(panel->tasks[i].state & DK_OTHER_DESKTOP))
        {
            p.index[p.total++] = i;
        }
    }
    p.shown = p.total;
    p.task_width = TASK_MAX;
    if (room < MORE_WIDTH + 32)
    {
        p.shown = 0;
        return p;
    }
    if (p.total)
    {
        p.task_width = (room + TASK_GAP) / p.total - TASK_GAP;
        if (p.task_width > TASK_MAX)
        {
            p.task_width = TASK_MAX;
        }
        if (p.task_width < TASK_MIN)
        {
            room -= MORE_WIDTH;
            p.shown = (room + TASK_GAP) / (TASK_MIN + TASK_GAP);
            if (p.shown < 1)
            {
                p.shown = 1;
            }
            p.task_width = (room + TASK_GAP) / p.shown - TASK_GAP;
            p.first = panel->first;
            if (p.first > p.total - p.shown)
            {
                p.first = p.total - p.shown;
            }
            p.more_x = p.tasks_x + p.shown * (p.task_width + TASK_GAP);
        }
    }
    return p;
}

gui_rect dk_panel_clock(dk_panel* panel, const dk_fonts* fonts, const struct tm* now)
{
    struct dk_layout old = dk_panel_layout(panel, fonts);
    panel->now = *now;
    struct dk_layout next = dk_panel_layout(panel, fonts);
    /* A wider date also shifts the tasks, network and input method. */
    if (old.clock_x != next.clock_x)
    {
        return (gui_rect){0, 0, panel->width, HEIGHT};
    }
    return (gui_rect){next.clock_x, 0, next.clock_width, HEIGHT};
}

enum dk_hit dk_panel_hit(const dk_panel* panel, const dk_fonts* fonts, int x, int y, int* task)
{
    return dk_layout_hit(dk_panel_layout(panel, fonts), x, y, task);
}

enum dk_hit dk_layout_hit(struct dk_layout p, int x, int y, int* task)
{
    *task = -1;
    if (y < 0 || y >= HEIGHT || x < 0 || x >= p.width)
    {
        return DK_HIT_NONE;
    }
    if (x < p.menu_width)
    {
        return DK_HIT_MENU;
    }
    if (x < p.pin_x)
    {
        return DK_HIT_SPACE;
    }
    if (x < p.pin_x + p.pin_count * p.pin_width)
    {
        *task = (x - p.pin_x) / p.pin_width;
        return DK_HIT_PIN;
    }
    if (x >= p.power_x)
    {
        return DK_HIT_POWER;
    }
    if (x >= p.clock_x)
    {
        return DK_HIT_CLOCK;
    }
    if (x >= p.net_x)
    {
        return DK_HIT_NET;
    }
    if (x >= p.sound_x)
    {
        return DK_HIT_SOUND;
    }
    if (x >= p.im_x)
    {
        return DK_HIT_IM;
    }
    if (p.more_x >= 0 && x >= p.more_x)
    {
        return x < p.more_x + MORE_WIDTH ? DK_HIT_MORE : DK_HIT_NONE;
    }
    int at = x - p.tasks_x, step = p.task_width + TASK_GAP;
    if (at < 0 || step <= 0 || at / step >= p.shown || at % step >= p.task_width)
    {
        return DK_HIT_NONE;
    }
    *task = p.index[p.first + at / step];
    return at % step >= p.task_width - 24 ? DK_HIT_TASK_CLOSE : DK_HIT_TASK;
}

void dk_panel_scroll(dk_panel* panel, const dk_fonts* fonts, int step)
{
    struct dk_layout p = dk_panel_layout(panel, fonts);
    int last = p.total - p.shown;
    if (p.more_x < 0)
    {
        panel->first = 0;
        return;
    }
    /* Past the end the list starts again: one button reaches every task. */
    panel->first = p.first + step * p.shown;
    if (panel->first < 0)
    {
        panel->first = p.first ? 0 : last;
    }
    else if (panel->first > last)
    {
        panel->first = p.first < last ? last : 0;
    }
}

/* ---- drawing ----------------------------------------------------------------------- */

static int middle(gui_fontset* fonts, int y, int height)
{
    return y + (height - gui_fontset_line_height(fonts)) / 2 + gui_fontset_ascent(fonts);
}

static int entry_icon(const dk_entry* entries, int count, const char* app_id)
{
    int icon = -1;
    for (int index = 0; *app_id && index < count; ++index)
    {
        if (!strcmp(entries[index].app_id, app_id))
        {
            if (!entries[index].owner[0])
            {
                return gui_icon_find(entries[index].icon);
            }
            icon = gui_icon_find(entries[index].icon);
        }
    }
    return icon;
}

void dk_draw_cut(gui_canvas* canvas, gui_fontset* fonts, int x, int baseline, int width, const char* text, uint32_t rgb)
{
    size_t length = strlen(text);
    if (gui_text_width(fonts, text, length) > width)
    {
        int dots = gui_text_width(fonts, "…", 3);
        length = gui_text_offset_at(fonts, text, length, width - dots);
        int used = gui_text_width(fonts, text, length);
        if (used + dots > width && length)
        {
            while (length && ((unsigned char)text[--length] & 0xc0u) == 0x80u)
                ;
            used = gui_text_width(fonts, text, length);
        }
        gui_draw_text(canvas, fonts, x + used, baseline, "…", 3, rgb);
    }
    gui_draw_text(canvas, fonts, x, baseline, text, length, rgb);
}

static void draw_task(const dk_task* task, const dk_fonts* fonts, int icon, int x, int width, gui_canvas* canvas)
{
    const int active = (task->state & 1u) != 0, minimized = (task->state & 2u) != 0;
    uint32_t text = active ? OK_THEME_TEXT : minimized ? OK_THEME_SMOKE : OK_THEME_PAPER;
    if (active)
    {
        gui_fill(canvas, x, 0, width, HEIGHT - 1, OK_THEME_PAPER);
        gui_fill(canvas, x, 0, width, OK_THEME_FOCUS_LINE, OK_THEME_CINNABAR);
    }
    else
    {
        gui_box(canvas, x, 4, width, HEIGHT - 9, OK_THEME_RADIUS_CONTROL, OK_THEME_DAI, OK_THEME_LINE_DARK, 1);
    }
    gui_icon_draw(
        canvas,
        icon,
        x + 8,
        (HEIGHT - 18) / 2 + (active ? 1 : 0),
        18,
        text,
        active      ? OK_THEME_CINNABAR
        : minimized ? OK_THEME_SMOKE
                    : OK_THEME_GAMBOGE
    );
    dk_draw_cut(
        canvas,
        fonts->ui,
        x + 32,
        middle(fonts->ui, active ? 1 : 0, HEIGHT),
        width - 32 - 26,
        task->title[0] ? task->title : task->app_id,
        text
    );
    int cx = x + width - 18, cy = HEIGHT / 2 - 4 + (active ? 1 : 0);
    gui_line(canvas, cx, cy, cx + 7, cy + 7, 1, text);
    gui_line(canvas, cx + 7, cy, cx, cy + 7, 1, text);
}

void dk_panel_draw(
    const dk_panel* panel,
    const dk_fonts* fonts,
    const dk_entry* entries,
    int entry_count,
    gui_canvas* canvas
)
{
    static const char* const net_icons[] = {"network-off", "network-wait", "network"};
    struct dk_layout p = dk_panel_layout(panel, fonts);
    char text[64];
    gui_fill(canvas, 0, 0, panel->width, HEIGHT, OK_THEME_DAI);
    if (panel->quiet || panel->unread)
    {
        gui_fill_round(
            canvas,
            p.clock_x + 1,
            HEIGHT / 2 - 3,
            6,
            6,
            3,
            panel->quiet ? OK_THEME_SMOKE : OK_THEME_GAMBOGE
        );
    }
    if (canvas->clip_x0 >= p.clock_x && canvas->clip_x1 <= p.power_x)
    {
        gui_fill(canvas, 0, HEIGHT - 1, panel->width, 1, OK_THEME_SHADOW);
        clock_text(&panel->now, panel->width, text, sizeof(text));
        gui_draw_text(
            canvas,
            fonts->ui,
            p.clock_x + 10,
            middle(fonts->ui, 0, HEIGHT),
            text,
            strlen(text),
            OK_THEME_PAPER
        );
        return;
    }
    if (panel->open == DK_HIT_MENU)
    {
        gui_fill(canvas, 0, 0, p.menu_width, HEIGHT - 1, OK_THEME_INK);
    }
    if (panel->open == DK_HIT_POWER)
    {
        gui_fill(canvas, p.power_x, 0, panel->width - p.power_x, HEIGHT - 1, OK_THEME_INK);
    }
    gui_fill(canvas, 0, HEIGHT - 1, panel->width, 1, OK_THEME_SHADOW);
    const int seal = OK_THEME_SEAL_PANEL;
    gui_fill_round(canvas, 10, (HEIGHT - seal) / 2, seal, seal, 4, OK_THEME_CINNABAR);
    gui_seal(canvas, fonts->seal, 10, (HEIGHT - seal) / 2, seal, "哄", OK_THEME_PAPER);
    gui_draw_text(
        canvas,
        fonts->bold,
        10 + seal + 8,
        middle(fonts->bold, 0, HEIGHT),
        menu_caption(),
        strlen(menu_caption()),
        OK_THEME_PAPER
    );
    if (panel->desktops)
    {
        snprintf(text, sizeof(text), "%d/%d", panel->desktop + 1, panel->desktops);
        gui_box(
            canvas,
            p.menu_width + 2,
            5,
            40,
            HEIGHT - 10,
            OK_THEME_RADIUS_CONTROL,
            OK_THEME_INK,
            OK_THEME_LINE_DARK,
            1
        );
        gui_draw_text(
            canvas,
            fonts->bold,
            p.menu_width + 22 - gui_text_width(fonts->bold, text, strlen(text)) / 2,
            middle(fonts->bold, 0, HEIGHT),
            text,
            strlen(text),
            OK_THEME_GAMBOGE
        );
    }
    for (int i = 0; i < p.pin_count; ++i)
    {
        int icon = -1;
        for (int j = 0; j < entry_count; ++j)
        {
            if (!strcmp(entries[j].id, panel->pins[i]))
            {
                icon = gui_icon_find(entries[j].icon);
            }
        }
        int side = p.pin_width >= 24 ? 18 : p.pin_width - 2;
        gui_icon_draw(
            canvas,
            icon,
            p.pin_x + i * p.pin_width + (p.pin_width - side) / 2,
            (HEIGHT - side) / 2,
            side,
            OK_THEME_PAPER,
            OK_THEME_GAMBOGE
        );
    }
    for (int index = 0; index < p.shown; ++index)
    {
        int x = p.tasks_x + index * (p.task_width + TASK_GAP);
        if (x >= canvas->clip_x1 || x + p.task_width <= canvas->clip_x0)
        {
            continue;
        }
        const dk_task* task = &panel->tasks[p.index[p.first + index]];
        draw_task(task, fonts, entry_icon(entries, entry_count, task->app_id), x, p.task_width, canvas);
    }
    if (p.more_x >= 0)
    {
        snprintf(text, sizeof(text), "+%d", p.total - p.shown);
        int width = gui_text_width(fonts->small, text, strlen(text));
        gui_draw_text(
            canvas,
            fonts->small,
            p.more_x + (MORE_WIDTH - width) / 2,
            middle(fonts->small, 0, HEIGHT),
            text,
            strlen(text),
            OK_THEME_GAMBOGE
        );
    }
    if (panel->im[0])
    {
        int width = gui_text_width(fonts->small, panel->im, strlen(panel->im));
        gui_box(canvas, p.im_x + 3, 6, SLOT - 6, HEIGHT - 13, 4, OK_THEME_DAI, OK_THEME_LINE_DARK, 1);
        gui_draw_text(
            canvas,
            fonts->small,
            p.im_x + (SLOT - width) / 2,
            middle(fonts->small, 0, HEIGHT - 1),
            panel->im,
            strlen(panel->im),
            OK_THEME_PAPER
        );
    }
    int sx = p.sound_x + 6, sy = HEIGHT / 2;
    uint32_t ink = panel->sound ? OK_THEME_PAPER : OK_THEME_SMOKE;
    if (panel->open == DK_HIT_SOUND)
    {
        gui_fill(canvas, p.sound_x, 0, SLOT, HEIGHT - 1, OK_THEME_INK);
    }
    gui_fill(canvas, sx, sy - 3, 5, 7, ink);
    for (int i = 0; i < 5; i++)
    {
        gui_fill(canvas, sx + 4 + i, sy - 3 - i, 1, 7 + i * 2, ink);
    }
    if (!panel->sound || panel->muted)
    {
        gui_line(canvas, sx + 11, sy - 3, sx + 17, sy + 3, 2, ink);
        gui_line(canvas, sx + 11, sy + 3, sx + 17, sy - 3, 2, ink);
    }
    else
    {
        for (int i = 0; i < 3 && panel->volume > i * 33; i++)
        {
            gui_fill(canvas, sx + 11 + i * 3, sy - 2 - i * 2, 2, 5 + i * 4, OK_THEME_GAMBOGE);
        }
    }
    int net = panel->net >= 0 && panel->net <= DK_NET_UP ? panel->net : DK_NET_OFF;
    gui_icon_draw(
        canvas,
        gui_icon_find(net_icons[net]),
        p.net_x + (SLOT - 18) / 2,
        (HEIGHT - 18) / 2,
        18,
        net == DK_NET_UP ? OK_THEME_PAPER : OK_THEME_SMOKE,
        net == DK_NET_WAIT ? OK_THEME_GAMBOGE : OK_THEME_CINNABAR
    );
    clock_text(&panel->now, panel->width, text, sizeof(text));
    gui_draw_text(canvas, fonts->ui, p.clock_x + 10, middle(fonts->ui, 0, HEIGHT), text, strlen(text), OK_THEME_PAPER);
    gui_icon_draw(
        canvas,
        gui_icon_find("shutdown"),
        p.power_x + (SLOT - 18) / 2,
        (HEIGHT - 18) / 2,
        18,
        OK_THEME_PAPER,
        OK_THEME_GAMBOGE
    );
}

/* ---- markers ------------------------------------------------------------------------- */

void dk_panel_describe(const dk_panel* panel, char* out, size_t capacity)
{
    char im[33];
    gui_hex(im, panel->im, strlen(panel->im));
    size_t used = (size_t)snprintf(
        out,
        capacity,
        "time=%d-%d-%d-%d-%d net=%d im=%s sound=%d,%d,%d open=%d first=%d tasks=%d",
        panel->now.tm_mon,
        panel->now.tm_mday,
        panel->now.tm_wday,
        panel->now.tm_hour,
        panel->now.tm_min,
        panel->net,
        im[0] ? im : "-",
        panel->sound,
        panel->volume,
        panel->muted,
        panel->open,
        panel->first,
        panel->task_count
    );
    if (used < capacity && (panel->unread || panel->quiet))
    {
        used += (size_t)snprintf(out + used, capacity - used, " inbox=%d,%d", panel->unread, panel->quiet);
    }
    for (int index = 0; index < panel->task_count && used < capacity; ++index)
    {
        const dk_task* task = &panel->tasks[index];
        char app[2 * sizeof(task->app_id)], title[2 * sizeof(task->title)];
        gui_hex(app, task->app_id, strlen(task->app_id));
        gui_hex(title, task->title, strlen(task->title));
        used += (size_t)snprintf(
            out + used,
            capacity - used,
            " %u:%u:%s:%s",
            task->id,
            task->state,
            app[0] ? app : "-",
            title[0] ? title : "-"
        );
    }
    if (panel->desktops && used < capacity)
    {
        used += (size_t)snprintf(out + used, capacity - used, " desk=%d/%d", panel->desktop, panel->desktops);
        for (int i = 0; i < panel->pin_count && used < capacity; ++i)
        {
            used += (size_t)snprintf(out + used, capacity - used, " %s", panel->pins[i]);
        }
    }
}

static int from_hex(const char* hex, size_t length, char* out, size_t capacity)
{
    memset(out, 0, capacity);
    if (length == 1 && *hex == '-')
    {
        return 0;
    }
    if (length % 2 || length / 2 >= capacity)
    {
        return -1;
    }
    for (size_t index = 0; index < length; ++index)
    {
        const char *digits = "0123456789abcdef", *at = memchr(digits, hex[index], 16);
        if (!at)
        {
            return -1;
        }
        out[index / 2] = (char)((unsigned char)out[index / 2] << 4 | (unsigned)(at - digits));
    }
    return 0;
}

int dk_panel_restore(dk_panel* panel, const char* line)
{
    char im[40];
    int consumed = 0, count = 0;
    memset(&panel->now, 0, sizeof(panel->now));
    if (sscanf(
            line,
            "time=%d-%d-%d-%d-%d net=%d im=%39s sound=%d,%d,%d open=%d first=%d tasks=%d%n",
            &panel->now.tm_mon,
            &panel->now.tm_mday,
            &panel->now.tm_wday,
            &panel->now.tm_hour,
            &panel->now.tm_min,
            &panel->net,
            im,
            &panel->sound,
            &panel->volume,
            &panel->muted,
            &panel->open,
            &panel->first,
            &count,
            &consumed
        ) != 13
        || panel->volume < 0 || panel->volume > 100 || count < 0 || count > DK_MAX_TASKS
        || from_hex(im, strlen(im), panel->im, sizeof(panel->im)))
    {
        return -1;
    }
    line += consumed;
    panel->unread = panel->quiet = 0;
    if (!strncmp(line, " inbox=", 7))
    {
        if (sscanf(line, " inbox=%d,%d%n", &panel->unread, &panel->quiet, &consumed) != 2)
        {
            return -1;
        }
        line += consumed;
    }
    panel->task_count = 0;
    for (int index = 0; index < count; ++index)
    {
        dk_task* task = &panel->tasks[index];
        if (sscanf(line, " %u:%u:%n", &task->id, &task->state, &consumed) != 2)
        {
            return -1;
        }
        line += consumed;
        size_t length = strcspn(line, ":");
        if (line[length] != ':' || from_hex(line, length, task->app_id, sizeof(task->app_id)))
        {
            return -1;
        }
        line += length + 1;
        length = strcspn(line, " ");
        if (from_hex(line, length, task->title, sizeof(task->title)))
        {
            return -1;
        }
        line += length;
        ++panel->task_count;
    }
    panel->desktop = panel->desktops = panel->pin_count = 0;
    if (*line)
    {
        if (sscanf(line, " desk=%d/%d%n", &panel->desktop, &panel->desktops, &consumed) != 2 || panel->desktop < 0
            || panel->desktop >= panel->desktops || panel->desktops < 2 || panel->desktops > 8)
        {
            return -1;
        }
        line += consumed;
        while (*line)
        {
            if (panel->pin_count == DK_PINS || *line++ != ' ')
            {
                return -1;
            }
            size_t n = strspn(line, "abcdefghijklmnopqrstuvwxyz0123456789-");
            if (!n || n >= sizeof(panel->pins[0]))
            {
                return -1;
            }
            memcpy(panel->pins[panel->pin_count], line, n);
            panel->pins[panel->pin_count++][n] = 0;
            line += n;
        }
    }
    return 0;
}
