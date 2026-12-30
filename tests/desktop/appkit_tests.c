/* A scripted window drives the same gallery and handlers as the guest. */
#include "kit_internal.h"
#define GALLERY_TEST
#include "../../examples/app-sdk/gallery.c"
#define main pictures_main
#include "../../examples/app-sdk/pictures.c"
#undef main

#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct gallery demo;
static gui_window_handlers events;
static uint64_t now;
static int watched = -1, delay, quit, completed, ticks, pastes;
static char copied[64];
static pthread_t owner;
static uint32_t pixels[580 * 448];
static gui_canvas canvas;

uint64_t gui_now_ms(void)
{
    return now;
}

gui_window* gui_window_open(
    const char* title,
    const char* id,
    int width,
    int height,
    const gui_window_handlers* h,
    void* user
)
{
    assert(!strcmp(id, "org.example.gallery") && user == demo.app && h->widgets == &demo.app->ui);
    gui_canvas_init(&canvas, pixels, width, height, width);
    events = *h;
    return (gui_window*)user;
}

void gui_window_close(gui_window* window)
{
    assert(quit);
}

void gui_window_quit(gui_window* window, int status)
{
    assert(!status);
    quit = 1;
}

void gui_window_redraw(gui_window* window)
{
    assert(window);
}

int gui_window_watch(gui_window* window, int fd, short mask)
{
    assert(watched == -1 && mask == POLLIN);
    watched = fd;
    return 0;
}

void gui_window_unwatch(gui_window* window, int fd)
{
    assert(fd == watched);
    watched = -1;
}

void gui_window_set_timer(gui_window* window, int ms)
{
    delay = ms;
}

static int copy(void* user, const char* s, size_t length)
{
    assert(length < sizeof(copied));
    memcpy(copied, s, length);
    copied[length] = 0;
    return 0;
}

static void paste(void* user)
{
    ++pastes;
}

gui_clipboard gui_window_clipboard(gui_window* window)
{
    return (gui_clipboard){copy, paste, window};
}

static void key(int sym)
{
    events.key(demo.app, &(gui_key){.sym = sym, .pressed = 1});
}

static void press(int x, int y, int clicks)
{
    events.pointer_button(demo.app, x, y, 0x110u, clicks);
}

static void click(int x, int y)
{
    press(x, y, 1);
    press(x, y, 0);
}

static unsigned draw(void)
{
    events.draw(demo.app, &canvas);
    return gui_canvas_digest(&canvas);
}

static void layout(void)
{
    ak_rect r = {7, 9, 101, 69}, cell;
    assert(!ak_cell(r, 3, 2, 4, 5, 0, &cell));
    assert(cell.x == 77 && cell.y == 45 && cell.width == 31 && cell.height == 33);
    assert(!ak_cell(r, 3, 2, 4, 5, AK_RTL, &cell) && cell.x == 7);
    assert(ak_cell(r, 3, 2, 4, 6, 0, &cell) == EINVAL);
    assert(ak_cell(r, 0, 2, 0, 0, 0, &cell) == EINVAL);
    assert(ak_cell(r, 3, 2, 50, 0, 0, &cell) == EINVAL);
    assert(ak_cell(r, 3, 2, INT32_MAX, 1, 0, &cell) == EINVAL);
    assert(ak_place(demo.split, (ak_rect){0, 0, 30, 12}) == EINVAL);
    assert(ak_panes(demo.split, demo.list, demo.list) == EINVAL);
    assert(ak_append(demo.tree, 4, "bad") == EINVAL);
    assert(ak_append(demo.table, 0, "short") == EINVAL);
    assert(ak_set_value(demo.progress, 101) == ERANGE);
    assert(ak_set_value(demo.list, 8) == ERANGE);
    assert(ak_style(demo.app, 0, 4) == EINVAL);
    assert(ak_focus(demo.progress) == EINVAL);
    assert(ak_focus(demo.toast) == EINVAL);
}

static void escaped(ak_view* button, int value, void* user)
{
    ++*(int*)user;
}

