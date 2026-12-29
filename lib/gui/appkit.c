#include "kit_internal.h"

#include <stdlib.h>
#include <string.h>

static void layout(ak_view* v);

static int valid(ak_rect r)
{
    return r.x >= 0 && r.y >= 0 && r.width >= 12 && r.height >= 12 && r.x <= 32767 - r.width && r.y <= 32767 - r.height;
}

static int rows(const gui_widget* w)
{
    return w->item_count - w->hidden_rows;
}

static void reveal(gui_widget* w)
{
    int count = kit_visible_rows(w);
    if (w->selected >= w->top + count)
    {
        w->top = w->selected - count + 1;
    }
    if (w->top > w->selected)
    {
        w->top = w->selected;
    }
    if (w->top > rows(w) - count)
    {
        w->top = rows(w) > count ? rows(w) - count : 0;
    }
}

static void size_menu(gui_widget* w)
{
    w->x = w->anchor->x;
    w->y = w->anchor->y + w->anchor->height;
    w->width = w->anchor->width;
    w->height = gui_row_height(w->ui) * w->item_count + 4;
    for (int i = 0; i < w->item_count; ++i)
    {
        int width = gui_text_width(w->ui->fonts, w->items[i], strlen(w->items[i])) + 32;
        if (width > w->width)
        {
            w->width = width;
        }
    }
}

int ak_style(ak_app* app, unsigned flags, int pixels)
{
    if (!app || flags & ~(AK_DARK | AK_REDUCED_MOTION | AK_RTL) || pixels < 12 || pixels > 32)
    {
        return EINVAL;
    }
    gui_fontset* normal = gui_font_data_open(app->fonts, GUI_FACE_UI, pixels);
    if (!normal)
    {
        return errno ? errno : ENOMEM;
    }
    gui_fontset* bold = gui_font_data_open(app->fonts, GUI_FACE_BOLD, pixels);
    if (!bold)
    {
        int error = errno ? errno : ENOMEM;
        gui_fontset_close(normal);
        return error;
    }
    gui_ui* ui = &app->ui;
    gui_fontset_close(ui->fonts);
    gui_fontset_close(ui->bold);
    ui->fonts = normal;
    ui->bold = bold;
    ui->rtl = !!(flags & AK_RTL);
    ui->dark = !!(flags & AK_DARK);
    ui->preedit.dark = ui->dark;
    ui->reduced_motion = !!(flags & AK_REDUCED_MOTION);
    kit_font_style(normal, ui->dark, ui->rtl);
    kit_font_style(bold, ui->dark, ui->rtl);
    for (int i = 0; i < ui->count; i++)
    {
        gui_widget* w = &ui->widgets[i];
        w->dark = ui->dark;
        if (w->kind == GUI_MENU)
        {
            size_menu(w);
        }
        if (app->views[i].kind == AK_SPLIT)
        {
            layout(&app->views[i]);
        }
        if (w->kind == GUI_LIST)
        {
            reveal(w);
        }
        if (w->kind == GUI_ENTRY)
        {
            w->scroll_x = 0;
        }
    }
    kit_changed(app);
    return 0;
}

int ak_create(ak_app** out, const char* id, const char* dir)
{
    if (!out || !kit_name(id))
    {
        return EINVAL;
    }
    ak_app* app = calloc(1, sizeof(*app));
    if (!app)
    {
        return ENOMEM;
    }
    strcpy(app->id, id);
    gui_ui_init(&app->ui, NULL);
    app->fonts = gui_font_data_load(dir);
    int error = app->fonts ? ak_style(app, 0, OK_THEME_FONT_UI) : (errno ? errno : ENOENT);
    if (error)
    {
        ak_destroy(app);
        return error;
    }
    *out = app;
    return 0;
}

void ak_destroy(ak_app* app)
{
    if (!app)
    {
        return;
    }
    kit_finish(app, 0);
    for (int i = 0; i < app->ui.count; ++i)
    {
        free(app->views[i].branches);
    }
    gui_ui_free(&app->ui);
    gui_fontset_close(app->ui.fonts);
    gui_fontset_close(app->ui.bold);
    gui_font_data_free(app->fonts);
    free(app);
}

