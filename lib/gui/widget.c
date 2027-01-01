/*
 * okgui widgets: label, button, text entry, list, scroll view and menu, with
 * keyboard focus and pointer routing. Widgets live in a fixed array of the
 * UI and dispatch on their kind (no per-widget function tables): the set is
 * closed and small, so a switch keeps every behaviour in one place.
 */
#include "controls.h"

#include <stdlib.h>
#include <string.h>

#define PADDING 8
#define ROW_PADDING 6
#define BTN_LEFT 0x110u

void gui_ui_init(gui_ui* ui, gui_fontset* fonts)
{
    memset(ui, 0, sizeof(*ui));
    ui->fonts = fonts;
    ui->focus = -1;
    ui->menu_open = -1;
    ui->drag = -1;
    ui->paste_target = -1;
    ui->dirty = 1;
}

void gui_list_clear(gui_widget* widget)
{
    for (int index = 0; index < widget->item_count; ++index)
    {
        free(widget->items[index]);
    }
    widget->item_count = widget->hidden_rows = 0;
    widget->selected = 0;
    widget->top = 0;
    if (widget->ui)
    {
        widget->ui->dirty = 1;
    }
}

void gui_ui_free(gui_ui* ui)
{
    gui_ui_text_cancel(ui);
    for (int index = 0; index < ui->count; ++index)
    {
        gui_widget* widget = &ui->widgets[index];
        gui_list_clear(widget);
        free(widget->items);
        free(widget->text);
    }
    ui->count = 0;
}

int gui_set_text(gui_widget* widget, const char* text)
{
    size_t length = strlen(text);
    if (length + 1 > widget->capacity)
    {
        char* next = realloc(widget->text, length + 1);
        if (!next)
        {
            return -1;
        }
        widget->text = next;
        widget->capacity = length + 1;
    }
    if (widget->ui && widget->kind == GUI_ENTRY && gui_focused(widget->ui) == widget)
    {
        gui_ui_text_reset(widget->ui);
    }
    if (widget->kind == GUI_ENTRY && widget->ui)
    {
        ++widget->ui->revision;
    }
    memmove(widget->text, text, length + 1);
    widget->length = length;
    widget->caret = gui_cluster_floor(widget->text, length, widget->caret);
    widget->marked = 0;
    if (widget->ui)
    {
        widget->ui->dirty = 1;
    }
    return 0;
}

static gui_widget* add(gui_ui* ui, enum gui_widget_kind kind, int x, int y, int width, int height, const char* text)
{
    if (ui->count >= GUI_MAX_WIDGETS)
    {
        return NULL;
    }
    gui_widget* widget = &ui->widgets[ui->count++];
    memset(widget, 0, sizeof(*widget));
    widget->kind = kind;
    widget->x = x;
    widget->y = y;
    widget->width = width;
    widget->height = height;
    widget->visible = 1;
    widget->ui = ui;
    if (gui_set_text(widget, text ? text : ""))
    {
        --ui->count;
        return NULL;
    }
    return widget;
}

gui_widget* gui_label(gui_ui* ui, int x, int y, int width, int height, const char* text)
{
    return add(ui, GUI_LABEL, x, y, width, height, text);
}

