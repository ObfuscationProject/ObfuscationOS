#include "clock.h"

#include "../calendar.h"
#include "controls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t elapsed(const clock_app* c)
{
    return c->elapsed + (c->running ? c->now - c->started : 0);
}

/* Convert all six instants together on the UI thread. Restore an explicit
 * TZ as well as the usual absent one before returning to the event loop. */
static void world(clock_app* c)
{
    c->world_valid = 0;
    const char* tz = getenv("TZ");
    char* saved = tz ? strdup(tz) : NULL;
    if (tz && !saved)
    {
        return;
    }
    int ok = 1;
    for (int i = 0; i < WORLD_ROWS; i++)
    {
        int city = (c->first_city + i) % TS_CITY_COUNT;
        if (setenv("TZ", ts_cities[city].rule, 1))
        {
            ok = 0;
            break;
        }
        tzset();
        if (!localtime_r(&c->wall, &c->cities[i]))
        {
            ok = 0;
            break;
        }
    }
    if (saved ? setenv("TZ", saved, 1) : unsetenv("TZ"))
    {
        ok = 0;
    }
    free(saved);
    tzset();
    c->world_valid = ok;
}

static void controls(clock_app* c)
{
    int page = c->page, alarm = page == ALARMS, timer = page == TIMERS, watch = page == STOPWATCH;
    c->prev->visible = c->next->visible = page == MONTH || page == WORLD;
    c->today->visible = page == MONTH;
    c->field[0]->visible = alarm;
    c->field[1]->visible = timer;
    c->add->visible = alarm || timer;
    c->add->disabled = !!c->request.op;
    gui_set_text(c->add, alarm ? gui_text("Add alarm", "添加闹钟") : gui_text("Start timer", "开始计时"));
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        c->remove[i]->visible = (alarm && c->view.alarms[i].id) || (timer && c->view.timers[i].id);
        c->remove[i]->disabled = !!c->request.op;
    }
    c->start->visible = c->reset->visible = c->lap->visible = watch;
    gui_set_text(
        c->start,
        c->running   ? gui_text("Pause", "暂停")
        : c->elapsed ? gui_text("Resume", "继续")
                     : gui_text("Start", "开始")
    );
    c->lap->disabled = !c->running;
    c->reset->disabled = c->running;
    gui_widget* focus = gui_focused(&c->ui);
    if (!focus || !focus->visible || focus->disabled)
    {
        gui_focus(&c->ui, c->tabs);
    }
    c->ui.dirty = 1;
}

void clock_update(clock_app* c, time_t wall, uint64_t now)
{
    c->now = now;
    c->wall = wall;
    c->valid = wall != (time_t)-1 && gui_local_time(&c->zone, wall, &c->local);
    if (c->valid && c->following)
    {
        c->month = c->local;
    }
    if (c->page == WORLD && c->valid)
    {
        world(c);
    }
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        clock_item* item = &c->view.timers[i];
        if (item->id && item->value <= now)
        {
            *item = (clock_item){0};
            controls(c);
        }
    }
}

int clock_wait(const clock_app* c)
{
    if (c->page == STOPWATCH && c->running)
    {
        return 100 - (int)(elapsed(c) % 100);
    }
    if (c->page == MONTH || c->page == WORLD)
    {
        return (60 - (c->valid ? c->local.tm_sec : 0)) * 1000;
    }
    int wait = 0;
    if (c->page == TIMERS)
    {
        for (int i = 0; i < CLOCK_ROWS; i++)
        {
            clock_item item = c->view.timers[i];
            if (!item.id || item.value <= c->now)
            {
                continue;
            }
            int left = (int)((item.value - c->now - 1) % 1000) + 1;
            if (!wait || left < wait)
            {
                wait = left;
            }
        }
    }
    return wait;
}