static int original(const ak_view* v, int row)
{
    return v->kind == AK_TREE ? v->branches[row].visible_index : row;
}

static void activate(gui_widget* w, int index, void* user)
{
    ak_view* v = user;
    if (v->action)
    {
        v->action(v, original(v, index), v->user);
    }
}

static int parent(const ak_view* v, int index)
{
    return index + 1 < v->w->item_count && v->branches[index + 1].depth > v->branches[index].depth;
}

/* Keep application row numbers stable while the list navigates visible rows. */
static const char* tree_name(void* context, int row)
{
    ak_view* v = context;
    return v->w->items[original(v, row)];
}

static void flatten(ak_view* v, int selected)
{
    gui_widget* w = v->w;
    w->row_name = tree_name;
    int count = 0, hidden = 32;
    for (int i = 0; i < w->item_count; ++i)
    {
        struct branch* node = &v->branches[i];
        if (node->depth >= hidden)
        {
            continue;
        }
        hidden = node->closed ? node->depth + 1 : 32;
        if (i <= selected)
        {
            w->selected = count;
        }
        v->branches[count++].visible_index = i;
    }
    w->hidden_rows = w->item_count - count;
    reveal(w);
}

static int disclosure(const ak_view* v, int item)
{
    return 8 + v->branches[item].depth * 16;
}

static void draw_row(gui_widget* w, gui_canvas* c, int row, int y, int baseline, uint32_t ink)
{
    ak_view* v = w->user;
    int item = original(v, row);
    const char* s = w->items[item];
    int rtl = w->ui->rtl;
    if (v->kind == AK_TREE)
    {
        int inset = disclosure(v, item);
        int x = rtl ? w->x + w->width - inset : w->x + inset;
        if (parent(v, item))
        {
            gui_draw_text(c, w->ui->fonts, x - (rtl ? 12 : 0), baseline, v->branches[item].closed ? "+" : "-", 1, ink);
        }
        if (rtl)
        {
            x -= 16 + gui_text_width(w->ui->fonts, s, strlen(s));
        }
        else
        {
            x += 16;
        }
        gui_draw_text(c, w->ui->fonts, x, baseline, s, strlen(s), ink);
        return;
    }
    int columns = v->value;
    for (int i = 0; i < columns; ++i)
    {
        const char* end = strchr(s, '\t');
        size_t n = end ? (size_t)(end - s) : strlen(s);
        int col = rtl ? columns - 1 - i : i;
        int x = w->x + 2 + (w->width - 4) * col / columns;
        int right = w->x + 2 + (w->width - 4) * (col + 1) / columns;
        gui_canvas cell = *c;
        if (cell.clip_x0 < x + 6)
        {
            cell.clip_x0 = x + 6;
        }
        if (cell.clip_x1 > right - 6)
        {
            cell.clip_x1 = right - 6;
        }
        if (col)
        {
            gui_fill(c, x, y, 1, gui_row_height(w->ui), w->ui->dark ? OK_THEME_SMOKE : OK_THEME_AGED_LINE);
        }
        if (cell.clip_x0 < cell.clip_x1)
        {
            gui_draw_text(
                &cell,
                w->ui->fonts,
                rtl ? right - 6 - gui_text_width(w->ui->fonts, s, n) : x + 6,
                baseline,
                s,
                n,
                ink
            );
        }
        if (!end)
        {
            break;
        }
        s = end + 1;
    }
}

static int divider(const ak_view* v)
{
    int space = v->w->width - 8;
    int width = 12 + (space - 24) * v->value / 100;
    return v->w->ui->rtl ? space - width : width;
}

