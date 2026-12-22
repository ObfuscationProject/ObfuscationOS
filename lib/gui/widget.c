/*
 * okgui widgets: label, button, text entry, list, scroll view and menu, with
 * keyboard focus and pointer routing. Widgets live in a fixed array of the
 * UI and dispatch on their kind (no per-widget function tables): the set is
 * closed and small, so a switch keeps every behaviour in one place.
 */
#include "gui.h"

#include <stdlib.h>
#include <string.h>

#define PADDING 8
#define ROW_PADDING 6
#define BTN_LEFT 0x110u

void gui_ui_init(gui_ui *ui, gui_fontset *fonts)
{
    memset(ui, 0, sizeof(*ui));
    ui->fonts = fonts;
    ui->focus = -1;
    ui->menu_open = -1;
    ui->dirty = 1;
}

void gui_list_clear(gui_widget *widget)
{
    for (int index = 0; index < widget->item_count; ++index)
        free(widget->items[index]);
    widget->item_count = 0;
    widget->selected = 0;
    widget->top = 0;
    if (widget->ui)
        widget->ui->dirty = 1;
}

void gui_ui_free(gui_ui *ui)
{
    for (int index = 0; index < ui->count; ++index) {
        gui_widget *widget = &ui->widgets[index];
        gui_list_clear(widget);
        free(widget->items);
        free(widget->text);
    }
    ui->count = 0;
}

int gui_set_text(gui_widget *widget, const char *text)
{
    size_t length = strlen(text);
    if (length + 1 > widget->capacity) {
        char *next = realloc(widget->text, length + 1);
        if (!next)
            return -1;
        widget->text = next;
        widget->capacity = length + 1;
    }
    memcpy(widget->text, text, length + 1);
    widget->length = length;
    if (widget->caret > length)
        widget->caret = length;
    if (widget->ui)
        widget->ui->dirty = 1;
    return 0;
}

static gui_widget *add(gui_ui *ui, enum gui_widget_kind kind, int x, int y, int width, int height, const char *text)
{
    if (ui->count >= GUI_MAX_WIDGETS)
        return NULL;
    gui_widget *widget = &ui->widgets[ui->count++];
    memset(widget, 0, sizeof(*widget));
    widget->kind = kind;
    widget->x = x;
    widget->y = y;
    widget->width = width;
    widget->height = height;
    widget->visible = 1;
    widget->ui = ui;
    if (gui_set_text(widget, text ? text : "")) {
        --ui->count;
        return NULL;
    }
    return widget;
}

gui_widget *gui_label(gui_ui *ui, int x, int y, int width, int height, const char *text)
{
    return add(ui, GUI_LABEL, x, y, width, height, text);
}