static void pane_order(const char* fonts)
{
    ak_app* app = NULL;
    ak_view *field, *list, *split;
    ak_rect area = {0, 0, 360, 100};
    assert(!ak_create(&app, "org.example.panes", fonts));
    assert(!ak_add(app, AK_LIST, area, NULL, NULL, NULL, &list));
    assert(!ak_add(app, AK_FIELD, area, "two", NULL, NULL, &field));
    assert(!ak_add(app, AK_SPLIT, area, NULL, NULL, NULL, &split));
    assert(!ak_panes(split, list, field));
    kit_pointer(app, 200, 20, 1);
    kit_pointer(app, 200, 20, 0);
    assert(ak_focused(app) == field);
    assert(!ak_style(app, AK_RTL, 14));
    assert(ak_bounds(field).x == 0);
    kit_pointer(app, 8, 20, 1);
    assert(app->ui.drag >= 0);
    kit_cancel(app);
    for (int i = 0; i < 10; ++i)
    {
        assert(!ak_append(list, 0, "row"));
    }
    assert(!ak_enable(list, 0));
    assert(!gui_ui_wheel(&app->ui, 240, 10, 1));
    assert(!ak_enable(list, 1));
    assert(gui_ui_wheel(&app->ui, 240, 10, 1) && list->w->top == 3);
    int calls = 0;
    ak_view* cancel;
    assert(!ak_add(app, AK_BUTTON, area, "Cancel", escaped, &calls, &cancel));
    assert(ak_escape(field) == EINVAL && !ak_escape(cancel));
    gui_key esc = {.pressed = 1, .sym = GUI_KEY_ESCAPE};
    ak_show(cancel, 0);
    kit_key(app, &esc);
    ak_show(cancel, 1);
    ak_enable(cancel, 0);
    kit_key(app, &esc);
    ak_enable(cancel, 1);
    kit_key(app, &esc);
    esc.pressed = 2;
    kit_key(app, &esc);
    assert(calls == 1);
    ak_view* tree;
    assert(!ak_add(app, AK_TREE, area, "", NULL, NULL, &tree));
    assert(!ak_append(tree, 0, "first") && !ak_append(tree, 1, "hidden") && !ak_append(tree, 0, "last"));
    assert(!ak_focus(tree));
    kit_key(app, &(gui_key){.pressed = 1, .sym = GUI_KEY_RIGHT});
    kit_key(app, &(gui_key){.pressed = 1, .sym = GUI_KEY_CHAR, .utf8 = "l"});
    assert(ak_value(tree) == 2);
    ak_destroy(app);
}