static void paint(gui_widget* w, gui_canvas* c, int focus)
{
    ak_view* v = w->user;
    int dark = w->ui->dark;
    uint32_t accent = dark ? OK_THEME_GAMBOGE : OK_THEME_CINNABAR;
    uint32_t edge = dark ? OK_THEME_LINE_DARK : OK_THEME_INK;
    int x = w->x, y = w->y, width = w->width, height = w->height;
    if (v->kind == AK_SPLIT)
    {
        gui_fill_round(c, x + divider(v) + 1, y, 6, height, 3, focus ? accent : edge);
        return;
    }
    gui_box(c, x, y, width, height, OK_THEME_RADIUS_CONTROL, dark ? OK_THEME_DAI : GUI_SURFACE, edge, 1);
    int fill = (width - 4) * v->value / 100;
    gui_fill_round(c, x + 2 + (w->ui->rtl ? width - 4 - fill : 0), y + 2, fill, height - 4, 4, accent);
}

static void overlay(ak_view* v, gui_canvas* c)
{
    gui_widget* w = v->w;
    int x = w->x, y = w->y, width = w->width, height = w->height;
    int toast = v->kind == AK_TOAST, dark = w->ui->dark || toast;
    gui_box_shadow(c, x, y, width, height, OK_THEME_RADIUS_CARD, OK_THEME_SHADOW_BUTTON, OK_THEME_SHADOW);
    gui_box(
        c,
        x,
        y,
        width,
        height,
        OK_THEME_RADIUS_CARD,
        dark ? OK_THEME_DAI : OK_THEME_PAPER,
        dark ? OK_THEME_LINE_DARK : OK_THEME_INK,
        1
    );
    gui_fontset* fonts = w->ui->fonts;
    int line = gui_fontset_line_height(fonts);
    int baseline = y + (height - (toast ? 0 : 40) - line) / 2 + gui_fontset_ascent(fonts);
    gui_canvas_clip(c, x + 10, y + 2, width - 20, height - 4);
    int text_x = w->ui->rtl ? x + width - 12 - gui_text_width(fonts, w->text, w->length) : x + 12;
    gui_draw_text(c, fonts, text_x, baseline, w->text, w->length, dark ? OK_THEME_PAPER_HI : GUI_TEXT);
    gui_canvas_unclip(c);
    if (toast)
    {
        return;
    }
    const char* labels[] = {"Cancel", "OK"};
    for (int i = 0; i < 2; ++i)
    {
        int left = x + 8 + (width - 8) * i / 2, bw = (width - 24) / 2;
        int selected = v->value == i;
        gui_box(
            c,
            left,
            y + height - 40,
            bw,
            32,
            OK_THEME_RADIUS_CONTROL,
            selected ? OK_THEME_CINNABAR : OK_THEME_PAPER_HI,
            selected && dark ? OK_THEME_GAMBOGE : OK_THEME_INK,
            selected ? 2 : 1
        );
        int n = (int)strlen(labels[i]);
        gui_draw_text(
            c,
            fonts,
            left + (bw - gui_text_width(fonts, labels[i], n)) / 2,
            y + height - 24 - line / 2 + gui_fontset_ascent(fonts),
            labels[i],
            n,
            selected ? OK_THEME_PAPER_HI : GUI_TEXT
        );
    }
}

void kit_draw(ak_app* app, gui_canvas* canvas)
{
    gui_ui* ui = &app->ui;
    kit_background(ui, canvas, canvas->width, canvas->height);
    gui_ui_draw(ui, canvas);
    for (int i = 0; i < ui->count; ++i)
    {
        ak_view* v = &app->views[i];
        if (v->kind == AK_TOAST && v->value)
        {
            overlay(v, canvas);
        }
    }
    if (app->dialog)
    {
        overlay(app->dialog, canvas);
    }
}