gui_widget *gui_button(gui_ui *ui, int x, int y, int width, int height, const char *text, gui_action action,
                       void *user)
{
    gui_widget *widget = add(ui, GUI_BUTTON, x, y, width, height, text);
    if (widget) {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget *gui_entry(gui_ui *ui, int x, int y, int width, int height, const char *text, gui_action action,
                      void *user)
{
    gui_widget *widget = add(ui, GUI_ENTRY, x, y, width, height, text);
    if (widget) {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
        widget->caret = widget->length;
    }
    return widget;
}

gui_widget *gui_secret_field(gui_ui *ui, int x, int y, int width, int height, gui_secret *secret, gui_action action,
                             void *user)
{
    gui_widget *widget = add(ui, GUI_SECRET, x, y, width, height, NULL);
    if (widget) {
        widget->focusable = 1;
        widget->secret = secret;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget *gui_list(gui_ui *ui, int x, int y, int width, int height, gui_action action, void *user)
{
    gui_widget *widget = add(ui, GUI_LIST, x, y, width, height, NULL);
    if (widget) {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget *gui_scroll(gui_ui *ui, int x, int y, int width, int height,
                       void (*draw_content)(gui_widget *, gui_canvas *, int, int, void *), void *user)
{
    gui_widget *widget = add(ui, GUI_SCROLL, x, y, width, height, NULL);
    if (widget) {
        widget->focusable = 1;
        widget->draw_content = draw_content;
        widget->user = user;
    }
    return widget;
}

gui_widget *gui_segmented(gui_ui *ui, int x, int y, int width, int height, gui_action action, void *user)
{
    gui_widget *widget = add(ui, GUI_SEGMENTED, x, y, width, height, NULL);
    if (widget) {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget *gui_menu(gui_ui *ui, gui_widget *anchor, gui_action action, void *user)
{
    gui_widget *widget = add(ui, GUI_MENU, anchor->x, anchor->y + anchor->height, 0, 0, NULL);
    if (widget) {
        widget->visible = 0;
        widget->anchor = anchor;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

int gui_list_add(gui_widget *widget, const char *text)
{
    if (widget->item_count == widget->item_capacity) {
        int grown = widget->item_capacity ? widget->item_capacity * 2 : 16;
        char **next = realloc(widget->items, (size_t)grown * sizeof(*next));
        if (!next)
            return -1;
        widget->items = next;
        widget->item_capacity = grown;
    }
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (!copy)
        return -1;
    memcpy(copy, text, length + 1);
    widget->items[widget->item_count++] = copy;
    if (widget->kind == GUI_MENU) {
        /* A menu sizes itself to its widest item. */
        int width = gui_text_width(widget->ui->fonts, text, length) + 4 * PADDING;
        if (width > widget->width)
            widget->width = width;
        widget->height = widget->item_count * (gui_fontset_line_height(widget->ui->fonts) + ROW_PADDING) + 4;
    }
    if (widget->ui)
        widget->ui->dirty = 1;
    return 0;
}

static int index_of(gui_ui *ui, gui_widget *widget)
{
    return widget ? (int)(widget - ui->widgets) : -1;
}

void gui_focus(gui_ui *ui, gui_widget *widget)
{
    int index = index_of(ui, widget);
    if (index != ui->focus) {
        ui->focus = index;
        ui->dirty = 1;
    }
}

gui_widget *gui_focused(gui_ui *ui)
{
    return ui->focus >= 0 ? &ui->widgets[ui->focus] : NULL;
}

static int row_height(gui_ui *ui)
{
    return gui_fontset_line_height(ui->fonts) + ROW_PADDING;
}

int gui_row_height(gui_ui *ui) { return row_height(ui); }

static int visible_rows(gui_widget *widget)
{
    int rows = (widget->height - 4) / row_height(widget->ui);
    return rows > 0 ? rows : 1;
}

void gui_scroll_to(gui_widget *scroll, int offset)
{
    int limit = scroll->content_height - (scroll->height - 4);
    if (offset > limit)
        offset = limit;
    if (offset < 0)
        offset = 0;
    if (offset != scroll->offset) {
        scroll->offset = offset;
        scroll->ui->dirty = 1;
    }
}

static int baseline_in(gui_ui *ui, int y, int height)
{
    int line = gui_fontset_line_height(ui->fonts);
    return y + (height - line) / 2 + gui_fontset_ascent(ui->fonts);
}

/* A control's box: a hard shadow when it has one, the fill, and an ink
 * border (a 2 px cinnabar one with the focus). */
static void control_box(gui_canvas *canvas, const gui_widget *widget, int dx, int dy, uint32_t fill, int focused,
                        int shadow)
{
    if (shadow)
        gui_box_shadow(canvas, widget->x, widget->y, widget->width, widget->height, OK_THEME_RADIUS_CONTROL,
                       shadow, OK_THEME_SHADOW);
    gui_box(canvas, widget->x + dx, widget->y + dy, widget->width, widget->height, OK_THEME_RADIUS_CONTROL, fill,
            focused ? GUI_ACCENT : GUI_BORDER, focused ? OK_THEME_BORDER_FOCUS : OK_THEME_BORDER_CONTROL);
}

static void draw_entry(gui_ui *ui, gui_widget *widget, gui_canvas *canvas, int focused)
{
    control_box(canvas, widget, 0, 0, GUI_SURFACE, focused, 0);
    int inner = widget->width - 2 * PADDING;
    int caret = gui_text_caret_x(ui->fonts, widget->text, widget->length, widget->caret);
    if (caret - widget->scroll_x > inner)
        widget->scroll_x = caret - inner;
    if (caret < widget->scroll_x)
        widget->scroll_x = caret;
    gui_canvas_clip(canvas, widget->x + PADDING, widget->y + 2, inner + 2, widget->height - 4);
    int baseline = baseline_in(ui, widget->y, widget->height);
    gui_draw_text(canvas, ui->fonts, widget->x + PADDING - widget->scroll_x, baseline, widget->text, widget->length,
                  GUI_TEXT);
    if (focused)
        gui_fill(canvas, widget->x + PADDING + caret - widget->scroll_x, baseline - gui_fontset_ascent(ui->fonts), 2,
                 gui_fontset_line_height(ui->fonts), GUI_ACCENT);
    gui_canvas_unclip(canvas);
}

static void draw_secret(gui_widget *widget, gui_canvas *canvas, int focused)
{
    control_box(canvas, widget, 0, 0, GUI_SURFACE, focused, 0);
    /* A dot per character, the last ones when they do not all fit. */
    const int step = 12, middle = widget->y + widget->height / 2;
    int fit = (widget->width - 2 * PADDING - 4) / step, count = (int)widget->secret->length;
    if (count > fit)
        count = fit;
    int x = widget->x + PADDING + 2;
    for (int index = 0; index < count; ++index, x += step)
        gui_disc(canvas, (x + 4) * GUI_UNIT, middle * GUI_UNIT, 4 * GUI_UNIT, GUI_TEXT);
    if (focused)
        gui_fill(canvas, x + (count ? 1 : 0), widget->y + 8, 2, widget->height - 16, GUI_ACCENT);
}

static void draw_rows(gui_ui *ui, gui_widget *widget, gui_canvas *canvas, int focused, int menu)
{
    int height = row_height(ui);
    int rows = menu ? widget->item_count : visible_rows(widget);
    gui_canvas_clip(canvas, widget->x + 2, widget->y + 2, widget->width - 4, widget->height - 4);
    for (int row = 0; row < rows && widget->top + row < widget->item_count; ++row) {
        int item = widget->top + row;
        int y = widget->y + 2 + row * height;
        uint32_t colour = GUI_TEXT;
        if (item == widget->selected) {
            /* The selection with the focus is ink with paper text, as the
             * selected segment of a toggle; without it, aged. */
            gui_fill(canvas, widget->x + 2, y, widget->width - 4, height, focused ? OK_THEME_INK : GUI_SELECTED_BG);
            if (focused)
                colour = OK_THEME_PAPER_HI;
        }
        gui_draw_text(canvas, ui->fonts, widget->x + PADDING, baseline_in(ui, y, height), widget->items[item],
                      strlen(widget->items[item]), colour);
    }
    gui_canvas_unclip(canvas);
}

static void draw_segmented(gui_ui *ui, gui_widget *widget, gui_canvas *canvas, int focused)
{
    control_box(canvas, widget, 0, 0, OK_THEME_PAPER_HI, focused, OK_THEME_SHADOW_BUTTON);
    if (!widget->item_count)
        return;
    int inset = focused ? OK_THEME_BORDER_FOCUS : OK_THEME_BORDER_CONTROL;
    int inner = widget->width - 2 * inset;
    for (int item = 0; item < widget->item_count; ++item) {
        int x0 = widget->x + inset + inner * item / widget->item_count;
        int x1 = widget->x + inset + inner * (item + 1) / widget->item_count;
        uint32_t colour = GUI_TEXT;
        if (item == widget->selected) {
            gui_fill_round(canvas, x0, widget->y + inset, x1 - x0, widget->height - 2 * inset,
                           OK_THEME_RADIUS_CONTROL - inset, OK_THEME_INK);
            colour = OK_THEME_PAPER_HI;
        } else if (item > 0 && item - 1 != widget->selected) {
            gui_fill(canvas, x0, widget->y + 6, 1, widget->height - 12, OK_THEME_AGED_LINE);
        }
        gui_fontset *fonts = item == widget->selected && ui->bold ? ui->bold : ui->fonts;
        size_t length = strlen(widget->items[item]);
        int width = gui_text_width(fonts, widget->items[item], length);
        gui_canvas_clip(canvas, x0, widget->y + inset, x1 - x0, widget->height - 2 * inset);
        gui_draw_text(canvas, fonts, x0 + (x1 - x0 - width) / 2, baseline_in(ui, widget->y, widget->height),
                      widget->items[item], length, colour);
        gui_canvas_unclip(canvas);
    }
}

static void draw_widget(gui_ui *ui, gui_widget *widget, gui_canvas *canvas)
{
    int focused = index_of(ui, widget) == ui->focus;
    switch (widget->kind) {
    case GUI_LABEL:
        gui_canvas_clip(canvas, widget->x, widget->y, widget->width, widget->height);
        gui_draw_text(canvas, ui->fonts, widget->x, baseline_in(ui, widget->y, widget->height), widget->text,
                      widget->length, GUI_TEXT);
        gui_canvas_unclip(canvas);
        break;
    case GUI_BUTTON: {
        /* A hard 3 px shadow; pressed, the button sits on it. Primary:
         * cinnabar with bold paper text; secondary: paper. */
        int shift = widget->pressed ? OK_THEME_SHADOW_BUTTON : 0;
        if (!widget->pressed)
            gui_box_shadow(canvas, widget->x, widget->y, widget->width, widget->height, OK_THEME_RADIUS_CONTROL,
                           OK_THEME_SHADOW_BUTTON, OK_THEME_SHADOW);
        uint32_t fill = widget->primary ? OK_THEME_CINNABAR : widget->dark ? OK_THEME_DAI : OK_THEME_PAPER_HI;
        uint32_t border = focused ? (widget->primary ? OK_THEME_INK : GUI_ACCENT)
                          : widget->dark ? OK_THEME_LINE_DARK : GUI_BORDER;
        uint32_t colour = widget->primary || widget->dark ? OK_THEME_PAPER_HI : GUI_TEXT;
        if (widget->disabled) {
            fill = widget->dark ? OK_THEME_DAI : OK_THEME_AGED;
            colour = widget->dark ? OK_THEME_SMOKE : OK_THEME_MUTED_ON_AGED;
        }
        gui_box(canvas, widget->x + shift, widget->y + shift, widget->width, widget->height, OK_THEME_RADIUS_CONTROL,
                fill, border, focused ? OK_THEME_BORDER_FOCUS : OK_THEME_BORDER_CONTROL);
        gui_fontset *fonts = widget->primary && ui->bold ? ui->bold : ui->fonts;
        const int glyph = 18, before = widget->icon ? glyph + PADDING : 0;
        int width = gui_text_width(fonts, widget->text, widget->length) + before;
        int x = widget->x + shift + (widget->width - width) / 2;
        gui_canvas_clip(canvas, widget->x + shift + 2, widget->y + shift + 2, widget->width - 4, widget->height - 4);
        if (widget->icon)
            gui_icon_draw(canvas, widget->icon - 1, x, widget->y + shift + (widget->height - glyph) / 2, glyph, colour,
                          widget->disabled ? colour : widget->dark ? OK_THEME_GAMBOGE : GUI_ACCENT);
        gui_draw_text(canvas, fonts, x + before, baseline_in(ui, widget->y + shift, widget->height), widget->text,
                      widget->length, colour);
        gui_canvas_unclip(canvas);
        break;
    }
    case GUI_ENTRY:
        draw_entry(ui, widget, canvas, focused);
        break;
    case GUI_SECRET:
        draw_secret(widget, canvas, focused);
        break;
    case GUI_LIST:
        control_box(canvas, widget, 0, 0, GUI_SURFACE, focused, 0);
        draw_rows(ui, widget, canvas, focused, 0);
        break;
    case GUI_SCROLL: {
        control_box(canvas, widget, 0, 0, GUI_SURFACE, focused, 0);
        gui_canvas_clip(canvas, widget->x + 2, widget->y + 2, widget->width - 10, widget->height - 4);
        if (widget->draw_content)
            widget->draw_content(widget, canvas, widget->x + 2, widget->y + 2 - widget->offset, widget->user);
        gui_canvas_unclip(canvas);
        int view = widget->height - 4;
        if (widget->content_height > view) {
            int thumb = view * view / widget->content_height;
            if (thumb < 12)
                thumb = 12;
            int travel = view - thumb;
            int y = widget->y + 2 + travel * widget->offset / (widget->content_height - view);
            gui_fill_round(canvas, widget->x + widget->width - 8, y, 4, thumb, 2, GUI_TEXT_SECONDARY);
        }
        break;
    }
    case GUI_MENU:
        gui_box_shadow(canvas, widget->x, widget->y, widget->width, widget->height, OK_THEME_RADIUS_CONTROL,
                       OK_THEME_SHADOW_BUTTON, OK_THEME_SHADOW);
        gui_box(canvas, widget->x, widget->y, widget->width, widget->height, OK_THEME_RADIUS_CONTROL, GUI_SURFACE,
                GUI_BORDER, OK_THEME_BORDER_CONTROL);
        draw_rows(ui, widget, canvas, 1, 1);
        break;
    case GUI_SEGMENTED:
        draw_segmented(ui, widget, canvas, focused);
        break;
    }
}

void gui_ui_draw(gui_ui *ui, gui_canvas *canvas)
{
    for (int index = 0; index < ui->count; ++index)
        if (ui->widgets[index].visible && ui->widgets[index].kind != GUI_MENU)
            draw_widget(ui, &ui->widgets[index], canvas);
    if (ui->menu_open >= 0)
        draw_widget(ui, &ui->widgets[ui->menu_open], canvas);
    ui->dirty = 0;
}

static void close_menu(gui_ui *ui)
{
    if (ui->menu_open >= 0) {
        ui->widgets[ui->menu_open].visible = 0;
        ui->menu_open = -1;
        ui->dirty = 1;
    }
}

static void open_menu(gui_ui *ui, gui_widget *menu)
{
    menu->visible = 1;
    menu->selected = 0;
    ui->menu_open = index_of(ui, menu);
    ui->dirty = 1;
}

void gui_menu_toggle(gui_ui *ui, gui_widget *menu)
{
    if (ui->menu_open == index_of(ui, menu))
        close_menu(ui);
    else
        open_menu(ui, menu);
}

static gui_widget *menu_of(gui_ui *ui, gui_widget *anchor)
{
    for (int index = 0; index < ui->count; ++index)
        if (ui->widgets[index].kind == GUI_MENU && ui->widgets[index].anchor == anchor)
            return &ui->widgets[index];
    return NULL;
}

static void activate(gui_ui *ui, gui_widget *widget, int index)
{
    if (widget->disabled)
        return;
    if (widget->kind == GUI_BUTTON) {
        gui_widget *menu = menu_of(ui, widget);
        if (menu) {
            if (ui->menu_open == index_of(ui, menu))
                close_menu(ui);
            else
                open_menu(ui, menu);
            return;
        }
    }
    if (widget->kind == GUI_MENU)
        close_menu(ui);
    if (widget->action)
        widget->action(widget, index, widget->user);
    ui->dirty = 1;
}

static void focus_step(gui_ui *ui, int step)
{
    for (int tries = 1; tries <= ui->count; ++tries) {
        int index = ((ui->focus < 0 ? (step > 0 ? -1 : 0) : ui->focus) + step * tries + ui->count * 2) % ui->count;
        gui_widget *widget = &ui->widgets[index];
        if (widget->focusable && widget->visible && !widget->disabled) {
            gui_focus(ui, widget);
            return;
        }
    }
}

static size_t previous_boundary(const char *text, size_t offset)
{
    while (offset > 0) {
        --offset;
        if (((unsigned char)text[offset] & 0xc0u) != 0x80u)
            break;
    }
    return offset;
}

static size_t next_boundary(const char *text, size_t length, size_t offset)
{
    uint32_t codepoint;
    return offset < length ? offset + gui_utf8_next(text + offset, length - offset, &codepoint) : length;
}

static int entry_key(gui_widget *widget, const gui_key *key)
{
    switch (key->sym) {
    case GUI_KEY_CHAR: {
        if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
            return 0;
        size_t add_length = strlen(key->utf8);
        if (widget->length + add_length + 1 > widget->capacity) {
            size_t grown = (widget->length + add_length + 1) * 2;
            char *next = realloc(widget->text, grown);
            if (!next)
                return 1;
            widget->text = next;
            widget->capacity = grown;
        }
        memmove(widget->text + widget->caret + add_length, widget->text + widget->caret,
                widget->length - widget->caret + 1);
        memcpy(widget->text + widget->caret, key->utf8, add_length);
        widget->length += add_length;
        widget->caret += add_length;
        return 1;
    }
    case GUI_KEY_BACKSPACE:
        if (widget->caret > 0) {
            size_t start = previous_boundary(widget->text, widget->caret);
            memmove(widget->text + start, widget->text + widget->caret, widget->length - widget->caret + 1);
            widget->length -= widget->caret - start;
            widget->caret = start;
        }
        return 1;
    case GUI_KEY_DELETE:
        if (widget->caret < widget->length) {
            size_t end = next_boundary(widget->text, widget->length, widget->caret);
            memmove(widget->text + widget->caret, widget->text + end, widget->length - end + 1);
            widget->length -= end - widget->caret;
        }
        return 1;
    case GUI_KEY_LEFT: widget->caret = previous_boundary(widget->text, widget->caret); return 1;
    case GUI_KEY_RIGHT: widget->caret = next_boundary(widget->text, widget->length, widget->caret); return 1;
    case GUI_KEY_HOME: widget->caret = 0; return 1;
    case GUI_KEY_END: widget->caret = widget->length; return 1;
    case GUI_KEY_ENTER:
        activate(widget->ui, widget, 0);
        return 1;
    default:
        return 0;
    }
}

static void keep_visible(gui_widget *widget, int rows)
{
    if (widget->selected < widget->top)
        widget->top = widget->selected;
    if (widget->selected >= widget->top + rows)
        widget->top = widget->selected - rows + 1;
}

static int rows_key(gui_widget *widget, const gui_key *key, int rows)
{
    int before = widget->selected;
    switch (key->sym) {
    case GUI_KEY_UP: --widget->selected; break;
    case GUI_KEY_DOWN: ++widget->selected; break;
    case GUI_KEY_HOME: widget->selected = 0; break;
    case GUI_KEY_END: widget->selected = widget->item_count - 1; break;
    case GUI_KEY_PAGE_UP: widget->selected -= rows; break;
    case GUI_KEY_PAGE_DOWN: widget->selected += rows; break;
    case GUI_KEY_ENTER:
        if (widget->item_count)
            activate(widget->ui, widget, widget->selected);
        return 1;
    default: return 0;
    }
    if (widget->selected >= widget->item_count)
        widget->selected = widget->item_count - 1;
    if (widget->selected < 0)
        widget->selected = 0;
    keep_visible(widget, rows);
    (void)before;
    return 1;
}

int gui_ui_key(gui_ui *ui, const gui_key *key)
{
    if (!key->pressed || key->sym == GUI_KEY_MODIFIER || key->sym == GUI_KEY_NONE)
        return 0;
    if (ui->menu_open >= 0) {
        gui_widget *menu = &ui->widgets[ui->menu_open];
        if (key->sym == GUI_KEY_ESCAPE) {
            close_menu(ui);
            return 1;
        }
        int used = rows_key(menu, key, menu->item_count);
        ui->dirty = 1;
        return used || 1; /* an open menu takes every key */
    }
    if (key->sym == GUI_KEY_TAB) {
        focus_step(ui, (key->mods & GUI_MOD_SHIFT) ? -1 : 1);
        return 1;
    }
    gui_widget *widget = gui_focused(ui);
    if (!widget)
        return 0;
    int used = 0;
    switch (widget->kind) {
    case GUI_BUTTON:
        if (key->sym == GUI_KEY_ENTER || (key->sym == GUI_KEY_CHAR && key->utf8[0] == ' ')) {
            activate(ui, widget, 0);
            used = 1;
        }
        break;
    case GUI_ENTRY:
        used = entry_key(widget, key);
        break;
    case GUI_SECRET:
        if (key->sym == GUI_KEY_ENTER) {
            activate(ui, widget, 0);
            used = 1;
        } else if (!widget->disabled) {
            used = gui_secret_key(widget->secret, key);
        }
        break;
    case GUI_LIST:
        used = rows_key(widget, key, visible_rows(widget));
        break;
    case GUI_SEGMENTED: {
        /* Left and Right choose a segment at once (no Enter needed). */
        int step = key->sym == GUI_KEY_LEFT ? -1 : key->sym == GUI_KEY_RIGHT ? 1 : 0;
        int next = widget->selected + step;
        if (step && next >= 0 && next < widget->item_count) {
            widget->selected = next;
            activate(ui, widget, next);
        }
        used = step != 0;
        break;
    }
    case GUI_SCROLL:
        used = widget->content_key && widget->content_key(widget, key, widget->user);
        if (!used) {
            int page = widget->height - 4;
            int line = row_height(ui);
            used = 1;
            switch (key->sym) {
            case GUI_KEY_UP: gui_scroll_to(widget, widget->offset - line); break;
            case GUI_KEY_DOWN: gui_scroll_to(widget, widget->offset + line); break;
            case GUI_KEY_PAGE_UP: gui_scroll_to(widget, widget->offset - page); break;
            case GUI_KEY_PAGE_DOWN: gui_scroll_to(widget, widget->offset + page); break;
            default: used = 0; break;
            }
        }
        break;
    default:
        break;
    }
    if (used)
        ui->dirty = 1;
    return used;
}

static int inside(const gui_widget *widget, int x, int y)
{
    return widget->visible && x >= widget->x && y >= widget->y && x < widget->x + widget->width &&
           y < widget->y + widget->height;
}

int gui_ui_pointer_button(gui_ui *ui, int x, int y, uint32_t button, int pressed)
{
    ui->pointer_x = x;
    ui->pointer_y = y;
    if (button != BTN_LEFT)
        return 0;
    if (ui->menu_open >= 0) {
        gui_widget *menu = &ui->widgets[ui->menu_open];
        if (!pressed)
            return 1;
        if (inside(menu, x, y)) {
            int item = (y - menu->y - 2) / row_height(ui);
            if (item >= 0 && item < menu->item_count) {
                menu->selected = item;
                activate(ui, menu, item);
            }
            return 1;
        }
        if (!inside(menu->anchor, x, y)) {
            close_menu(ui);
            return 1;
        }
    }
    for (int index = ui->count - 1; index >= 0; --index) {
        gui_widget *widget = &ui->widgets[index];
        if (widget->kind == GUI_MENU || widget->disabled || !inside(widget, x, y))
            continue;
        if (widget->focusable && pressed)
            gui_focus(ui, widget);
        switch (widget->kind) {
        case GUI_BUTTON:
            if (pressed) {
                widget->pressed = 1;
            } else if (widget->pressed) {
                widget->pressed = 0;
                activate(ui, widget, 0);
            }
            break;
        case GUI_ENTRY:
            if (pressed)
                widget->caret = gui_text_offset_at(ui->fonts, widget->text, widget->length,
                                                   x - widget->x - PADDING + widget->scroll_x);
            break;
        case GUI_LIST:
            if (pressed) {
                int item = widget->top + (y - widget->y - 2) / row_height(ui);
                if (item >= 0 && item < widget->item_count)
                    widget->selected = item;
            }
            break;
        case GUI_SEGMENTED:
            if (pressed && widget->item_count) {
                int item = (x - widget->x) * widget->item_count / widget->width;
                if (item >= 0 && item < widget->item_count && item != widget->selected) {
                    widget->selected = item;
                    activate(ui, widget, item);
                }
            }
            break;
        case GUI_SCROLL:
            if (pressed && widget->content_click)
                widget->content_click(widget, x - widget->x - 2, y - widget->y - 2 + widget->offset, widget->user);
            break;
        default:
            break;
        }
        ui->dirty = 1;
        return 1;
    }
    /* A release outside the pressed button cancels it. */
    for (int index = 0; index < ui->count; ++index)
        ui->widgets[index].pressed = 0;
    return 0;
}

int gui_ui_wheel(gui_ui *ui, int x, int y, int steps)
{
    for (int index = ui->count - 1; index >= 0; --index) {
        gui_widget *widget = &ui->widgets[index];
        if (widget->kind == GUI_MENU || !inside(widget, x, y))
            continue;
        if (widget->kind == GUI_SCROLL) {
            gui_scroll_to(widget, widget->offset + steps * 3 * row_height(ui));
            return 1;
        }
        if (widget->kind == GUI_LIST) {
            int limit = widget->item_count - visible_rows(widget);
            widget->top += steps * 3;
            if (widget->top > limit)
                widget->top = limit;
            if (widget->top < 0)
                widget->top = 0;
            ui->dirty = 1;
            return 1;
        }
    }
    return 0;
}