static void field(void)
{
    ak_app* app = demo.app;
    assert(!ak_focus(demo.field));
    assert(!ak_set_text(
        demo.field,
        "a\xcc\x81"
        "b"
    ));
    key(GUI_KEY_LEFT);
    key(GUI_KEY_BACKSPACE);
    assert(!strcmp(ak_text(demo.field), "b"));
    assert(!ak_set_text(demo.field, "abc"));
    press(24, 80, 1);
    events.pointer_motion(app, 320, 80);
    press(320, 80, 0);
    gui_key shortcut;
    gui_key_translate(46, GUI_MOD_CTRL, 1, &shortcut);
    events.key(app, &shortcut);
    assert(!strcmp(copied, "abc"));
    assert(!ak_paste(demo.field) && pastes == 1);
    events.paste(app, "a\nb", 3, 0);
    assert(!strcmp(ak_text(demo.field), "a b"));
    assert(!ak_copy(app, "copy") && !strcmp(copied, "copy"));
    gui_key_translate(47, GUI_MOD_CTRL, 1, &shortcut);
    events.key(app, &shortcut);
    key(GUI_KEY_TAB);
    events.paste(app, "stale", 5, 0);
    assert(pastes == 2 && !strcmp(ak_text(demo.field), "a b"));
    click(340, 80);
    gui_text_state state = {0};
    assert(events.text_state(app, &state) && state.caret == 3 && state.field);
    gui_text_edit edit = {.commit = "", .preedit = "ni", .preedit_length = 2, .begin = 2, .end = 2};
    events.text_edit(app, &edit);
    assert(app->ui.preedit.length == 2);
    draw();
    int applied = 0;
    edit = (gui_text_edit){.commit = "你", .commit_length = 3, .preedit = "", .applied = &applied};
    assert(gui_ui_text_reserve(&app->ui, &edit));
    assert(ak_show(demo.dialog, 1) == EBUSY && ak_set_text(demo.field, "lost") == EBUSY);
    edit.prepared = 1;
    events.text_edit(app, &edit);
    assert(applied && !strcmp(ak_text(demo.field), "a b你"));
    key(GUI_KEY_ENTER);
    assert(demo.toast->value);
    key(GUI_KEY_ESCAPE);
    assert(!demo.toast->value);
    assert(!ak_style(app, AK_RTL | AK_DARK, 17));
    assert(!ak_set_text(demo.field, "אבג"));
    gui_fontset* f = app->ui.fonts;
    assert(gui_text_caret_x(f, "אבג", 6, 0) > gui_text_caret_x(f, "אבג", 6, 2));
    assert(gui_text_offset_at(f, "אבג", 6, 0) == 6);
    assert(gui_text_offset_at(f, "אבג", 6, 100) == 0);
    key(GUI_KEY_RIGHT);
    assert(events.text_state(app, &state) && state.caret == 4);
    key(GUI_KEY_BACKSPACE);
    assert(!strcmp(ak_text(demo.field), "אג"));
    assert(!ak_set_text(demo.field, "אב12"));
    gui_shaped shape = {0};
    assert(!gui_shape(f, "אב12", 6, &shape) && shape.count == 4);
    assert(shape.glyphs[0].cluster == 4 && shape.glyphs[1].cluster == 5 && shape.glyphs[3].cluster == 0);
    gui_shaped_free(&shape);
    assert(!ak_style(app, 0, 14));
}

static void field_arrows(unsigned flags, const char* text, size_t start, size_t right)
{
    ak_app* app = demo.app;
    assert(!ak_style(app, flags, 14));
    assert(!ak_focus(demo.field) && !ak_set_text(demo.field, text));
    gui_widget* w = demo.field->w;
    w->caret = start;
    int x = gui_text_caret_x(app->ui.fonts, text, w->length, start);
    events.key(app, &(gui_key){.pressed = 1, .sym = GUI_KEY_RIGHT, .mods = GUI_MOD_SHIFT});
    assert(w->caret == right && w->marked && w->mark == start);
    assert(gui_text_caret_x(app->ui.fonts, text, w->length, right) > x);
    key(GUI_KEY_LEFT);
    assert(w->caret == start && !w->marked);
    key(GUI_KEY_RIGHT);
    assert(w->caret == right);
    key(GUI_KEY_LEFT);
    assert(w->caret == start);
}

static void fallback_order(unsigned flags, const char* text, const size_t* offsets, size_t count)
{
    assert(!ak_style(demo.app, flags, 14));
    gui_shaped shape = {0};
    assert(!gui_shape(demo.app->ui.fonts, text, strlen(text), &shape) && shape.count == count);
    for (size_t i = 0; i < count; ++i)
    {
        assert(shape.glyphs[i].cluster == offsets[i]);
    }
    gui_shaped_free(&shape);
}

static void field_reset(void)
{
    assert(!ak_focus(demo.field) && !ak_set_text(demo.field, "abc"));
    key(GUI_KEY_HOME);
    events.key(demo.app, &(gui_key){.pressed = 1, .sym = GUI_KEY_END, .mods = GUI_MOD_SHIFT});
    assert(!ak_set_text(demo.field, ak_text(demo.field)));
    assert(!demo.field->w->marked && demo.field->w->caret == 3);
}