int ak_add(ak_app* app, int kind, ak_rect r, const char* text, ak_action action, void* user, ak_view** out)
{
    if (!app || !out || kind < AK_LABEL || kind > AK_TOAST || !valid(r) || (kind == AK_SPLIT && r.width < 32)
        || (kind == AK_DIALOG && (r.width < 160 || r.height < 80)))
    {
        return EINVAL;
    }
    if (text && strlen(text) > GUI_ENTRY_LIMIT)
    {
        return EFBIG;
    }
    gui_ui* ui = &app->ui;
    if (ui->count == GUI_MAX_WIDGETS)
    {
        return ENOSPC;
    }
    if (ui->reserved && kind == AK_FIELD)
    {
        return EBUSY;
    }
    ak_view* v = &app->views[ui->count];
    gui_widget* w = kit_control(ui, kind, r, text ? text : "", activate, v);
    if (!w)
    {
        return ENOMEM;
    }
    *v = (ak_view){.app = app, .w = w, .kind = kind, .action = action, .user = user};
    w->user = v;
    w->dark = ui->dark;
    if (kind == AK_TABLE || kind == AK_TREE)
    {
        w->draw_row = draw_row;
    }
    if (kind == AK_PROGRESS || kind == AK_SPLIT)
    {
        w->paint = paint;
    }
    if (kind == AK_SPLIT)
    {
        w->focusable = 1;
        v->value = 50;
    }
    if (kind == AK_DIALOG || kind == AK_TOAST)
    {
        w->visible = 0;
    }
    if (w->focusable && ui->focus < 0 && !app->dialog)
    {
        gui_focus(ui, w);
    }
    *out = v;
    kit_changed(app);
    return 0;
}

int ak_menu(ak_view* button, ak_action action, void* user, ak_view** out)
{
    if (!button || button->kind != AK_BUTTON || !out)
    {
        return EINVAL;
    }
    if (button->menu)
    {
        return EEXIST;
    }
    gui_ui* ui = button->w->ui;
    if (ui->count == GUI_MAX_WIDGETS)
    {
        return ENOSPC;
    }
    ak_view* v = &button->app->views[ui->count];
    gui_widget* w = gui_menu(ui, button->w, activate, v);
    if (!w)
    {
        return ENOMEM;
    }
    *v = (ak_view){.app = button->app, .w = w, .kind = KIT_MENU, .action = action, .user = user};
    size_menu(w);
    button->menu = v;
    *out = v;
    return 0;
}

ak_rect ak_bounds(const ak_view* v)
{
    const gui_widget* w = v->w;
    return (ak_rect){w->x, w->y, w->width, w->height};
}

static void layout(ak_view* v)
{
    if (!v->first)
    {
        return;
    }
    ak_rect r = ak_bounds(v);
    int left = divider(v);
    int rtl = v->w->ui->rtl;
    ak_place(rtl ? v->second : v->first, (ak_rect){r.x, r.y, left, r.height});
    ak_place(rtl ? v->first : v->second, (ak_rect){r.x + left + 8, r.y, r.width - left - 8, r.height});
}

int ak_place(ak_view* v, ak_rect r)
{
    if (!v || !valid(r) || v->kind == KIT_MENU || (v->kind == AK_SPLIT && r.width < 32)
        || (v->kind == AK_DIALOG && (r.width < 160 || r.height < 80)))
    {
        return EINVAL;
    }
    gui_widget* w = v->w;
    w->x = r.x;
    w->y = r.y;
    w->width = r.width;
    w->height = r.height;
    if (v->menu)
    {
        size_menu(v->menu->w);
    }
    if (w->kind == GUI_SCROLL)
    {
        gui_scroll_to(w, w->offset);
    }
    if (w->kind == GUI_LIST)
    {
        reveal(w);
    }
    layout(v);
    kit_changed(v->app);
    return 0;
}

int ak_panes(ak_view* v, ak_view* first, ak_view* second)
{
    if (!v || v->kind != AK_SPLIT || !first || !second || first == second || v->app != first->app
        || v->app != second->app || first->kind >= AK_SPLIT || second->kind >= AK_SPLIT)
    {
        return EINVAL;
    }
    v->first = first;
    v->second = second;
    layout(v);
    return 0;
}

ak_view* ak_focused(const ak_app* app)
{
    if (app->dialog)
    {
        return app->dialog;
    }
    return app->ui.focus < 0 ? NULL : (ak_view*)&app->views[app->ui.focus];
}