gui_widget* gui_button(gui_ui* ui, int x, int y, int width, int height, const char* text, gui_action action, void* user)
{
    gui_widget* widget = add(ui, GUI_BUTTON, x, y, width, height, text);
    if (widget)
    {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget* gui_entry(gui_ui* ui, int x, int y, int width, int height, const char* text, gui_action action, void* user)
{
    gui_widget* widget = add(ui, GUI_ENTRY, x, y, width, height, text);
    if (widget)
    {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
        widget->caret = widget->length;
    }
    return widget;
}

gui_widget* gui_secret_field(
    gui_ui* ui,
    int x,
    int y,
    int width,
    int height,
    gui_secret* secret,
    gui_action action,
    void* user
)
{
    gui_widget* widget = add(ui, GUI_SECRET, x, y, width, height, NULL);
    if (widget)
    {
        widget->focusable = 1;
        widget->password = secret;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget* gui_list(gui_ui* ui, int x, int y, int width, int height, gui_action action, void* user)
{
    gui_widget* widget = add(ui, GUI_LIST, x, y, width, height, NULL);
    if (widget)
    {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget* gui_scroll(
    gui_ui* ui,
    int x,
    int y,
    int width,
    int height,
    void (*draw_content)(gui_widget*, gui_canvas*, int, int, void*),
    void* user
)
{
    gui_widget* widget = add(ui, GUI_SCROLL, x, y, width, height, NULL);
    if (widget)
    {
        widget->focusable = 1;
        widget->draw_content = draw_content;
        widget->user = user;
    }
    return widget;
}

gui_widget* gui_segmented(gui_ui* ui, int x, int y, int width, int height, gui_action action, void* user)
{
    gui_widget* widget = add(ui, GUI_SEGMENTED, x, y, width, height, NULL);
    if (widget)
    {
        widget->focusable = 1;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

gui_widget* gui_menu(gui_ui* ui, gui_widget* anchor, gui_action action, void* user)
{
    gui_widget* widget = add(ui, GUI_MENU, anchor->x, anchor->y + anchor->height, 0, 0, NULL);
    if (widget)
    {
        widget->visible = 0;
        widget->anchor = anchor;
        widget->action = action;
        widget->user = user;
    }
    return widget;
}

int gui_list_add(gui_widget* widget, const char* text)
{
    if (widget->item_count == widget->item_capacity)
    {
        int grown = widget->item_capacity ? widget->item_capacity * 2 : 16;
        char** next = realloc(widget->items, (size_t)grown * sizeof(*next));
        if (!next)
        {
            return -1;
        }
        widget->items = next;
        widget->item_capacity = grown;
    }
    size_t length = strlen(text);
    char* copy = malloc(length + 1);
    if (!copy)
    {
        return -1;
    }
    memcpy(copy, text, length + 1);
    widget->items[widget->item_count++] = copy;
    if (widget->kind == GUI_MENU)
    {
        /* A menu sizes itself to its widest item. */
        int width = gui_text_width(widget->ui->fonts, text, length) + 4 * PADDING;
        if (width > widget->width)
        {
            widget->width = width;
        }
        widget->height = widget->item_count * (gui_fontset_line_height(widget->ui->fonts) + ROW_PADDING) + 4;
    }
    if (widget->ui)
    {
        widget->ui->dirty = 1;
    }
    return 0;
}

static int index_of(gui_ui* ui, gui_widget* widget)
{
    return widget ? (int)(widget - ui->widgets) : -1;
}

void gui_focus(gui_ui* ui, gui_widget* widget)
{
    int index = index_of(ui, widget);
    if (index != ui->focus)
    {
        ui->prefix.text[0] = 0;
        ui->focus = index;
        ui->dirty = 1;
        gui_ui_text_reset(ui);
    }
}

gui_widget* gui_focused(gui_ui* ui)
{
    return ui->focus >= 0 ? &ui->widgets[ui->focus] : NULL;
}

static int row_height(gui_ui* ui)
{
    return gui_fontset_line_height(ui->fonts) + ROW_PADDING;
}

int gui_row_height(gui_ui* ui)
{
    return row_height(ui);
}

int kit_visible_rows(const gui_widget* widget)
{
    int rows = (widget->height - 4) / row_height(widget->ui);
    return rows > 0 ? rows : 1;
}

int kit_row_at(const gui_widget* widget, int x, int y)
{
    if (x < widget->x + 2 || x >= widget->x + widget->width - 2 || y < widget->y + 2
        || y >= widget->y + widget->height - 2)
    {
        return -1;
    }
    int row = (y - widget->y - 2) / row_height(widget->ui);
    int item = widget->top + row;
    return row < kit_visible_rows(widget) && item < widget->item_count - widget->hidden_rows ? item : -1;
}

void gui_scroll_to(gui_widget* scroll, int offset)
{
    int limit = scroll->content_height - (scroll->height - 4);
    if (offset > limit)
    {
        offset = limit;
    }
    if (offset < 0)
    {
        offset = 0;
    }
    if (offset != scroll->offset)
    {
        scroll->offset = offset;
        scroll->ui->dirty = 1;
    }
}

static int baseline_in(gui_ui* ui, int y, int height)
{
    int line = gui_fontset_line_height(ui->fonts);
    return y + (height - line) / 2 + gui_fontset_ascent(ui->fonts);
}

/* A control's box: a hard shadow when it has one, the fill, and an ink
 * border (a 2 px cinnabar one with the focus). */
static void control_box(
    gui_canvas* canvas,
    const gui_widget* widget,
    int dx,
    int dy,
    uint32_t fill,
    int focused,
    int shadow
)
{
    if (shadow)
    {
        gui_box_shadow(
            canvas,
            widget->x,
            widget->y,
            widget->width,
            widget->height,
            OK_THEME_RADIUS_CONTROL,
            shadow,
            OK_THEME_SHADOW
        );
    }
    gui_box(
        canvas,
        widget->x + dx,
        widget->y + dy,
        widget->width,
        widget->height,
        OK_THEME_RADIUS_CONTROL,
        fill,
        focused ? (widget->ui->dark ? OK_THEME_GAMBOGE : GUI_ACCENT)
                : (widget->ui->dark ? OK_THEME_LINE_DARK : GUI_BORDER),
        focused ? OK_THEME_BORDER_FOCUS : OK_THEME_BORDER_CONTROL
    );
}

void gui_entry_selection(const gui_widget* entry, size_t* from, size_t* to)
{
    *from = *to = entry->caret;
    if (!entry->marked)
    {
        return;
    }
    if (entry->mark < entry->caret)
    {
        *from = entry->mark;
    }
    else
    {
        *to = entry->mark;
    }
}

static void draw_entry(gui_ui* ui, gui_widget* widget, gui_canvas* canvas, int focused)
{
    control_box(canvas, widget, 0, 0, ui->dark ? OK_THEME_DAI : GUI_SURFACE, focused, 0);
    int inner = widget->width - 2 * PADDING;
    size_t from, to;
    gui_entry_selection(widget, &from, &to);
    /* With a preedit the line shown is the text with it at the caret. */
    char* joined = focused && ui->preedit.length
                       ? gui_preedit_splice(&ui->preedit, widget->text, widget->length, widget->caret)
                       : NULL;
    const char* text = joined ? joined : widget->text;
    size_t length = joined ? widget->length + ui->preedit.length : widget->length;
    if (joined)
    {
        from = to = widget->caret;
    }
    int caret = gui_text_caret_x(
        ui->fonts,
        text,
        length,
        widget->caret + (joined && ui->preedit.begin > 0 ? (size_t)ui->preedit.begin : 0)
    );
    if (ui->rtl)
    {
        int width = gui_text_width(ui->fonts, text, length);
        if (width <= inner)
        {
            widget->scroll_x = width - inner;
        }
        else if (widget->scroll_x < 0)
        {
            widget->scroll_x = 0;
        }
    }
    if (caret - widget->scroll_x > inner)
    {
        widget->scroll_x = caret - inner;
    }
    if (caret < widget->scroll_x)
    {
        widget->scroll_x = caret;
    }
    gui_canvas_clip(canvas, widget->x + PADDING, widget->y + 2, inner + 2, widget->height - 4);
    int baseline = baseline_in(ui, widget->y, widget->height);
    int top = baseline - gui_fontset_ascent(ui->fonts), line = gui_fontset_line_height(ui->fonts);
    gui_draw_selected_text(
        canvas,
        ui->fonts,
        widget->x + PADDING - widget->scroll_x,
        baseline,
        top,
        line,
        text,
        length,
        from,
        to,
        focused,
        0
    );
    int shown = 1;
    if (joined)
    {
        shown = gui_preedit_draw(
                    &ui->preedit,
                    canvas,
                    ui->fonts,
                    widget->x + PADDING - widget->scroll_x,
                    top,
                    line,
                    text,
                    length,
                    widget->caret
                )
                >= 0;
    }
    free(joined);
    if (focused && shown)
    {
        gui_fill(
            canvas,
            widget->x + PADDING + caret - widget->scroll_x,
            top,
            2,
            line,
            ui->dark ? OK_THEME_GAMBOGE : GUI_ACCENT
        );
    }
    gui_canvas_unclip(canvas);
}

static void draw_secret(gui_widget* widget, gui_canvas* canvas, int focused)
{
    gui_ui* ui = widget->ui;
    control_box(canvas, widget, 0, 0, ui->dark ? OK_THEME_DAI : GUI_SURFACE, focused, 0);
    /* A dot per character, the last ones when they do not all fit. */
    const int step = 12, middle = widget->y + widget->height / 2;
    int fit = (widget->width - 2 * PADDING - 4) / step, count = (int)widget->password->length;
    if (count > fit)
    {
        count = fit;
    }
    int x = widget->x + PADDING + 2;
    for (int index = 0; index < count; ++index, x += step)
    {
        gui_disc(canvas, (x + 4) * GUI_UNIT, middle * GUI_UNIT, 4 * GUI_UNIT, GUI_TEXT);
    }
    if (focused)
    {
        gui_fill(canvas, x + (count ? 1 : 0), widget->y + 8, 2, widget->height - 16, GUI_ACCENT);
    }
}

static void draw_rows(gui_ui* ui, gui_widget* widget, gui_canvas* canvas, int focused, int menu)
{
    int height = row_height(ui);
    int rows = menu ? widget->item_count : kit_visible_rows(widget);
    gui_canvas_clip(canvas, widget->x + 2, widget->y + 2, widget->width - 4, widget->height - 4);
    if (!widget->item_count && widget->empty_text)
    {
        gui_draw_text(
            canvas,
            ui->fonts,
            widget->x + PADDING,
            baseline_in(ui, widget->y + 2, height),
            widget->empty_text,
            strlen(widget->empty_text),
            ui->dark ? OK_THEME_PAPER_HI : GUI_TEXT_SECONDARY
        );
    }
    for (int row = 0; row < rows && widget->top + row < widget->item_count - widget->hidden_rows; ++row)
    {
        int item = widget->top + row;
        int y = widget->y + 2 + row * height;
        uint32_t colour = ui->dark ? OK_THEME_PAPER_HI : GUI_TEXT;
        if (item == widget->selected)
        {
            /* The selection with the focus is ink with paper text, as the
             * selected segment of a toggle; without it, aged. */
            gui_fill(
                canvas,
                widget->x + 2,
                y,
                widget->width - 4,
                height,
                ui->dark ? (focused ? OK_THEME_PAPER_HI : OK_THEME_LINE_DARK)
                         : (focused ? OK_THEME_INK : GUI_SELECTED_BG)
            );
            if (focused)
            {
                colour = ui->dark ? OK_THEME_INK : OK_THEME_PAPER_HI;
            }
        }
        int baseline = baseline_in(ui, y, height);
        if (widget->draw_row)
        {
            widget->draw_row(widget, canvas, item, y, baseline, colour);
            continue;
        }
        size_t length = strlen(widget->items[item]);
        int x = ui->rtl ? widget->x + widget->width - PADDING - gui_text_width(ui->fonts, widget->items[item], length)
                        : widget->x + PADDING;
        gui_draw_text(canvas, ui->fonts, x, baseline, widget->items[item], length, colour);
    }
    gui_canvas_unclip(canvas);
}

static int segment_inset(int focused)
{
    return focused ? OK_THEME_BORDER_FOCUS : OK_THEME_BORDER_CONTROL;
}

static int segment_at(const gui_widget* widget, int x, int focused)
{
    int inset = segment_inset(focused);
    int inner = widget->width - 2 * inset;
    if (inner <= 0)
    {
        return -1;
    }
    int offset = x - widget->x - inset;
    offset = offset < 0 ? 0 : offset >= inner ? inner - 1 : offset;
    /* Invert the rounded-down segment boundaries, including uneven widths. */
    int item = (int)(((int64_t)(offset + 1) * widget->item_count - 1) / inner);
    return widget->ui->rtl ? widget->item_count - 1 - item : item;
}

static void draw_segmented(gui_ui* ui, gui_widget* widget, gui_canvas* canvas, int focused)
{
    control_box(canvas, widget, 0, 0, ui->dark ? OK_THEME_DAI : OK_THEME_PAPER_HI, focused, OK_THEME_SHADOW_BUTTON);
    if (!widget->item_count)
    {
        return;
    }
    int inset = segment_inset(focused);
    int inner = widget->width - 2 * inset;
    for (int i = 0; i < widget->item_count; ++i)
    {
        int item = ui->rtl ? widget->item_count - 1 - i : i;
        int x0 = widget->x + inset + inner * i / widget->item_count;
        int x1 = widget->x + inset + inner * (i + 1) / widget->item_count;
        uint32_t colour = ui->dark ? OK_THEME_PAPER_HI : GUI_TEXT;
        if (item == widget->selected)
        {
            gui_fill_round(
                canvas,
                x0,
                widget->y + inset,
                x1 - x0,
                widget->height - 2 * inset,
                OK_THEME_RADIUS_CONTROL - inset,
                ui->dark ? OK_THEME_PAPER_HI : OK_THEME_INK
            );
            colour = ui->dark ? OK_THEME_INK : OK_THEME_PAPER_HI;
        }
        else if (i > 0 && item + (ui->rtl ? 1 : -1) != widget->selected)
        {
            gui_fill(canvas, x0, widget->y + 6, 1, widget->height - 12, OK_THEME_AGED_LINE);
        }
        gui_fontset* fonts = item == widget->selected && ui->bold ? ui->bold : ui->fonts;
        size_t length = strlen(widget->items[item]);
        int width = gui_text_width(fonts, widget->items[item], length);
        gui_canvas_clip(canvas, x0, widget->y + inset, x1 - x0, widget->height - 2 * inset);
        gui_draw_text(
            canvas,
            fonts,
            x0 + (x1 - x0 - width) / 2,
            baseline_in(ui, widget->y, widget->height),
            widget->items[item],
            length,
            colour
        );
        gui_canvas_unclip(canvas);
    }
}

static void draw_widget(gui_ui* ui, gui_widget* widget, gui_canvas* canvas)
{
    int focused = index_of(ui, widget) == ui->focus;
    if (widget->paint)
    {
        widget->paint(widget, canvas, focused);
        return;
    }
    switch (widget->kind)
    {
        case GUI_LABEL:
            gui_canvas_clip(canvas, widget->x, widget->y, widget->width, widget->height);
            gui_draw_text(
                canvas,
                ui->fonts,
                ui->rtl ? widget->x + widget->width - gui_text_width(ui->fonts, widget->text, widget->length)
                        : widget->x,
                baseline_in(ui, widget->y, widget->height),
                widget->text,
                widget->length,
                ui->dark ? OK_THEME_PAPER_HI : GUI_TEXT
            );
            gui_canvas_unclip(canvas);
            break;
        case GUI_BUTTON:
        {
            /* A hard 3 px shadow; pressed, the button sits on it. Primary:
             * cinnabar with bold paper text; secondary: paper. */
            int shift = widget->pressed && !ui->reduced_motion && !canvas->reduced_motion ? OK_THEME_SHADOW_BUTTON : 0;
            if (!widget->pressed)
            {
                gui_box_shadow(
                    canvas,
                    widget->x,
                    widget->y,
                    widget->width,
                    widget->height,
                    OK_THEME_RADIUS_CONTROL,
                    OK_THEME_SHADOW_BUTTON,
                    OK_THEME_SHADOW
                );
            }
            uint32_t fill = widget->primary ? OK_THEME_CINNABAR : widget->dark ? OK_THEME_DAI : OK_THEME_PAPER_HI;
            uint32_t border = focused        ? (ui->dark          ? OK_THEME_GAMBOGE
                                                : widget->primary ? OK_THEME_INK
                                                                  : GUI_ACCENT)
                              : widget->dark ? OK_THEME_LINE_DARK
                                             : GUI_BORDER;
            uint32_t colour = widget->primary || widget->dark ? OK_THEME_PAPER_HI : GUI_TEXT;
            if (widget->disabled)
            {
                fill = widget->dark ? OK_THEME_DAI : OK_THEME_AGED;
                colour = widget->dark ? OK_THEME_SMOKE : OK_THEME_MUTED_ON_AGED;
            }
            gui_box(
                canvas,
                widget->x + shift,
                widget->y + shift,
                widget->width,
                widget->height,
                OK_THEME_RADIUS_CONTROL,
                fill,
                border,
                focused ? OK_THEME_BORDER_FOCUS : OK_THEME_BORDER_CONTROL
            );
            gui_fontset* fonts = widget->primary && ui->bold ? ui->bold : ui->fonts;
            const int glyph = 18, before = widget->icon ? glyph + PADDING : 0;
            int width = gui_text_width(fonts, widget->text, widget->length) + before;
            int x = widget->x + shift + (widget->width - width) / 2;
            gui_canvas_clip(
                canvas,
                widget->x + shift + 2,
                widget->y + shift + 2,
                widget->width - 4,
                widget->height - 4
            );
            if (widget->icon)
            {
                gui_icon_draw(
                    canvas,
                    widget->icon - 1,
                    x,
                    widget->y + shift + (widget->height - glyph) / 2,
                    glyph,
                    colour,
                    widget->disabled ? colour
                    : widget->dark   ? OK_THEME_GAMBOGE
                                     : GUI_ACCENT
                );
            }
            gui_draw_text(
                canvas,
                fonts,
                x + before,
                baseline_in(ui, widget->y + shift, widget->height),
                widget->text,
                widget->length,
                colour
            );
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
            control_box(canvas, widget, 0, 0, ui->dark ? OK_THEME_DAI : GUI_SURFACE, focused, 0);
            draw_rows(ui, widget, canvas, focused, 0);
            break;
        case GUI_SCROLL:
        {
            uint32_t paper = widget->ink ? OK_THEME_INK : ui->dark ? OK_THEME_DAI : GUI_SURFACE;
            control_box(canvas, widget, 0, 0, paper, focused, 0);
            gui_canvas_clip(canvas, widget->x + 2, widget->y + 2, widget->width - 10, widget->height - 4);
            if (widget->draw_content)
            {
                widget->draw_content(widget, canvas, widget->x + 2, widget->y + 2 - widget->offset, widget->user);
            }
            gui_canvas_unclip(canvas);
            int view = widget->height - 4;
            if (widget->content_height > view)
            {
                int thumb = (int)((int64_t)view * view / widget->content_height);
                if (thumb < 12)
                {
                    thumb = 12;
                }
                int travel = view - thumb;
                int y = widget->y + 2 + (int)((int64_t)travel * widget->offset / (widget->content_height - view));
                uint32_t color = widget->ink ? OK_THEME_NOTE_TEXT : GUI_TEXT_SECONDARY;
                gui_fill_round(canvas, widget->x + widget->width - 8, y, 4, thumb, 2, color);
            }
            break;
        }
        case GUI_MENU:
            gui_box_shadow(
                canvas,
                widget->x,
                widget->y,
                widget->width,
                widget->height,
                OK_THEME_RADIUS_CONTROL,
                OK_THEME_SHADOW_BUTTON,
                OK_THEME_SHADOW
            );
            gui_box(
                canvas,
                widget->x,
                widget->y,
                widget->width,
                widget->height,
                OK_THEME_RADIUS_CONTROL,
                ui->dark ? OK_THEME_DAI : GUI_SURFACE,
                ui->dark ? OK_THEME_LINE_DARK : GUI_BORDER,
                OK_THEME_BORDER_CONTROL
            );
            draw_rows(ui, widget, canvas, 1, 1);
            break;
        case GUI_SEGMENTED:
            draw_segmented(ui, widget, canvas, focused);
            break;
    }
}

void gui_ui_draw(gui_ui* ui, gui_canvas* canvas)
{
    for (int index = 0; index < ui->count; ++index)
    {
        if (ui->widgets[index].visible && ui->widgets[index].kind != GUI_MENU)
        {
            draw_widget(ui, &ui->widgets[index], canvas);
        }
    }
    if (ui->menu_open >= 0 && !ui->menu_popup)
    {
        draw_widget(ui, &ui->widgets[ui->menu_open], canvas);
    }
    ui->dirty = 0;
}

void gui_ui_draw_menu(gui_ui* ui, gui_canvas* canvas)
{
    if (ui->menu_open >= 0)
    {
        gui_widget* menu = &ui->widgets[ui->menu_open];
        int x = menu->x, y = menu->y;
        menu->x = menu->y = 0;
        draw_widget(ui, menu, canvas);
        menu->x = x;
        menu->y = y;
    }
}

static void close_menu(gui_ui* ui)
{
    if (ui->menu_open >= 0)
    {
        ui->prefix.text[0] = 0;
        ui->widgets[ui->menu_open].visible = 0;
        ui->menu_open = -1;
        ui->dirty = 1;
    }
}

static void open_menu(gui_ui* ui, gui_widget* menu)
{
    ui->prefix.text[0] = 0;
    menu->visible = 1;
    menu->selected = 0;
    ui->menu_open = index_of(ui, menu);
    ui->menu_pending = ui->menu_managed;
    ui->dirty = 1;
}

void gui_menu_toggle(gui_ui* ui, gui_widget* menu)
{
    if (ui->menu_open == index_of(ui, menu))
    {
        close_menu(ui);
    }
    else
    {
        open_menu(ui, menu);
    }
}

static gui_widget* menu_of(gui_ui* ui, gui_widget* anchor)
{
    for (int index = 0; index < ui->count; ++index)
    {
        if (ui->widgets[index].kind == GUI_MENU && ui->widgets[index].anchor == anchor)
        {
            return &ui->widgets[index];
        }
    }
    return NULL;
}

static void activate(gui_ui* ui, gui_widget* widget, int index)
{
    if (widget->disabled)
    {
        return;
    }
    if (widget->kind == GUI_BUTTON)
    {
        gui_widget* menu = menu_of(ui, widget);
        if (menu)
        {
            if (ui->menu_open == index_of(ui, menu))
            {
                close_menu(ui);
            }
            else
            {
                open_menu(ui, menu);
            }
            return;
        }
    }
    if (widget->kind == GUI_MENU)
    {
        close_menu(ui);
    }
    if (widget->action)
    {
        widget->action(widget, index, widget->user);
    }
    ui->dirty = 1;
}

static void focus_step(gui_ui* ui, int step)
{
    for (int tries = 1; tries <= ui->count; ++tries)
    {
        int index = ((ui->focus < 0 ? (step > 0 ? -1 : 0) : ui->focus) + step * tries + ui->count * 2) % ui->count;
        gui_widget* widget = &ui->widgets[index];
        if (widget->focusable && widget->visible && !widget->disabled)
        {
            gui_focus(ui, widget);
            return;
        }
    }
}

/* Replaces an entry's selection (or nothing at the caret) with text, cut at
 * the entry's limit on a cluster boundary. */
/* -1: no memory or no room for the first cluster, and nothing changed. */
static int entry_replace(gui_widget* widget, const char* text, size_t length)
{
    size_t from, to;
    gui_entry_selection(widget, &from, &to);
    size_t kept = widget->length - (to - from);
    if (length > GUI_ENTRY_LIMIT || kept + length > GUI_ENTRY_LIMIT)
    {
        length = kept < GUI_ENTRY_LIMIT ? gui_cluster_floor(text, length, GUI_ENTRY_LIMIT - kept) : 0;
        if (!length)
        {
            return -1;
        }
    }
    if (kept + length + 1 > widget->capacity)
    {
        size_t grown = (kept + length + 1) * 2;
        char* next = realloc(widget->text, grown);
        if (!next)
        {
            return -1;
        }
        widget->text = next;
        widget->capacity = grown;
    }
    memmove(widget->text + from + length, widget->text + to, widget->length - to + 1);
    memcpy(widget->text + from, text, length);
    ++widget->ui->revision;
    widget->length = kept + length;
    widget->caret = gui_cluster_ceil(widget->text, widget->length, from + length);
    widget->marked = 0;
    return 0;
}

/* Moves the caret; with `extend` the selection follows it from where it
 * was, else it ends. */
static void entry_move(gui_widget* widget, size_t caret, int extend)
{
    if (extend && !widget->marked)
    {
        widget->mark = widget->caret;
        widget->marked = 1;
    }
    widget->caret = caret;
    if (!extend || widget->mark == caret)
    {
        widget->marked = 0;
    }
}

static int entry_command(gui_widget* widget, int command)
{
    size_t from, to;
    gui_entry_selection(widget, &from, &to);
    switch (command)
    {
        case GUI_EDIT_ALL:
            widget->mark = 0;
            widget->caret = widget->length;
            widget->marked = widget->length != 0;
            return 1;
        case GUI_EDIT_COPY:
        case GUI_EDIT_CUT:
            if (from == to)
            {
                return 1;
            }
            gui_clipboard* clip = &widget->ui->clipboard;
            if (!clip->copy || clip->copy(clip->context, widget->text + from, to - from))
            {
                return -1;
            }
            if (command == GUI_EDIT_CUT)
            {
                entry_replace(widget, "", 0);
            }
            return 1;
        case GUI_EDIT_PASTE:
            if (widget->ui->clipboard.paste)
            {
                widget->ui->paste_target = index_of(widget->ui, widget);
                widget->ui->clipboard.paste(widget->ui->clipboard.context);
            }
            return 1;
        default:
            return 0;
    }
}

static int entry_key(gui_widget* widget, const gui_key* key)
{
    int command = gui_edit_command(key);
    if (command)
    {
        return entry_command(widget, command);
    }
    int extend = (key->mods & GUI_MOD_SHIFT) != 0;
    size_t from, to;
    gui_entry_selection(widget, &from, &to);
    switch (key->sym)
    {
        case GUI_KEY_CHAR:
            if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
            {
                return 0;
            }
            entry_replace(widget, key->utf8, strlen(key->utf8));
            return 1;
        case GUI_KEY_BACKSPACE:
        case GUI_KEY_DELETE:
            if (from == to)
            {
                /* Without a selection: the cluster before or after the caret. */
                widget->mark = key->sym == GUI_KEY_DELETE
                                   ? gui_cluster_next(widget->text, widget->length, widget->caret)
                                   : gui_cluster_previous(widget->text, widget->length, widget->caret);
                widget->marked = 1;
            }
            entry_replace(widget, "", 0);
            return 1;
        case GUI_KEY_LEFT:
        case GUI_KEY_RIGHT:
            entry_move(
                widget,
                gui_text_step(
                    widget->ui->fonts,
                    widget->text,
                    widget->length,
                    widget->caret,
                    !extend && widget->marked ? widget->mark : widget->caret,
                    key->sym == GUI_KEY_LEFT ? -1 : 1
                ),
                extend
            );
            return 1;
        case GUI_KEY_HOME:
            entry_move(widget, 0, extend);
            return 1;
        case GUI_KEY_END:
            entry_move(widget, widget->length, extend);
            return 1;
        case GUI_KEY_ENTER:
            activate(widget->ui, widget, 0);
            return 1;
        default:
            return 0;
    }
}

/* The byte offset under a point of an entry. */
static size_t entry_offset(gui_widget* widget, int x)
{
    return gui_text_offset_at(
        widget->ui->fonts,
        widget->text,
        widget->length,
        x - widget->x - PADDING + widget->scroll_x
    );
}

static void entry_press(gui_widget* widget, int x, int clicks)
{
    gui_ui_text_reset(widget->ui);
    size_t offset = entry_offset(widget, x);
    widget->marked = 1;
    widget->mark = widget->caret = offset;
    if (clicks >= 3)
    {
        widget->mark = 0;
        widget->caret = widget->length;
    }
    else if (clicks == 2)
    {
        gui_word_at(widget->text, widget->length, offset, &widget->mark, &widget->caret);
    }
}

int gui_ui_text_state(gui_ui* ui, gui_text_state* out)
{
    gui_widget* widget = gui_focused(ui);
    if (!widget || !widget->visible || widget->disabled || ui->menu_open >= 0)
    {
        return 0;
    }
    if (widget->kind == GUI_ENTRY)
    {
        out->text = widget->text;
        out->length = widget->length;
        out->caret = widget->caret;
        out->mark = widget->marked ? widget->mark : widget->caret;
        out->x = widget->x + PADDING - widget->scroll_x
                 + gui_text_caret_x(ui->fonts, widget->text, widget->length, widget->caret);
        out->y = baseline_in(ui, widget->y, widget->height) - gui_fontset_ascent(ui->fonts);
        out->height = gui_fontset_line_height(ui->fonts);
    }
    else if (widget->kind == GUI_SCROLL && widget->content_text_state && widget->content_text_edit)
    {
        widget->content_text_state(widget, out, widget->user);
        out->x += widget->x + 2;
        out->y += widget->y + 2 - widget->offset;
    }
    else
    {
        return 0; /* also a password field: no input method */
    }
    out->width = 1;
    out->field = ui->text_field;
    /* A caret scrolled out of the widget is held at its edge. */
    if (out->x < widget->x)
    {
        out->x = widget->x;
    }
    if (out->x > widget->x + widget->width)
    {
        out->x = widget->x + widget->width;
    }
    if (out->y < widget->y)
    {
        out->y = widget->y;
    }
    if (out->y > widget->y + widget->height - out->height)
    {
        out->y = widget->y + widget->height - out->height;
    }
    return 1;
}

static int text_change(gui_ui* ui, const gui_text_edit* edit, int reserve_only)
{
    gui_widget* widget = gui_focused(ui);
    if (!widget)
    {
        return 0;
    }
    if (widget->kind == GUI_SCROLL && widget->content_text_edit)
    {
        return widget->content_text_edit(widget, edit, widget->user, reserve_only);
    }
    if (widget->kind != GUI_ENTRY)
    {
        return 0;
    }
    size_t from, to;
    gui_entry_selection(widget, &from, &to);
    if (edit->before || edit->after)
    {
        from = edit->before < widget->caret ? widget->caret - edit->before : 0;
        to = edit->after < widget->length - widget->caret ? widget->caret + edit->after : widget->length;
        from = gui_cluster_floor(widget->text, widget->length, from);
        to = gui_cluster_ceil(widget->text, widget->length, to);
    }
    else if (!edit->commit_length)
    {
        return 1; /* A preedit never deletes the selection. */
    }
    if (reserve_only)
    {
        ui->reserved_from = from;
        ui->reserved_to = to;
    }
    else if (edit->prepared && (from != ui->reserved_from || to != ui->reserved_to))
    {
        return 0;
    }
    size_t kept = widget->length - (to - from);
    if (kept > GUI_ENTRY_LIMIT || edit->commit_length > GUI_ENTRY_LIMIT - kept)
    {
        return 0;
    }
    size_t need = kept + edit->commit_length + 1;
    if (need > widget->capacity)
    {
        char* next = realloc(widget->text, need);
        if (!next)
        {
            return 0;
        }
        widget->text = next;
        widget->capacity = need;
    }
    if (!reserve_only)
    {
        widget->mark = from;
        widget->caret = to;
        widget->marked = 1;
        entry_replace(widget, edit->commit, edit->commit_length);
    }
    return 1;
}

int gui_ui_text_reserve(gui_ui* ui, const gui_text_edit* edit)
{
    if (ui->reserved || ui->drag >= 0 || !text_change(ui, edit, 1))
    {
        return 0;
    }
    if (edit->commit_length || edit->before || edit->after)
    {
        ui->reserved = gui_focused(ui);
        ui->reserved_length = edit->commit_length;
        ui->reserved_revision = ui->revision;
    }
    return 1;
}

void gui_ui_text_cancel(gui_ui* ui)
{
    gui_widget* w = ui->reserved;
    ui->reserved = NULL;
    if (w && w->kind == GUI_SCROLL && w->content_text_edit)
    {
        w->content_text_edit(w, NULL, w->user, 0);
    }
}

int gui_ui_text_edit(gui_ui* ui, const gui_text_edit* edit)
{
    if (ui->reserved && !edit->prepared)
    {
        return 0;
    }
    if (edit->prepared && (edit->commit_length || edit->before || edit->after)
        && (!ui->reserved || ui->reserved != gui_focused(ui) || ui->reserved_revision != ui->revision
            || ui->reserved_length != edit->commit_length))
    {
        gui_ui_text_cancel(ui);
        return 0;
    }
    gui_text_edit clean = *edit;
    char* text = NULL;
    if (!edit->prepared && edit->commit_length)
    {
        gui_widget* widget = gui_focused(ui);
        text = gui_clean_text(
            edit->commit,
            edit->commit_length,
            widget && widget->kind == GUI_ENTRY,
            &clean.commit_length
        );
        if (!text)
        {
            return 0;
        }
        clean.commit = text;
    }
    int applied = text_change(ui, &clean, 0);
    gui_ui_text_cancel(ui);
    if (edit->applied)
    {
        *edit->applied = applied;
    }
    free(text);
    if (applied)
    {
        gui_preedit_set(&ui->preedit, edit);
        ui->dirty = 1;
    }
    return applied;
}

int gui_ui_paste(gui_ui* ui, const char* text, size_t length)
{
    if (ui->reserved)
    {
        return 0;
    }
    gui_widget* widget = ui->paste_target >= 0 ? &ui->widgets[ui->paste_target] : NULL;
    ui->paste_target = -1;
    if (!widget)
    {
        return 0;
    }
    if (widget->kind == GUI_SCROLL && widget->content_paste)
    {
        widget->content_paste(widget, text, length, widget->user);
    }
    else if (widget->kind == GUI_ENTRY)
    {
        size_t used;
        char* clean = gui_clean_text(text, length, 1, &used);
        if (!clean || !used)
        {
            free(clean);
            return 0;
        }
        int failed = entry_replace(widget, clean, used);
        free(clean);
        if (failed)
        {
            return 0;
        }
    }
    else
    {
        return 0;
    }
    ui->dirty = 1;
    return 1;
}

static void keep_visible(gui_widget* widget, int rows)
{
    if (widget->selected < widget->top)
    {
        widget->top = widget->selected;
    }
    if (widget->selected >= widget->top + rows)
    {
        widget->top = widget->selected - rows + 1;
    }
}

void gui_list_restore(gui_widget* list, int row, int top)
{
    int count = list->item_count - list->hidden_rows;
    int rows = kit_visible_rows(list);
    list->selected = !count || row < 0 ? 0 : row < count ? row : count - 1;
    list->top = top < 0 || count <= rows ? 0 : top < count - rows ? top : count - rows;
    keep_visible(list, rows);
    list->ui->dirty = 1;
}

static const char* row_name(void* context, int row)
{
    gui_widget* list = context;
    return list->row_name ? list->row_name(list->user, row) : list->items[row];
}

static int rows_key(gui_widget* widget, const gui_key* key, int rows)
{
    int count = widget->item_count - widget->hidden_rows;
    int before = widget->selected, top = widget->top;
    int match = gui_prefix_key(&widget->ui->prefix, key, before, count, row_name, widget);
    switch (key->sym)
    {
        case GUI_KEY_UP:
            --widget->selected;
            break;
        case GUI_KEY_DOWN:
            ++widget->selected;
            break;
        case GUI_KEY_HOME:
            widget->selected = 0;
            break;
        case GUI_KEY_END:
            widget->selected = count - 1;
            break;
        case GUI_KEY_PAGE_UP:
            widget->selected -= rows;
            break;
        case GUI_KEY_PAGE_DOWN:
            widget->selected += rows;
            break;
        case GUI_KEY_ENTER:
            if (count)
            {
                activate(widget->ui, widget, widget->selected);
            }
            return 1;
        default:
            if (match < 0)
            {
                return 0;
            }
            widget->selected = match;
            break;
    }
    if (widget->selected >= count)
    {
        widget->selected = count - 1;
    }
    if (widget->selected < 0)
    {
        widget->selected = 0;
    }
    keep_visible(widget, rows);
    widget->ui->dirty |= before != widget->selected || top != widget->top;
    return 1;
}

void gui_answer_key(gui_ui* ui, const gui_key* key, gui_widget* const* answers, int count)
{
    if (key->pressed != 1 || ui->reserved || count <= 0)
    {
        return;
    }
    int i = 0;
    while (i < count && gui_focused(ui) != answers[i])
    {
        ++i;
    }
    if (i == count)
    {
        gui_focus(ui, answers[0]);
        return;
    }
    int step = key->sym == GUI_KEY_TAB                                 ? (key->mods & GUI_MOD_SHIFT ? -1 : 1)
               : key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_UP    ? -1
               : key->sym == GUI_KEY_RIGHT || key->sym == GUI_KEY_DOWN ? 1
                                                                       : 0;
    if (step)
    {
        gui_focus(ui, answers[(i + step + count) % count]);
    }
    else if (key->sym == GUI_KEY_ENTER || (key->sym == GUI_KEY_CHAR && key->utf8[0] == ' '))
    {
        gui_ui_key(ui, key);
    }
}

/* Move along a shared row or column, skipping unavailable buttons. */
static int button_arrow(gui_ui* ui, gui_widget* from, int sym)
{
    int horizontal = sym == GUI_KEY_LEFT || sym == GUI_KEY_RIGHT;
    if (!horizontal && sym != GUI_KEY_UP && sym != GUI_KEY_DOWN)
    {
        return 0;
    }
    int direction = sym == GUI_KEY_LEFT || sym == GUI_KEY_UP ? -1 : 1;
    gui_widget* next = NULL;
    int distance = 0;
    for (int i = 0; i < ui->count; ++i)
    {
        gui_widget* w = &ui->widgets[i];
        if (w->kind != GUI_BUTTON || w->disabled || !w->visible || !w->focusable
            || (horizontal ? w->y != from->y : w->x != from->x))
        {
            continue;
        }
        int d = direction * (horizontal ? w->x - from->x : w->y - from->y);
        if (d > 0 && (!next || d < distance))
        {
            next = w;
            distance = d;
        }
    }
    if (next)
    {
        gui_focus(ui, next);
    }
    return next != NULL;
}

int gui_ui_key(gui_ui* ui, const gui_key* key)
{
    if (ui->reserved)
    {
        return 0;
    }
    if (!key->pressed || key->sym == GUI_KEY_MODIFIER || key->sym == GUI_KEY_NONE)
    {
        return 0;
    }
    if (key->pressed != 1 && (key->sym == GUI_KEY_ENTER || gui_edit_command(key)))
    {
        return 0;
    }
    if (ui->menu_open >= 0)
    {
        gui_widget* menu = &ui->widgets[ui->menu_open];
        if (key->sym == GUI_KEY_ESCAPE)
        {
            close_menu(ui);
            return 1;
        }
        if (!ui->menu_pending)
        {
            if (key->sym == GUI_KEY_TAB && menu->item_count)
            {
                int count = menu->item_count;
                menu->selected = (menu->selected + count + (key->mods & GUI_MOD_SHIFT ? -1 : 1)) % count;
                ui->prefix.text[0] = 0;
                ui->dirty = 1;
            }
            else if (key->sym == GUI_KEY_CHAR && key->utf8[0] == ' ')
            {
                if (key->pressed == 1 && menu->item_count)
                {
                    activate(ui, menu, menu->selected);
                }
            }
            else
            {
                rows_key(menu, key, menu->item_count);
            }
        }
        return 1; /* an open menu takes every key */
    }
    if (key->sym == GUI_KEY_TAB)
    {
        focus_step(ui, (key->mods & GUI_MOD_SHIFT) ? -1 : 1);
        return 1;
    }
    gui_widget* widget = gui_focused(ui);
    if (!widget || !widget->visible || widget->disabled)
    {
        return 0;
    }
    int used = 0;
    switch (widget->kind)
    {
        case GUI_BUTTON:
            if (key->pressed == 1 && (key->sym == GUI_KEY_ENTER || (key->sym == GUI_KEY_CHAR && key->utf8[0] == ' ')))
            {
                activate(ui, widget, 0);
                used = 1;
            }
            else
            {
                used = button_arrow(ui, widget, key->sym);
            }
            break;
        case GUI_ENTRY:
            used = entry_key(widget, key);
            break;
        case GUI_SECRET:
            if (key->sym == GUI_KEY_ENTER)
            {
                activate(ui, widget, 0);
                used = 1;
            }
            else if (!widget->disabled)
            {
                used = gui_secret_key(widget->password, key);
            }
            break;
        case GUI_LIST:
            used = rows_key(widget, key, kit_visible_rows(widget));
            break;
        case GUI_SEGMENTED:
        {
            /* Left and Right choose a segment at once (no Enter needed). */
            int step = key->sym == GUI_KEY_LEFT ? -1 : key->sym == GUI_KEY_RIGHT ? 1 : 0;
            if (ui->rtl)
            {
                step = -step;
            }
            int next = widget->selected + step;
            if (key->pressed == 1 && step && next >= 0 && next < widget->item_count)
            {
                widget->selected = next;
                activate(ui, widget, next);
            }
            used = step != 0;
            break;
        }
        case GUI_SCROLL:
            used = widget->content_key ? widget->content_key(widget, key, widget->user) : 0;
            if (!used)
            {
                int page = widget->height - 4;
                int line = row_height(ui);
                used = 1;
                switch (key->sym)
                {
                    case GUI_KEY_HOME:
                        gui_scroll_to(widget, 0);
                        break;
                    case GUI_KEY_END:
                        gui_scroll_to(widget, widget->content_height);
                        break;
                    case GUI_KEY_UP:
                        gui_scroll_to(widget, widget->offset - line);
                        break;
                    case GUI_KEY_DOWN:
                        gui_scroll_to(widget, widget->offset + line);
                        break;
                    case GUI_KEY_PAGE_UP:
                        gui_scroll_to(widget, widget->offset - page);
                        break;
                    case GUI_KEY_PAGE_DOWN:
                        gui_scroll_to(widget, widget->offset + page);
                        break;
                    default:
                        used = 0;
                        break;
                }
            }
            break;
        default:
            break;
    }
    if (used && widget->kind != GUI_LIST && widget->kind != GUI_SEGMENTED && widget->kind != GUI_SCROLL)
    {
        ui->dirty = 1;
    }
    return used;
}

static int inside(const gui_widget* widget, int x, int y)
{
    return widget->visible && x >= widget->x && y >= widget->y && x < widget->x + widget->width
           && y < widget->y + widget->height;
}

int gui_ui_pointer_motion(gui_ui* ui, int x, int y)
{
    ui->pointer_x = x;
    ui->pointer_y = y;
    if (ui->reserved || ui->drag < 0)
    {
        return 0;
    }
    gui_widget* widget = &ui->widgets[ui->drag];
    if (widget->kind == GUI_ENTRY)
    {
        if (widget->clicks > 1)
        {
            return 1; /* a double click's word stays selected */
        }
        size_t caret = entry_offset(widget, x);
        ui->dirty |= caret != widget->caret;
        widget->caret = caret;
    }
    else if (widget->content_drag)
    {
        widget->content_drag(widget, x - widget->x - 2, y - widget->y - 2 + widget->offset, widget->user);
    }
    return 1;
}

void gui_ui_pointer_cancel(gui_ui* ui)
{
    if (ui->drag >= 0)
    {
        gui_widget* widget = &ui->widgets[ui->drag];
        ui->drag = -1;
        if (widget->kind == GUI_ENTRY && widget->mark == widget->caret)
        {
            widget->marked = 0;
        }
    }
    for (int index = 0; index < ui->count; ++index)
    {
        if (ui->widgets[index].pressed)
        {
            ui->widgets[index].pressed = 0;
            ui->dirty = 1;
        }
    }
}

int gui_ui_pointer_button(gui_ui* ui, int x, int y, uint32_t button, int pressed)
{
    ui->pointer_x = x;
    ui->pointer_y = y;
    if (button != BTN_LEFT)
    {
        return 0;
    }
    if (pressed || ui->drag >= 0)
    {
        gui_ui_pointer_cancel(ui);
        if (!pressed)
        {
            return 1;
        }
    }
    if (ui->menu_open >= 0)
    {
        gui_widget* menu = &ui->widgets[ui->menu_open];
        if (!pressed)
        {
            gui_ui_pointer_cancel(ui);
            return 1;
        }
        if (ui->menu_pending)
        {
            return 1;
        }
        if (inside(menu, x, y))
        {
            int item = kit_row_at(menu, x, y);
            if (item >= 0)
            {
                menu->selected = item;
                activate(ui, menu, item);
            }
            return 1;
        }
        if (!inside(menu->anchor, x, y))
        {
            close_menu(ui);
            return 1;
        }
    }
    for (int index = ui->count - 1; index >= 0; --index)
    {
        gui_widget* widget = &ui->widgets[index];
        /* AppKit already tested the divider. Its layout box spans both panes. */
        if (widget->kind == GUI_MENU || (widget->paint && widget->focusable) || widget->disabled
            || !inside(widget, x, y))
        {
            continue;
        }
        if (!pressed)
        {
            int clicked = widget->pressed;
            gui_ui_pointer_cancel(ui);
            if (clicked)
            {
                activate(ui, widget, 0);
            }
            return 1;
        }
        int was_focused = ui->focus == index;
        if (widget->focusable)
        {
            gui_focus(ui, widget);
        }
        switch (widget->kind)
        {
            case GUI_BUTTON:
                widget->pressed = 1;
                break;
            case GUI_ENTRY:
                widget->clicks = pressed;
                entry_press(widget, x, pressed);
                ui->drag = index;
                break;
            case GUI_LIST:
            {
                int item = kit_row_at(widget, x, y);
                if (item >= 0)
                {
                    widget->selected = item;
                }
                break;
            }
            case GUI_SEGMENTED:
                if (widget->item_count)
                {
                    int item = segment_at(widget, x, was_focused);
                    if (item >= 0 && item < widget->item_count && item != widget->selected)
                    {
                        widget->selected = item;
                        activate(ui, widget, item);
                    }
                }
                break;
            case GUI_SCROLL:
                if (widget->content_click)
                {
                    widget->clicks = pressed;
                    widget->content_click(widget, x - widget->x - 2, y - widget->y - 2 + widget->offset, widget->user);
                    if (widget->content_drag)
                    {
                        ui->drag = index;
                    }
                }
                break;
            default:
                break;
        }
        ui->dirty = 1;
        return 1;
    }
    gui_ui_pointer_cancel(ui);
    return 0;
}

int gui_ui_wheel(gui_ui* ui, int x, int y, int steps)
{
    for (int index = ui->count - 1; index >= 0; --index)
    {
        gui_widget* widget = &ui->widgets[index];
        if (widget->kind == GUI_MENU || widget->disabled || !inside(widget, x, y))
        {
            continue;
        }
        if (widget->kind == GUI_SCROLL)
        {
            gui_scroll_to(widget, widget->offset + steps * 3 * row_height(ui));
            return 1;
        }
        if (widget->kind == GUI_LIST)
        {
            int limit = widget->item_count - widget->hidden_rows - kit_visible_rows(widget);
            int top = widget->top;
            widget->top += steps * 3;
            if (widget->top > limit)
            {
                widget->top = limit;
            }
            if (widget->top < 0)
            {
                widget->top = 0;
            }
            ui->dirty |= top != widget->top;
            return 1;
        }
    }
    return 0;
}

int ak_cell(ak_rect area, int columns, int rows, int gap, int index, unsigned flags, ak_rect* out)
{
    if (!out || columns <= 0 || rows <= 0 || gap < 0 || index < 0 || index / columns >= rows || area.x < 0 || area.y < 0
        || area.width < 1 || area.height < 1 || area.x > 32767 - area.width || area.y > 32767 - area.height
        || (int64_t)columns * (gap + 1LL) > area.width + (int64_t)gap
        || (int64_t)rows * (gap + 1LL) > area.height + (int64_t)gap)
    {
        return EINVAL;
    }
    int col = index % columns, row = index / columns;
    int64_t w = area.width + (int64_t)gap, h = area.height + (int64_t)gap;
    int x0 = (int)(col * w / columns), y0 = (int)(row * h / rows);
    int x1 = (int)((col + 1) * w / columns - gap), y1 = (int)((row + 1) * h / rows - gap);
    *out = (ak_rect){area.x + ((flags & AK_RTL) ? area.width - x1 : x0), area.y + y0, x1 - x0, y1 - y0};
    return 0;
}

gui_widget* kit_control(gui_ui* ui, int kind, ak_rect r, const char* text, gui_action action, void* user)
{
    switch (kind)
    {
        case AK_BUTTON:
            return gui_button(ui, r.x, r.y, r.width, r.height, text, action, user);
        case AK_FIELD:
            return gui_entry(ui, r.x, r.y, r.width, r.height, text, action, user);
        case AK_TABS:
            return gui_segmented(ui, r.x, r.y, r.width, r.height, action, user);
        case AK_TABLE:
        case AK_TREE:
        case AK_LIST:
            return gui_list(ui, r.x, r.y, r.width, r.height, action, user);
        case AK_SCROLL:
            return gui_scroll(ui, r.x, r.y, r.width, r.height, NULL, user);
        default:
            return gui_label(ui, r.x, r.y, r.width, r.height, text);
    }
}

void kit_background(gui_ui* ui, gui_canvas* canvas, int width, int height)
{
    gui_fill(canvas, 0, 0, width, height, ui->dark ? OK_THEME_INK : OK_THEME_PAPER);
}
