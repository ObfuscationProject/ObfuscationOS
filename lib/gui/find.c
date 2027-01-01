#include "find.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char fold(char c, int exact)
{
    return !exact && c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

static size_t advance(const gui_pattern* p, size_t n, char c)
{
    while (n && fold(p->text[n], p->exact) != c)
    {
        n = p->prefix[n - 1];
    }
    return n + (fold(p->text[n], p->exact) == c);
}

void gui_pattern_set(gui_pattern* p, const gui_widget* entry, int exact)
{
    p->length = entry->length <= GUI_ENTRY_LIMIT ? entry->length : 0;
    p->exact = exact;
    memcpy(p->text, entry->text, p->length);
    p->text[p->length] = 0;
    p->prefix[0] = 0;
    for (size_t i = 1; i < p->length; ++i)
    {
        p->prefix[i] = (uint16_t)advance(p, p->prefix[i - 1], fold(p->text[i], exact));
    }
}

/* Advance only as far as needed, even for a long run of combining marks. */
static int boundary(const char* text, size_t length, size_t* cursor, size_t at)
{
    if (at == length
        || (at && (unsigned char)text[at - 1] < 0x80 && (unsigned char)text[at] < 0x80 && text[at] != '\n'))
    {
        *cursor = at;
        return 1;
    }
    while (*cursor < at)
    {
        *cursor = gui_cluster_next(text, length, *cursor);
    }
    return *cursor == at;
}

static int word_edge(const char* text, size_t length, size_t at)
{
    if (!at || at == length)
    {
        return 1;
    }
    if ((unsigned char)text[at - 1] < 128 && (unsigned char)text[at] < 128)
    {
        return !gui_same_word(text[at - 1], text[at]);
    }
    size_t previous = at - 1;
    while (previous && ((unsigned char)text[previous] & 0xc0) == 0x80)
    {
        --previous;
    }
    uint32_t left, right;
    gui_utf8_next(text + previous, at - previous, &left);
    gui_utf8_next(text + at, length - at, &right);
    return !gui_same_word(left, right);
}

static size_t pattern_next(const gui_pattern* p, const char* text, size_t length, size_t start, int words)
{
    if (!p->length)
    {
        return length;
    }
    size_t left = start, right = start;
    for (size_t i = start, n = 0; i < length; ++i)
    {
        n = advance(p, n, fold(text[i], p->exact));
        if (n == p->length)
        {
            if (boundary(text, length, &left, i + 1 - n) && boundary(text, length, &right, i + 1)
                && (!words || (word_edge(text, length, i + 1 - n) && word_edge(text, length, i + 1))))
            {
                return i + 1 - n;
            }
            n = p->prefix[n - 1];
        }
    }
    return length;
}

size_t gui_pattern_next(const gui_pattern* p, const char* text, size_t length, size_t start)
{
    return pattern_next(p, text, length, start, 0);
}

void gui_find_clear(gui_find* bar)
{
    bar->current = bar->count = 0;
    bar->failed = 0;
}

static void scan(gui_find* bar, const char* text, size_t length, uint32_t base, int words)
{
    for (size_t at = 0; !bar->failed && (at = pattern_next(&bar->pattern, text, length, at, words)) < length;
         at += bar->pattern.length)
    {
        if (bar->count == bar->capacity)
        {
            size_t capacity = bar->capacity ? bar->capacity * 2 : 64;
            uint32_t* next = realloc(bar->offsets, capacity * sizeof(*next));
            if (!next)
            {
                bar->failed = 1;
                bar->count = 0;
                return;
            }
            bar->offsets = next;
            bar->capacity = capacity;
        }
        bar->offsets[bar->count++] = base + (uint32_t)at;
    }
}

void gui_find_scan(gui_find* bar, const char* text, size_t length, uint32_t base)
{
    scan(bar, text, length, base, 0);
}

void gui_find_scan_words(gui_find* bar, const char* text, size_t length)
{
    scan(bar, text, length, 0, 1);
}

void gui_find_count(gui_find* bar)
{
    char count[48];
    snprintf(count, sizeof(count), "%lu / %lu", bar->count ? bar->current + 1UL : 0UL, (unsigned long)bar->count);
    const char* text = bar->failed            ? gui_text("Out of memory", "内存不足")
                       : !bar->pattern.length ? gui_text("Type to find", "输入要查找的内容")
                       : !bar->count          ? gui_text("No matches", "未找到匹配项")
                                              : count;
    if (strcmp(bar->count_label->text, text))
    {
        gui_set_text(bar->count_label, text);
    }
}

void gui_find_step(gui_find* bar, int direction)
{
    if (bar->count)
    {
        bar->current = (bar->current + (direction < 0 ? bar->count - 1 : 1)) % bar->count;
    }
}

static void action(gui_widget* widget, int index, void* user)
{
    (void)index;
    gui_find* bar = user;
    if (widget == bar->match_case)
    {
        widget->primary = !widget->primary;
        gui_find_sync(bar);
    }
    else
    {
        bar->handle(
            bar->user,
            widget == bar->close      ? GUI_FIND_CLOSE
            : widget == bar->previous ? GUI_FIND_PREVIOUS
            : widget == bar->all      ? GUI_FIND_ALL
            : widget == bar->one      ? GUI_FIND_ONE
            : widget == bar->go       ? GUI_FIND_GO
                                      : GUI_FIND_NEXT
        );
    }
}

int gui_find_init(
    gui_find* bar,
    gui_ui* ui,
    int x,
    int y,
    int width,
    enum gui_find_mode option,
    gui_find_handler handle,
    void* user
)
{
    *bar = (gui_find){.handle = handle, .user = user};
    int right = x + width;
    int compact = width < 480;
    int buttons = compact ? y + 34 : y;
    int field_end = compact ? right - 36 : right - 320;
    if (field_end < x + 68)
    {
        field_end = x + 68;
    }
    bar->label = gui_label(ui, x, y, 48, 26, gui_text("Find", "查找"));
    bar->query = gui_entry(ui, x + 48, y, field_end - x - 48, 26, "", NULL, NULL);
    bar->height = buttons - y + 34;
    if (option == GUI_REPLACE || option == GUI_FILTER)
    {
        int top = y + bar->height;
        bar->extra_label = gui_label(
            ui,
            x,
            top,
            68,
            26,
            option == GUI_FILTER ? gui_text("Filter", "筛选") : gui_text("Replace", "替换")
        );
        bar->extra = gui_entry(ui, x + 68, top, width - 68 - (option == GUI_REPLACE ? 184 : 0), 26, "", NULL, NULL);
        if (option == GUI_REPLACE)
        {
            bar->one = gui_button(ui, right - 176, top, 80, 26, gui_text("Replace", "替换"), action, bar);
            bar->all = gui_button(ui, right - 88, top, 88, 26, gui_text("All", "全部替换"), action, bar);
        }
    }
    int end = compact ? right : right - 36;
    int count_width = width < 276 ? width - 132 : 144;
    if (count_width < 0)
    {
        count_width = 0;
    }
    int controls = end - count_width - 132;
    if (controls < x)
    {
        controls = x;
    }
    bar->previous = gui_button(ui, controls, buttons, 34, 26, "↑", action, bar);
    bar->next = gui_button(ui, controls + 42, buttons, 34, 26, "↓", action, bar);
    bar->match_case = gui_button(ui, controls + 84, buttons, 40, 26, "Aa", action, bar);
    bar->count_label = gui_label(ui, controls + 132, buttons, count_width, 26, "");
    if (option == GUI_REPLACE)
    {
        bar->go = gui_button(ui, right - 104, buttons, 60, 26, gui_text("Go", "转到"), action, bar);
    }
    bar->close = gui_button(ui, right - 28, y, 28, 26, "×", action, bar);
    if (!bar->label || !bar->query || !bar->previous || !bar->next || !bar->match_case || !bar->count_label
        || !bar->close || (option != GUI_FIND && (!bar->extra || !bar->extra_label))
        || (option == GUI_REPLACE && (!bar->one || !bar->all || !bar->go)))
    {
        return -1;
    }
    gui_find_show(bar, GUI_FIND_CLOSED);
    return 0;
}

void gui_find_free(gui_find* bar)
{
    free(bar->offsets);
    bar->offsets = NULL;
    bar->capacity = 0;
}

void gui_find_show(gui_find* bar, enum gui_find_mode mode)
{
    int visible = mode != GUI_FIND_CLOSED;
    int search = visible && mode != GUI_LINE;
    gui_ui* ui = bar->query->ui;
    gui_ui_pointer_cancel(ui);
    if (gui_focused(ui) == bar->query)
    {
        gui_ui_text_reset(ui);
    }
    bar->mode = mode;
    bar->label->visible = bar->query->visible = bar->close->visible = visible;
    bar->previous->visible = bar->next->visible = bar->match_case->visible = bar->count_label->visible = search;
    if (bar->extra)
    {
        bar->extra_label->visible = bar->extra->visible = mode == GUI_REPLACE || mode == GUI_FILTER;
    }
    if (bar->go)
    {
        bar->go->visible = mode == GUI_LINE;
        bar->one->visible = bar->all->visible = mode == GUI_REPLACE;
        gui_set_text(bar->label, mode == GUI_LINE ? gui_text("Line", "行号") : gui_text("Find", "查找"));
        if (mode == GUI_LINE)
        {
            gui_set_text(bar->query, "");
        }
        else if (strcmp(bar->query->text, bar->pattern.text))
        {
            gui_set_text(bar->query, bar->pattern.text);
        }
    }
    gui_find_clear(bar);
    ui->dirty = 1;
    if (visible)
    {
        gui_focus(ui, bar->query);
        bar->query->mark = 0;
        bar->query->caret = bar->query->length;
        bar->query->marked = 1;
        if (search)
        {
            bar->handle(bar->user, GUI_FIND_UPDATE);
        }
    }
}

void gui_find_sync(gui_find* bar)
{
    if (bar->mode == GUI_FIND_CLOSED || bar->mode == GUI_LINE)
    {
        return;
    }
    if (bar->pattern.exact != bar->match_case->primary || strcmp(bar->pattern.text, bar->query->text))
    {
        gui_pattern_set(&bar->pattern, bar->query, bar->match_case->primary);
        bar->handle(bar->user, GUI_FIND_UPDATE);
    }
}

int gui_find_key(gui_find* bar, const gui_key* key)
{
    gui_ui* ui = bar->query->ui;
    if (!bar->mode || key->pressed != 1 || ui->reserved || ui->menu_open >= 0)
    {
        return 0;
    }
    gui_widget* focused = gui_focused(ui);
    if (key->sym == GUI_KEY_ESCAPE)
    {
        bar->handle(bar->user, GUI_FIND_CLOSE);
    }
    else if (
        bar->mode != GUI_LINE && key->sym == GUI_KEY_CHAR && (key->mods & GUI_MOD_ALT)
        && (key->utf8[0] == 'c' || key->utf8[0] == 'C')
    )
    {
        action(bar->match_case, 0, bar);
    }
    else if (bar->mode != GUI_LINE && key->sym == GUI_KEY_F3)
    {
        bar->handle(bar->user, (key->mods & GUI_MOD_SHIFT) ? GUI_FIND_PREVIOUS : GUI_FIND_NEXT);
    }
    else if (key->sym == GUI_KEY_ENTER && (focused == bar->query || (focused && focused == bar->extra)))
    {
        bar->handle(
            bar->user,
            bar->mode == GUI_LINE                                    ? GUI_FIND_GO
            : bar->mode == GUI_REPLACE && (key->mods & GUI_MOD_CTRL) ? GUI_FIND_ALL
            : bar->mode == GUI_REPLACE && focused == bar->extra      ? GUI_FIND_ONE
            : (key->mods & GUI_MOD_SHIFT)                            ? GUI_FIND_PREVIOUS
                                                                     : GUI_FIND_NEXT
        );
    }
    else
    {
        return 0;
    }
    return 1;
}