int ak_focus(ak_view* v)
{
    if (!v || !v->w->focusable || !v->w->visible || v->w->disabled)
    {
        return EINVAL;
    }
    gui_ui* ui = v->w->ui;
    if (v->app->dialog || ui->menu_open >= 0 || ui->reserved)
    {
        return EBUSY;
    }
    gui_focus(ui, v->w);
    kit_changed(v->app);
    return 0;
}

static void inactive(ak_view* v)
{
    gui_ui* ui = v->w->ui;
    if (v->app->grab == v || v->w->pressed || ui->drag == v->w - ui->widgets)
    {
        kit_cancel(v->app);
    }
    if (v->menu && v->menu->w->visible)
    {
        gui_menu_toggle(ui, v->menu->w);
    }
    if (gui_focused(ui) == v->w)
    {
        gui_focus(ui, NULL);
    }
    if (ui->paste_target == v->w - ui->widgets)
    {
        ui->paste_target = -1;
    }
}

int ak_show(ak_view* v, int visible)
{
    if (!v || v->kind == KIT_MENU)
    {
        return EINVAL;
    }
    ak_app* app = v->app;
    gui_ui* ui = &app->ui;
    if (ui->reserved && (ui->reserved == v->w || v->kind == AK_DIALOG))
    {
        return EBUSY;
    }
    if (v->kind == AK_DIALOG)
    {
        if (visible && app->dialog && app->dialog != v)
        {
            return EBUSY;
        }
        if (visible && !app->dialog)
        {
            kit_cancel(app);
            if (ui->menu_open >= 0)
            {
                gui_menu_toggle(ui, &ui->widgets[ui->menu_open]);
            }
            app->restore = ak_focused(app);
            ui->paste_target = -1;
            gui_focus(ui, NULL);
            app->dialog = v;
            v->value = 1;
        }
        else if (!visible && app->dialog == v)
        {
            kit_cancel(app);
            app->dialog = NULL;
            if (app->restore)
            {
                ak_focus(app->restore);
            }
        }
    }
    else if (v->kind == AK_TOAST)
    {
        v->value = !!visible;
    }
    else
    {
        if (!visible)
        {
            inactive(v);
        }
        v->w->visible = !!visible;
    }
    kit_changed(app);
    return 0;
}

int ak_enable(ak_view* v, int enabled)
{
    if (!v || !v->w->focusable)
    {
        return EINVAL;
    }
    if (v->w->ui->reserved == v->w)
    {
        return EBUSY;
    }
    if (!enabled)
    {
        inactive(v);
    }
    v->w->disabled = !enabled;
    kit_changed(v->app);
    return 0;
}

int ak_escape(ak_view* button)
{
    if (!button || button->kind != AK_BUTTON)
    {
        return EINVAL;
    }
    button->app->escape = button;
    return 0;
}

int ak_primary(ak_view* v, int primary)
{
    if (!v || v->kind != AK_BUTTON)
    {
        return EINVAL;
    }
    v->w->primary = !!primary;
    kit_changed(v->app);
    return 0;
}

int ak_set_text(ak_view* v, const char* text)
{
    if (!v || !text)
    {
        return EINVAL;
    }
    if (strlen(text) > GUI_ENTRY_LIMIT)
    {
        return EFBIG;
    }
    if (v->kind == AK_FIELD && v->w->ui->reserved)
    {
        return EBUSY;
    }
    if (gui_set_text(v->w, text))
    {
        return ENOMEM;
    }
    if (v->kind == AK_FIELD)
    {
        v->w->caret = v->w->length;
    }
    kit_changed(v->app);
    return 0;
}

const char* ak_text(const ak_view* v)
{
    return v->w->text;
}

static int collection(const ak_view* v)
{
    return v->kind == AK_TREE || v->kind == AK_LIST || v->kind == AK_TABS || v->kind == AK_TABLE || v->kind == KIT_MENU;
}