static void toast_expiry(void)
{
    ak_app* app = demo.app;
    assert(!ak_focus(demo.field) && !ak_set_text(demo.field, ""));
    toast(&demo, "Saved");
    gui_text_edit edit = {.commit = "你", .commit_length = 3, .preedit = ""};
    assert(gui_ui_text_reserve(&app->ui, &edit));
    now += 3500;
    events.timer(app);
    assert(!ak_value(demo.toast) && !delay);
    assert(ak_show(demo.field, 0) == EBUSY && ak_enable(demo.field, 0) == EBUSY);
    edit.prepared = 1;
    events.text_edit(app, &edit);
    assert(!strcmp(ak_text(demo.field), "你"));
}

static void reserved_field(void)
{
    ak_app* app = demo.app;
    assert(!ak_focus(demo.field) && !ak_set_text(demo.field, "a"));
    gui_text_edit edit = {.commit = "b", .commit_length = 1, .preedit = ""};
    assert(gui_ui_text_reserve(&app->ui, &edit));
    assert(!ak_enable(demo.theme, 0) && !ak_enable(demo.theme, 1));
    assert(!ak_show(demo.list, 0) && !ak_show(demo.list, 1));
    edit.prepared = 1;
    events.text_edit(app, &edit);
    assert(!strcmp(ak_text(demo.field), "ab"));
}

static void overlay_text(ak_view* v)
{
    assert(!ak_style(demo.app, AK_RTL, 14));
    assert(!ak_set_text(v, "ABC") && !ak_show(v, 1));
    draw();
    ak_rect r = ak_bounds(v);
    int height = r.height - (v == demo.dialog ? 40 : 0);
    int left = 0, right = 0;
    uint32_t background = v == demo.dialog ? OK_THEME_PAPER : OK_THEME_DAI;
    for (int y = r.y + 8; y < r.y + height - 8; ++y)
    {
        for (int i = 10; i < 80; ++i)
        {
            left += pixels[y * canvas.stride + r.x + i] != background;
            right += pixels[y * canvas.stride + r.x + r.width - i] != background;
        }
    }
    assert(!left && right);
    assert(!ak_show(v, 0));
}

static void tree_indent(unsigned flags)
{
    assert(!ak_style(demo.app, flags, 14));
    ak_view* tree = demo.tree;
    assert(!ak_clear(tree) && !ak_append(tree, 0, "A") && !ak_append(tree, 1, "B") && !ak_append(tree, 2, "C"));
    ak_rect r = ak_bounds(tree);
    int y = r.y + gui_row_height(&demo.app->ui) + 6;
    click(flags ? r.x + r.width - 10 : r.x + 10, y);
    key(GUI_KEY_DOWN);
    assert(ak_value(tree) == 2);
    click(flags ? r.x + r.width - 29 : r.x + 29, y);
    key(GUI_KEY_DOWN);
    assert(ak_value(tree) == 1);
}

static void divider_grab(unsigned flags)
{
    assert(!ak_style(demo.app, flags, 14) && !ak_set_value(demo.split, 36));
    int x = ak_bounds(flags ? demo.list : demo.table).x - 7;
    press(x, 160, 1);
    events.pointer_motion(demo.app, x, 190);
    assert(ak_value(demo.split) == 36);
    events.pointer_motion(demo.app, x + 52, 190);
    assert(ak_value(demo.split) == (flags ? 26 : 46));
    press(x + 52, 190, 0);
}

static void held_button(void)
{
    ak_view* button = &demo.app->views[3];
    press(420, 30, 1);
    assert(!ak_show(demo.theme, 0));
    press(420, 30, 0);
    assert(demo.app->dialog == demo.dialog);
    assert(!ak_show(demo.dialog, 0) && !ak_show(demo.theme, 1));
    press(420, 30, 1);
    assert(!ak_enable(button, 0) && !ak_enable(button, 1));
    press(420, 30, 0);
    assert(!demo.app->dialog);
}