void clock_receive(clock_app* c, const clock_snapshot* view)
{
    c->request = (clock_request){0};
    if (view)
    {
        c->view = *view;
        c->message =
            view->rejected ? gui_text("Check for a duplicate or a full list.", "请检查是否重复或列表已满。") : NULL;
    }
    else
    {
        c->message = gui_text("No reply. Open Clock from the launcher to check.", "无响应，请从桌面菜单打开时钟查看。");
    }
    controls(c);
}

void clock_page(clock_app* c, int page)
{
    c->tabs->selected = c->page = page;
    if (page == WORLD && c->valid)
    {
        world(c);
    }
    if ((page == ALARMS || page == TIMERS) && !c->request.op)
    {
        c->request = (clock_request){'G', 0};
    }
    gui_focus(&c->ui, c->tabs);
    controls(c);
}

static void step(clock_app* c, int direction)
{
    if (c->page == MONTH && c->valid)
    {
        dk_month(&c->month, direction);
        c->following = c->local.tm_year == c->month.tm_year && c->local.tm_mon == c->month.tm_mon;
    }
    else if (c->page == WORLD)
    {
        c->first_city = (c->first_city + TS_CITY_COUNT + direction * WORLD_ROWS) % TS_CITY_COUNT;
        if (c->valid)
        {
            world(c);
        }
    }
    c->ui.dirty = 1;
}

static int parse_time(const char* text, int timer)
{
    size_t n = strlen(text);
    if (timer && n && n <= 5 && !strchr(text, ':'))
    {
        int seconds = 0;
        for (size_t i = 0; i < n; i++)
        {
            if (text[i] < '0' || text[i] > '9')
            {
                return -1;
            }
            seconds = seconds * 10 + text[i] - '0';
        }
        return seconds ? seconds : -1;
    }
    if (n != (timer ? 8u : 5u))
    {
        return -1;
    }
    int value = 0;
    for (size_t i = 0; i < n; i += 3)
    {
        if ((i && text[i - 1] != ':') || text[i] < '0' || text[i] > '9' || text[i + 1] < '0' || text[i + 1] > '9')
        {
            return -1;
        }
        int part = 10 * (text[i] - '0') + text[i + 1] - '0';
        if (part >= (i ? 60 : timer ? CLOCK_HOURS : 24))
        {
            return -1;
        }
        value = value * 60 + part;
    }
    return timer && !value ? -1 : value;
}

static void action(gui_widget* w, int index, void* user)
{
    clock_app* c = user;
    if (w == c->tabs)
    {
        clock_page(c, index);
        return;
    }
    if (w == c->prev || w == c->next)
    {
        step(c, w == c->next ? 1 : -1);
        return;
    }
    if (w == c->today)
    {
        c->following = 1;
        c->month = c->local;
    }
    else if (w == c->start)
    {
        if (c->running)
        {
            c->elapsed = elapsed(c);
        }
        else
        {
            c->started = c->now;
        }
        c->running = !c->running;
    }
    else if (w == c->reset)
    {
        c->elapsed = c->lap_count = 0;
    }
    else if (w == c->lap)
    {
        c->laps[c->lap_count++ % LAP_ROWS] = elapsed(c);
    }
    else if (!c->request.op)
    {
        int timer = c->page == TIMERS;
        gui_widget* field = c->field[timer];
        if (w == field || w == c->add)
        {
            int value = parse_time(field->text, timer);
            if (value < 0)
            {
                c->message = timer ? gui_text("Enter a positive duration.", "请输入大于零的时长。")
                                   : gui_text("Use 00:00 to 23:59.", "请输入 00:00 到 23:59。");
            }
            else
            {
                c->request = (clock_request){timer ? 'T' : 'A', (uint64_t)value};
            }
            gui_focus(&c->ui, field);
        }
        for (int i = 0; i < CLOCK_ROWS; i++)
        {
            if (w == c->remove[i])
            {
                c->request = (clock_request){'X', timer ? c->view.timers[i].id : c->view.alarms[i].id};
            }
        }
    }
    controls(c);
}