int ak_append(ak_view* v, int depth, const char* text)
{
    if (!v || !collection(v) || !text || depth < 0 || depth > 31 || (v->kind != AK_TREE && depth))
    {
        return EINVAL;
    }
    gui_widget* w = v->w;
    int n = w->item_count;
    if (n >= 4096 || strlen(text) > GUI_ENTRY_LIMIT)
    {
        return EFBIG;
    }
    int columns = 1;
    if (v->kind == AK_TABLE)
    {
        for (const char* p = text; *p; ++p)
        {
            columns += *p == '\t';
        }
        if (columns > 32 || (n && columns != v->value))
        {
            return EINVAL;
        }
    }
    if (v->kind == AK_TREE)
    {
        if (depth > (n ? v->branches[n - 1].depth + 1 : 0))
        {
            return EINVAL;
        }
        if (n == w->item_capacity)
        {
            struct branch* grown = realloc(v->branches, (size_t)(n ? n * 2 : 16) * sizeof(*grown));
            if (!grown)
            {
                return ENOMEM;
            }
            v->branches = grown;
        }
    }
    if (gui_list_add(w, text))
    {
        return ENOMEM;
    }
    if (v->kind == AK_TABLE)
    {
        v->value = columns;
    }
    if (v->kind == AK_TREE)
    {
        v->branches[n] = (struct branch){.depth = depth};
        flatten(v, n ? original(v, w->selected) : 0);
    }
    kit_changed(v->app);
    return 0;
}

int ak_clear(ak_view* v)
{
    if (!v || !collection(v))
    {
        return EINVAL;
    }
    if (v->app->grab == v)
    {
        kit_cancel(v->app);
    }
    if (v->kind == KIT_MENU && v->w->visible)
    {
        gui_menu_toggle(v->w->ui, v->w);
    }
    gui_list_clear(v->w);
    if (v->kind == KIT_MENU)
    {
        size_menu(v->w);
    }
    kit_changed(v->app);
    return 0;
}

int ak_value(const ak_view* v)
{
    if (collection(v))
    {
        return rows(v->w) ? original(v, v->w->selected) : -1;
    }
    return v->kind == AK_SCROLL ? v->w->offset : v->value;
}

int ak_set_value(ak_view* v, int value)
{
    if (!v || value < 0)
    {
        return EINVAL;
    }
    gui_widget* w = v->w;
    if (collection(v))
    {
        if (value >= w->item_count)
        {
            return ERANGE;
        }
        if (v->kind == AK_TREE)
        {
            int depth = v->branches[value].depth;
            for (int i = value - 1; i >= 0 && depth; --i)
            {
                if (v->branches[i].depth < depth)
                {
                    v->branches[i].closed = 0;
                    --depth;
                }
            }
            flatten(v, value);
        }
        else
        {
            w->selected = value;
        }
        if (w->kind == GUI_LIST)
        {
            reveal(w);
        }
    }
    else if (v->kind == AK_SPLIT || v->kind == AK_PROGRESS)
    {
        if (value > 100)
        {
            return ERANGE;
        }
        v->value = value;
        layout(v);
    }
    else if (v->kind == AK_SCROLL)
    {
        gui_scroll_to(w, value);
    }
    else
    {
        return EINVAL;
    }
    kit_changed(v->app);
    return 0;
}

static void content(gui_widget* w, gui_canvas* c, int x, int y, void* user)
{
    ak_view* v = user;
    gui_canvas copy = *c;
    copy.bounds = (gui_rect){c->clip_x0, c->clip_y0, c->clip_x1 - c->clip_x0, c->clip_y1 - c->clip_y0};
    v->paint(v, &copy, x, y, v->painter);
}

int ak_content(ak_view* v, int height, ak_paint paint, void* user)
{
    if (!v || v->kind != AK_SCROLL || height < 0 || height > 10000000 || !paint)
    {
        return EINVAL;
    }
    v->paint = paint;
    v->painter = user;
    v->w->content_height = height;
    v->w->draw_content = content;
    return ak_set_value(v, v->w->offset);
}