static void held_selection(void)
{
    assert(!ak_set_text(demo.field, "hello"));
    draw();
    press(24, 80, 1);
    assert(!ak_enable(demo.theme, 0));
    events.pointer_motion(demo.app, 320, 80);
    press(320, 80, 0);
    assert(demo.field->w->marked && demo.field->w->caret == 5);
    assert(!ak_enable(demo.theme, 1));
    press(24, 80, 1);
    assert(!ak_show(demo.field, 0) && !ak_show(demo.field, 1));
    assert(demo.app->ui.drag == -1);
}

static void held_row(void)
{
    assert(!ak_set_value(demo.progress, 0));
    press(60, 126, 1);
    events.pointer_motion(demo.app, 100, 392);
    assert(!ak_enable(demo.theme, 0));
    press(100, 392, 0);
    assert(ak_value(demo.progress) == 20);
    assert(!ak_enable(demo.theme, 1) && !ak_show(demo.toast, 0));
    press(60, 126, 1);
    assert(!ak_show(demo.list, 0) && !ak_show(demo.list, 1));
    assert(!demo.app->grab);
}

static void row_edges(int raw)
{
    gui_ui* ui = &demo.app->ui;
    int row = gui_row_height(ui);
    ak_view* list = demo.list;
    ak_rect r = {16, 120, 150, 2 * row + 18};
    assert(!ak_place(list, r) && !ak_append(list, 0, "Fourth"));
    assert(!ak_set_value(list, 2) && list->w->top == 1);
    assert(!ak_set_value(demo.progress, 0));
    int bottom = r.y + 2 + 2 * row;
    if (raw)
    {
        gui_ui_pointer_button(ui, 60, bottom, 0x110, 1);
        assert(ak_value(list) == 2);
        gui_ui_pointer_button(ui, 60, r.y + 1, 0x110, 1);
        assert(ak_value(list) == 2);
        gui_ui_pointer_button(ui, 60, r.y + 2, 0x110, 1);
        assert(ak_value(list) == 1);
        return;
    }
    press(60, bottom, 2);
    assert(ak_value(list) == 2 && ak_value(demo.progress) == 0);
    press(60, bottom + 5, 1);
    assert(!demo.app->grab && ak_value(list) == 2);
    press(60, bottom - 1, 2);
    assert(ak_value(demo.progress) == 60);
}

static void menu_edges(void)
{
    click(320, 30);
    ak_rect r = ak_bounds(demo.menu);
    click(r.x + 10, r.y + 1);
    assert(demo.menu->w->visible);
    click(r.x + 1, r.y + 10);
    assert(demo.menu->w->visible);
    key(GUI_KEY_ESCAPE);
}

static void tab_edges(unsigned flags)
{
    ak_view* tabs;
    assert(!ak_style(demo.app, flags, 14));
    assert(!ak_add(demo.app, AK_TABS, (ak_rect){10, 10, 101, 30}, "", NULL, NULL, &tabs));
    assert(!ak_append(tabs, 0, "One") && !ak_append(tabs, 0, "Two") && !ak_append(tabs, 0, "Three"));
    assert(!ak_focus(tabs));
    int edge = 10 + OK_THEME_BORDER_FOCUS + (101 - 2 * OK_THEME_BORDER_FOCUS) * 2 / 3;
    click(edge - 1, 20);
    assert(ak_value(tabs) == 1);
    click(edge, 20);
    assert(ak_value(tabs) == (flags ? 0 : 2));
    assert(!ak_show(tabs, 0));
}

static void pictures(unsigned columns)
{
    /* Padding makes a spill past the last source row observable without an invalid read. */
    uint32_t source[810], result[402 * 2] = {0};
    for (size_t i = 0; i < 810; ++i)
    {
        source[i] = i + 1;
    }
    image im = {.cols = columns, .rows = columns == 400 ? 2 : 1, .pixels = source};
    gui_canvas c;
    gui_canvas_init(&c, result, 402, 2, 402);
    ak_rect saved = ak_bounds(demo.scroll);
    assert(!ak_place(demo.scroll, (ak_rect){0, 0, 412, 260}));
    paint_picture(demo.scroll, &c, 0, 0, &im);
    assert(result[0] == 1 && result[399] == source[399 * columns / 400]);
    assert(!result[400] && !result[401]);
    if (im.rows == 2)
    {
        assert(result[402] == 401 && result[801] == 800 && !result[802] && !result[803]);
    }
    assert(!ak_place(demo.scroll, saved));
}

