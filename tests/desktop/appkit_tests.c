/* A scripted window drives the same gallery and handlers as the guest. */
#include "kit_internal.h"
#define GALLERY_TEST
#include "../../examples/app-sdk/gallery.c"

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

int main(int argc, char** argv)
{
    assert(argc == 2);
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