int ak_accept(ak_view* v, ak_drop drop, void* user)
{
    if (!v || v->kind >= AK_DIALOG)
    {
        return EINVAL;
    }
    v->drop = drop;
    v->receiver = user;
    return 0;
}

static void answer(ak_view* v, int choice)
{
    ak_show(v, 0);
    if (v->action)
    {
        v->action(v, choice, v->user);
    }
}

static void split_to(ak_view* v, int value)
{
    value = value < 0 ? 0 : value > 100 ? 100 : value;
    if (v->value != value)
    {
        ak_set_value(v, value);
        if (v->action)
        {
            v->action(v, value, v->user);
        }
    }
}

static void branch_key(ak_view* v, int open)
{
    int i = ak_value(v);
    if (i < 0)
    {
        return;
    }
    if (parent(v, i) && v->branches[i].closed == open)
    {
        v->branches[i].closed = !open;
        flatten(v, i);
    }
    else if (open && parent(v, i))
    {
        ak_set_value(v, i + 1);
    }
    else if (!open && v->branches[i].depth)
    {
        int depth = v->branches[i].depth;
        while (i && v->branches[i].depth >= depth)
        {
            --i;
        }
        ak_set_value(v, i);
    }
}

void kit_key(ak_app* app, const gui_key* k)
{
    gui_ui* ui = &app->ui;
    if (!k->pressed || ui->reserved)
    {
        return;
    }
    int sym = k->sym;
    int visual = (sym == GUI_KEY_RIGHT) - (sym == GUI_KEY_LEFT);
    int step = ui->rtl ? -visual : visual;
    ak_view* v = ak_focused(app);
    if (ui->menu_open >= 0)
    {
        gui_ui_key(ui, k);
    }
    else if (app->dialog)
    {
        if (k->pressed != 1)
        {
            return;
        }
        if (step || sym == GUI_KEY_TAB)
        {
            v->value = !v->value;
        }
        else if (sym == GUI_KEY_ESCAPE)
        {
            answer(v, 0);
        }
        else if (sym == GUI_KEY_ENTER || (sym == GUI_KEY_CHAR && k->utf8[0] == ' '))
        {
            answer(v, v->value);
        }
    }
    else if (sym == GUI_KEY_ESCAPE && k->pressed == 1)
    {
        int grabbed = app->grab != NULL || ui->drag >= 0;
        kit_cancel(app);
        for (int i = ui->count - 1; i >= 0; --i)
        {
            ak_view* toast = &app->views[i];
            if (toast->kind == AK_TOAST && toast->value)
            {
                answer(toast, 0);
                return;
            }
        }
        ak_view* button = app->escape;
        if (!grabbed && button && button->w->visible && !button->w->disabled)
        {
            activate(button->w, 0, button);
        }
    }
    else if (v && v->kind == AK_SPLIT && (step || sym == GUI_KEY_HOME || sym == GUI_KEY_END))
    {
        split_to(v, step ? v->value + step * 5 : sym == GUI_KEY_HOME ? 0 : 100);
    }
    else if (v && v->kind == AK_TREE && step)
    {
        branch_key(v, step > 0);
    }
    else if (v && v->kind == AK_FIELD && step)
    {
        int extend = !!(k->mods & GUI_MOD_SHIFT);
        kit_entry_move(v->w, kit_text_step(v->w, visual, extend), extend);
    }
    else
    {
        gui_ui_key(ui, k);
    }
    kit_changed(app);
}

static int inside(gui_widget* w, int x, int y)
{
    return x >= w->x && x < w->x + w->width && y >= w->y && y < w->y + w->height;
}

static ak_view* hit(ak_app* app, int x, int y)
{
    for (int i = app->ui.count - 1; i >= 0; --i)
    {
        ak_view* v = &app->views[i];
        gui_widget* w = v->w;
        if (!w->visible || w->disabled || !inside(w, x, y))
        {
            continue;
        }
        if (v->kind != AK_SPLIT || (x >= w->x + divider(v) && x < w->x + divider(v) + 8))
        {
            return v;
        }
    }
    return NULL;
}