static void controls(void)
{
    ak_app* app = demo.app;
    ak_view *options = &app->views[1], *button = &app->views[3];
    assert(ak_focused(app) == demo.theme);
    key(GUI_KEY_TAB);
    assert(ak_focused(app) == options);
    assert(!ak_enable(button, 0));
    key(GUI_KEY_TAB);
    assert(ak_focused(app) == demo.field);
    events.key(app, &(gui_key){.pressed = 1, .sym = GUI_KEY_TAB, .mods = GUI_MOD_SHIFT});
    assert(ak_focused(app) == options);
    assert(!ak_enable(button, 1) && !ak_show(button, 0));
    key(GUI_KEY_TAB);
    assert(ak_focused(app) == demo.field);
    assert(!ak_show(button, 1));
    click(320, 30);
    assert(demo.menu->w->visible);
    key(GUI_KEY_ESCAPE);
    assert(!demo.menu->w->visible);
    key(GUI_KEY_ENTER);
    key(GUI_KEY_DOWN);
    key(GUI_KEY_ENTER);
    assert(app->ui.reduced_motion);
    press(420, 32, 1);
    assert(button->w->pressed);
    events.pointer_cancel(app);
    press(420, 32, 0);
    assert(!app->dialog);
    click(320, 30);
    click(250, 60);
    assert(gui_fontset_size(app->ui.fonts) == 17);
    for (int dark = 0; dark <= 1; ++dark)
    {
        if (dark)
        {
            click(180, 30);
        }
        assert(ak_value(demo.theme) == dark);
        unsigned normal = draw();
        assert(pixels[0] == (dark ? OK_THEME_INK : OK_THEME_PAPER));
        click(320, 30);
        assert(draw() != normal);
        key(GUI_KEY_ESCAPE);
        click(420, 30);
        assert(app->dialog == demo.dialog && ak_focus(demo.field) == EBUSY);
        assert(draw() != normal);
        click(32, 80);
        assert(ak_focused(app) == demo.dialog);
        key(GUI_KEY_TAB);
        key(GUI_KEY_ENTER);
        assert(!app->dialog && ak_focused(app) == button);
        assert(!strcmp(ak_text(demo.toast), "Cancelled") && draw() != normal);
        click(110, 402);
        assert(!demo.toast->value);
        key(GUI_KEY_ENTER);
        click(380, 256);
        assert(!app->dialog && !strcmp(ak_text(demo.toast), "Accepted"));
        key(GUI_KEY_ESCAPE);
        assert(!demo.toast->value);
        events.key(app, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = " "});
        key(GUI_KEY_ESCAPE);
        assert(!app->dialog);
        now += 3500;
        events.timer(app);
        assert(!demo.toast->value);
    }
    assert(!ak_focus(demo.theme));
    key(GUI_KEY_LEFT);
    assert(!app->ui.dark);
    assert(!ak_style(app, 0, 14));
    int row = gui_row_height(&app->ui);
    ak_view* lists[] = {demo.list, demo.table, demo.tree};
    for (int i = 0; i < 3; ++i)
    {
        ak_view* v = lists[i];
        ak_rect r = ak_bounds(v);
        click(r.x + 50, r.y + row + 4);
        assert(ak_focused(app) == v && ak_value(v) == 1);
        key(GUI_KEY_DOWN);
        key(GUI_KEY_ENTER);
        assert(ak_value(v) == 2 && ak_value(demo.progress) == 60);
        press(r.x + 60, r.y + 6, 2);
        press(r.x + 60, r.y + 6, 0);
        assert(ak_value(v) == 0 && ak_value(demo.progress) == 20);
    }
    key(GUI_KEY_LEFT);
    key(GUI_KEY_END);
    assert(ak_value(demo.tree) == 0);
    key(GUI_KEY_RIGHT);
    key(GUI_KEY_RIGHT);
    assert(ak_value(demo.tree) == 1);
    click(45, 256 + row);
    key(GUI_KEY_DOWN);
    assert(ak_value(demo.tree) == 3);
    assert(!ak_set_value(demo.tree, 2) && ak_value(demo.tree) == 2);
    assert(!ak_focus(demo.split));
    int before = ak_bounds(demo.list).width;
    key(GUI_KEY_RIGHT);
    assert(ak_bounds(demo.list).width > before);
    press(ak_bounds(demo.table).x - 4, 160, 1);
    events.pointer_motion(app, 350, 160);
    press(350, 160, 0);
    assert(ak_bounds(demo.list).width > 300);
    assert(ak_bounds(demo.table).x == 24 + ak_bounds(demo.list).width);
    click(340, 280);
    key(GUI_KEY_PAGE_DOWN);
    assert(ak_value(demo.scroll) == 112);
    events.wheel(app, 340, 280, -1);
    assert(ak_value(demo.scroll) == 112 - 3 * row);
    events.wheel(app, 340, 280, 8);
    assert(ak_value(demo.scroll) == 208);
    click(26, 390);
    assert(ak_focused(app) == demo.scroll);
    press(60, 125 + row, 1);
    events.pointer_motion(app, 100, 392);
    events.pointer_cancel(app);
    press(100, 392, 0);
    assert(ak_value(demo.progress) == 20);
    press(60, 125 + row, 1);
    events.pointer_motion(app, 100, 392);
    press(100, 392, 0);
    assert(ak_value(demo.progress) == 40 && demo.toast->value);
    key(GUI_KEY_ESCAPE);
    assert(!ak_clear(demo.tree) && ak_value(demo.tree) == -1);
    assert(!ak_append(demo.tree, 0, "New"));
}