void clock_key(clock_app* c, const gui_key* key)
{
    if (!key->pressed)
    {
        return;
    }
    if ((key->mods & GUI_MOD_CTRL) && key->code >= 2 && key->code <= 6)
    {
        if (key->pressed == 1)
        {
            clock_page(c, key->code - 2);
        }
    }
    else if ((c->page == MONTH || c->page == WORLD) && (key->sym == GUI_KEY_PAGE_UP || key->sym == GUI_KEY_PAGE_DOWN))
    {
        step(c, key->sym == GUI_KEY_PAGE_UP ? -1 : 1);
    }
    else if (key->sym == GUI_KEY_ESCAPE)
    {
        gui_focus(&c->ui, c->tabs);
    }
    else
    {
        gui_ui_key(&c->ui, key);
    }
}

static gui_widget* button(clock_app* c, int x, int y, int width, const char* label)
{
    return kit_control(&c->ui, AK_BUTTON, (ak_rect){x, GUI_CONTENT_Y + y, width, 32}, label, action, c);
}

int clock_init(clock_app* c, gui_fontset* fonts, gui_chrome* chrome, int width, int height)
{
    *c = (clock_app){
        .width = width,
        .height = height,
        .chrome = chrome,
        .zh = gui_names_locale() == GUI_LOCALE_ZH,
        .following = 1
    };
    gui_ui_init(&c->ui, fonts);
    c->ui.bold = chrome->title;
    if (width < 560 || height < GUI_CONTENT_Y + 396 || width > 4096 || height > 4096)
    {
        return -1;
    }
    int mid = width / 2;
    c->tabs = kit_control(&c->ui, AK_TABS, (ak_rect){12, GUI_CONTENT_Y + 12, width - 24, 34}, "", action, c);
    if (!c->tabs)
    {
        return -1;
    }
    const char* names[] = {
        gui_text("Calendar", "日历"),
        gui_text("Alarms", "闹钟"),
        gui_text("Timers", "计时器"),
        gui_text("Stopwatch", "秒表"),
        gui_text("World", "世界时钟")
    };
    for (int i = 0; i < CLOCK_PAGES; i++)
    {
        if (gui_list_add(c->tabs, names[i]))
        {
            return -1;
        }
    }
    c->prev = button(c, 18, 60, 42, "<");
    c->next = button(c, width - 60, 60, 42, ">");
    c->today = button(c, width - 166, 60, 96, gui_text("Today", "今天"));
    for (int i = 0; i < 2; i++)
    {
        c->field[i] = kit_control(&c->ui, AK_FIELD, (ak_rect){18, GUI_CONTENT_Y + 98, width - 202, 34}, "", action, c);
    }
    c->add = button(c, width - 172, 99, 154, "");
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        c->remove[i] = button(c, width - 144, 155 + i * 43, 126, gui_text("Remove", "移除"));
        if (!c->remove[i])
        {
            return -1;
        }
    }
    c->start = button(c, mid - 204, 156, 128, "");
    c->lap = button(c, mid - 64, 156, 128, gui_text("Lap", "计次"));
    c->reset = button(c, mid + 76, 156, 128, gui_text("Reset", "重置"));
    if (!c->prev || !c->next || !c->today || !c->field[0] || !c->field[1] || !c->add || !c->start || !c->lap
        || !c->reset)
    {
        return -1;
    }
    c->start->primary = c->add->primary = 1;
    clock_page(c, MONTH);
    return 0;
}

static void label(clock_app* c, gui_canvas* canvas, int x, int y, const char* text, int bold, uint32_t ink)
{
    gui_fontset* font = bold ? c->ui.bold : c->ui.fonts;
    gui_draw_text(
        canvas,
        font,
        x - gui_text_width(font, text, strlen(text)) / 2,
        GUI_CONTENT_Y + y - gui_fontset_line_height(font) / 2 + gui_fontset_ascent(font),
        text,
        strlen(text),
        ink
    );
}