void kit_cancel(ak_app* app)
{
    app->grab = NULL;
    app->dragged = 0;
    gui_ui_pointer_cancel(&app->ui);
    kit_changed(app);
}

void kit_motion(ak_app* app, int x, int y)
{
    ak_view* v = app->grab;
    if (v && v->kind == AK_SPLIT)
    {
        int travel = v->w->width - 32;
        if (travel > 0)
        {
            /* Preserve the grab point and the initial percentage across rounding. */
            int64_t delta = (int64_t)x - app->down_x;
            int change = delta <= -travel ? -100 : delta >= travel ? 100 : (int)(100 * delta / travel);
            split_to(v, app->down_value + (v->w->ui->rtl ? -change : change));
        }
    }
    else if (v && v->w->kind == GUI_LIST)
    {
        if (x < app->down_x - 4 || x > app->down_x + 4 || y < app->down_y - 4 || y > app->down_y + 4)
        {
            app->dragged = 1;
        }
    }
    else if (gui_ui_pointer_motion(&app->ui, x, y))
    {
        kit_changed(app);
    }
}

static int choice(ak_view* v, int x, int y)
{
    gui_widget* w = v->w;
    if (y < w->y + w->height - 40 || y >= w->y + w->height - 8)
    {
        return -1;
    }
    for (int i = 0; i < 2; ++i)
    {
        int left = w->x + 8 + (w->width - 8) * i / 2;
        if (x >= left && x < left + (w->width - 24) / 2)
        {
            return i;
        }
    }
    return -1;
}

void kit_pointer(ak_app* app, int x, int y, int pressed)
{
    gui_ui* ui = &app->ui;
    if (ui->reserved)
    {
        return;
    }
    if (pressed)
    {
        kit_cancel(app);
    }
    ak_view* held = app->grab;
    if (app->dialog)
    {
        ak_view* v = app->dialog;
        int button = choice(v, x, y);
        if (pressed && button >= 0)
        {
            app->grab = v;
            v->value = button;
        }
        else if (!pressed)
        {
            kit_cancel(app);
            if (held == v && button == v->value)
            {
                answer(v, button);
            }
        }
        kit_changed(app);
        return;
    }
    if (!pressed && held)
    {
        int moved = app->dragged;
        kit_cancel(app);
        ak_view* target = hit(app, x, y);
        if (moved && target && target->drop)
        {
            target->drop(target, held, app->down_value, target->receiver);
        }
        return;
    }
    if (ui->menu_open < 0 && pressed)
    {
        for (int i = ui->count - 1; i >= 0; --i)
        {
            ak_view* v = &app->views[i];
            if (v->kind == AK_TOAST && v->value && inside(v->w, x, y))
            {
                answer(v, 0);
                return;
            }
        }
        ak_view* v = hit(app, x, y);
        if (v && v->kind == AK_SPLIT)
        {
            ak_focus(v);
            app->grab = v;
            app->down_x = x;
            app->down_value = v->value;
            return;
        }
        if (v && v->w->kind == GUI_LIST)
        {
            gui_widget* w = v->w;
            gui_focus(ui, w);
            int row = kit_row_at(w, x, y);
            if (row >= 0)
            {
                w->selected = row;
                int item = original(v, row);
                int inset = ui->rtl ? w->x + w->width - 1 - x : x - w->x;
                if (v->kind == AK_TREE && parent(v, item) && inset >= disclosure(v, item)
                    && inset < disclosure(v, item) + 16)
                {
                    branch_key(v, v->branches[item].closed);
                }
                else if (pressed == 2)
                {
                    activate(w, row, v);
                }
                else
                {
                    app->grab = v;
                    app->down_value = item;
                    app->down_x = x;
                    app->down_y = y;
                }
            }
            kit_changed(app);
            return;
        }
    }
    gui_ui_pointer_button(ui, x, y, 0x110u, pressed);
    kit_changed(app);
}