static int work(void* user)
{
    assert(!pthread_equal(owner, pthread_self()));
    return 73;
}

static void complete(ak_app* app, int result, void* user)
{
    assert(pthread_equal(owner, pthread_self()) && result == 73 && user == app);
    ++completed;
}

static void tick(ak_app* app, int id, void* user)
{
    assert(id == 8 && user == app);
    if (++ticks == 2)
    {
        assert(!ak_cancel_timer(app, 8));
    }
}

static int notify(void* user, const char* id, const char* message)
{
    assert(user == demo.app && !strcmp(id, "org.example.gallery") && !strcmp(message, "Ready"));
    return EAGAIN;
}

int gui_window_run(gui_window* window)
{
    ak_app* app = demo.app;
    assert(delay == 5);
    now += 4;
    events.timer(app);
    assert(!ticks && delay == 1);
    now += 1;
    events.timer(app);
    assert(ticks == 1 && delay == 5);
    now += 16;
    events.timer(app);
    assert(ticks == 2 && !delay);
    assert(ak_cancel_timer(app, 8) == ENOENT);
    assert(watched >= 0 && ak_background(app, work, complete, app) == EBUSY);
    struct pollfd p = {.fd = watched, .events = POLLIN};
    assert(poll(&p, 1, 5000) == 1);
    events.ready(app, p.fd, p.revents);
    assert(watched == -1 && completed == 1);
    controls();
    field();
    field_arrows(AK_RTL, "hello", 2, 3);
    field_arrows(AK_RTL, "版本发布", 6, 9);
    field_arrows(AK_RTL, "אב12", 6, 2);
    field_arrows(0, "אבג", 4, 2);
    fallback_order(AK_RTL, "版本3发布", (size_t[]){0, 3, 6, 7, 10}, 5);
    fallback_order(AK_RTL, "１２", (size_t[]){0, 3}, 2);
    fallback_order(0, "א。ב", (size_t[]){5, 2, 0}, 3);
    field_reset();
    held_button();
    held_selection();
    held_row();
    toast_expiry();
    reserved_field();
    row_edges(0);
    row_edges(1);
    menu_edges();
    tab_edges(0);
    tab_edges(AK_RTL);
    overlay_text(demo.toast);
    overlay_text(demo.dialog);
    tree_indent(0);
    tree_indent(AK_RTL);
    divider_grab(0);
    divider_grab(AK_RTL);
    pictures(400);
    pictures(800);
    assert(!ak_background(app, work, complete, app));
    events.close(app);
    return 0;
}