static void calendar(clock_app* c, gui_canvas* canvas)
{
    const struct tm* date = &c->month;
    char text[64];
    int year = 1900 + date->tm_year;
    snprintf(text, sizeof(text), gui_text("%04d / %02d", "%d 年 %d 月"), year, date->tm_mon + 1);
    label(c, canvas, (c->width - 96) / 2, 76, text, 1, OK_THEME_TEXT);
    int dx = (c->width - 32) / 7, first = c->width / 2 - 3 * dx;
    gui_fill_round(canvas, 16, GUI_CONTENT_Y + 106, c->width - 32, 32, 6, OK_THEME_DAI);
    for (int i = 0; i < 7; i++)
    {
        label(c, canvas, first + i * dx, 122, calendar_heading(i, c->zh), 1, OK_THEME_PAPER_HI);
    }
    int start = calendar_start(date, c->zh);
    for (int day = 1; day <= dk_calendar_days(year, date->tm_mon); day++)
    {
        int cell = start + day - 1;
        int x = first + cell % 7 * dx, y = 159 + cell / 7 * 36;
        int today = day == c->local.tm_mday && date->tm_mon == c->local.tm_mon && date->tm_year == c->local.tm_year;
        if (today)
        {
            gui_fill_round(canvas, x - 20, GUI_CONTENT_Y + y - 16, 40, 32, 8, OK_THEME_CINNABAR);
        }
        snprintf(text, sizeof(text), "%d", day);
        label(c, canvas, x, y, text, today, today ? OK_THEME_PAPER_HI : OK_THEME_TEXT);
    }
}

static void duration(char* out, size_t size, uint64_t seconds)
{
    snprintf(
        out,
        size,
        "%02llu:%02u:%02u",
        (unsigned long long)(seconds / 3600),
        (unsigned)(seconds / 60 % 60),
        (unsigned)(seconds % 60)
    );
}

static void reminders(clock_app* c, gui_canvas* canvas)
{
    int timer = c->page == TIMERS;
    int mid = c->width / 2;
    const char* hint = timer ? gui_text("Duration in seconds or HH:MM:SS", "时长（秒或 HH:MM:SS）")
                             : gui_text("Daily at HH:MM (local time)", "每天 HH:MM（当地时间）");
    label(c, canvas, mid, 73, hint, 1, OK_THEME_TEXT);
    int count = 0;
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        clock_item item = timer ? c->view.timers[i] : c->view.alarms[i];
        if (!item.id)
        {
            continue;
        }
        char name[64], time[64];
        snprintf(
            name,
            sizeof(name),
            timer ? gui_text("Timer %llu", "计时器 %llu") : gui_text("Alarm %llu", "闹钟 %llu"),
            (unsigned long long)item.id
        );
        if (timer)
        {
            duration(time, sizeof(time), item.value > c->now ? (item.value - c->now + 999) / 1000 : 0);
        }
        else
        {
            snprintf(time, sizeof(time), "%02u:%02u", (unsigned)(item.value / 60), (unsigned)(item.value % 60));
        }
        int y = 171 + i * 43;
        label(c, canvas, 106, y, name, 0, OK_THEME_TEXT);
        label(c, canvas, mid, y, time, 1, OK_THEME_CINNABAR);
        count++;
    }
    if (!count)
    {
        label(
            c,
            canvas,
            mid,
            215,
            timer ? gui_text("No timers", "暂无计时器") : gui_text("No alarms", "暂无闹钟"),
            0,
            OK_THEME_MUTED
        );
    }
    if (c->message || c->request.op)
    {
        label(
            c,
            canvas,
            mid,
            341,
            c->request.op ? gui_text("Checking…", "正在查看…") : c->message,
            0,
            OK_THEME_CINNABAR
        );
    }
}