static void files(ak_app* app, const char* fonts)
{
    char* data = NULL;
    size_t length;
    struct stat st;
    assert(!ak_write("sample", "abc", 3));
    assert(ak_read("sample", 2, &data, &length) == EFBIG);
    assert(!ak_read("sample", 3, &data, &length) && length == 3 && !strcmp(data, "abc"));
    free(data);
    assert(!ak_save(app, "style", "dark"));
    assert(!ak_save(app, "style", "light"));
    assert(!stat(".config/org.example.gallery/style", &st) && (st.st_mode & 0777) == 0600);
    assert(!ak_load(app, "style", &data) && !strcmp(data, "light"));
    free(data);
    assert(ak_save(app, "../other", "bad") == EINVAL);
    assert(ak_save(app, "..", "bad") == EINVAL);
    assert(!symlink("style", ".config/org.example.gallery/link"));
    assert(ak_load(app, "link", &data) != 0 && ak_save(app, "link", "change") != 0);
    ak_app* other = NULL;
    assert(ak_create(&other, "../unsafe", fonts) == EINVAL);
    assert(!ak_create(&other, "org.example.other", fonts));
    assert(ak_load(other, "style", &data) == ENOENT);
    ak_destroy(other);
    assert(ak_notify(app, "Ready") == ENOTSUP);
    ak_set_notifier(app, notify, app);
    assert(ak_notify(app, "Ready") == EAGAIN);
}

static int release_error;

static int release_data(const char* path, size_t limit, char** data, size_t* length)
{
    assert(!strcmp(path, "/etc/os-release") && limit == 4096);
    if (release_error)
    {
        return release_error;
    }
    *data = strdup("\n");
    *length = 1;
    return 0;
}

#define ak_read release_data
#define main about_main
#include "../../apps/gui/about/main.c"
#undef main
#undef ak_read

static void about(const char* fonts)
{
    for (int missing = 0; missing < 2; ++missing)
    {
        ak_app* app;
        release_error = missing ? ENOENT : 0;
        assert(!ak_create(&app, "org.obfuscationos.about", fonts) && !build(app));
        assert(ak_focused(app) == app->escape);
        kit_key(app, &(gui_key){.pressed = 1, .sym = GUI_KEY_TAB, .mods = GUI_MOD_SHIFT});
        gui_widget* list = gui_focused(&app->ui);
        assert(list->item_count == 1 && strstr(list->items[0], gui_text("Reopen", "重新打开")));
        app->window = (gui_window*)app;
        kit_key(app, &(gui_key){.pressed = 1, .sym = GUI_KEY_ESCAPE});
        assert(quit);
        quit = 0;
        app->window = NULL;
        ak_destroy(app);
    }
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    about(argv[1]);
    pane_order(argv[1]);
    owner = pthread_self();
    char path[512];
    assert(getcwd(path, sizeof(path)) && !setenv("HOME", path, 1));
    assert(!ak_create(&demo.app, "org.example.gallery", argv[1]));
    assert(!gallery_build(&demo));
    layout();
    files(demo.app, argv[1]);
    assert(!ak_timer(demo.app, 8, 5, 1, tick, demo.app));
    assert(!ak_background(demo.app, work, complete, demo.app));
    assert(!ak_run(demo.app, "Gallery", 580, 448));
    assert(completed == 1 && watched == -1 && quit);
    ak_destroy(demo.app);
    puts("PASS AppKit gallery, input, files, timers and completion");
    return 0;
}