static void stopwatch(clock_app* c, gui_canvas* canvas)
{
    int mid = c->width / 2;
    char text[96], time[48];
    uint64_t ms = elapsed(c);
    duration(time, sizeof(time), ms / 1000);
    snprintf(text, sizeof(text), "%s.%u", time, (unsigned)(ms / 100 % 10));
    gui_fill_round(canvas, mid - 204, GUI_CONTENT_Y + 68, 408, 70, 8, OK_THEME_DAI);
    label(c, canvas, mid, 103, text, 1, OK_THEME_PAPER_HI);
    for (unsigned i = 0; i < LAP_ROWS && i < c->lap_count; i++)
    {
        unsigned lap = c->lap_count - i;
        ms = c->laps[(lap - 1) % LAP_ROWS];
        duration(time, sizeof(time), ms / 1000);
        snprintf(
            text,
            sizeof(text),
            gui_text("Lap %u     %s.%03u", "第 %u 次     %s.%03u"),
            lap,
            time,
            (unsigned)(ms % 1000)
        );
        label(c, canvas, mid, 220 + (int)i * 36, text, 0, OK_THEME_TEXT);
    }
}

void clock_draw(clock_app* c, gui_canvas* canvas)
{
    kit_background(&c->ui, canvas, c->width, c->height);
    int mid = c->width / 2;
    char status[160];
    snprintf(
        status,
        sizeof(status),
        "%s",
        gui_text("Ctrl+1–5  Pages     Ctrl+Q  Close", "Ctrl+1–5 切换页面     Ctrl+Q 关闭")
    );
    if (c->page == MONTH && c->valid)
    {
        calendar(c, canvas);
        snprintf(
            status,
            sizeof(status),
            gui_text(
                "Today  %04d-%02d-%02d   %02d:%02d     PgUp / PgDn  Month",
                "今天  %04d-%02d-%02d   %02d:%02d     PgUp / PgDn 切换月份"
            ),
            c->local.tm_year + 1900,
            c->local.tm_mon + 1,
            c->local.tm_mday,
            c->local.tm_hour,
            c->local.tm_min
        );
    }
    else if (c->page == ALARMS || c->page == TIMERS)
    {
        reminders(c, canvas);
        snprintf(
            status,
            sizeof(status),
            "%s",
            gui_text(
                "Reminders continue after closing Clock. Logging out clears them.",
                "关闭时钟后仍会提醒，注销后清除。"
            )
        );
    }
    else if (c->page == STOPWATCH)
    {
        stopwatch(c, canvas);
    }
    else if (c->page == WORLD && c->valid && c->world_valid)
    {
        label(c, canvas, mid, 76, gui_text("World clocks", "世界时钟"), 1, OK_THEME_TEXT);
        for (int i = 0; i < WORLD_ROWS; i++)
        {
            int y = 124 + i * 42;
            const struct ts_city* city = &ts_cities[(c->first_city + i) % TS_CITY_COUNT];
            const struct tm* date = &c->cities[i];
            if (!(i % 2))
            {
                gui_fill_round(canvas, 18, GUI_CONTENT_Y + y - 20, c->width - 36, 40, 6, OK_THEME_PAPER_HI);
            }
            label(c, canvas, 116, y, gui_text(city->en, city->zh), 0, OK_THEME_TEXT);
            char text[48];
            snprintf(text, sizeof(text), "%04d-%02d-%02d", date->tm_year + 1900, date->tm_mon + 1, date->tm_mday);
            label(c, canvas, mid, y, text, 0, OK_THEME_MUTED);
            snprintf(text, sizeof(text), "%02d:%02d", date->tm_hour, date->tm_min);
            label(c, canvas, c->width - 92, y, text, 1, OK_THEME_CINNABAR);
        }
    }
    else
    {
        label(c, canvas, mid, 212, gui_text("Time unavailable", "时间不可用"), 0, OK_THEME_MUTED);
    }
    gui_ui_draw(&c->ui, canvas);
    kit_frame(c->chrome, canvas, c->width, c->height, status);
}
