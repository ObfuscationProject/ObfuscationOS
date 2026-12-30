/* Drive the chooser without a display connection or a real capture grant. */
#define send shot_send
#define main shot_main
#define gui_now_ms shot_time
#define gui_window_minimize shot_hide
#define native_request shot_request
#include "../../apps/gui/screenshot/main.c"
#undef main

#include <assert.h>

static uint64_t now = 1000;
static unsigned hidden, copied;

uint64_t shot_time(void)
{
    return now;
}

void shot_hide(gui_window* window)
{
    ++hidden;
    window->press = 0;
}

int shot_request(gui_window* window, unsigned request, void* record)
{
    struct ok_window_clipboard* item = record;
    assert(request == OK_WINDOW_IOC_SET_CLIPBOARD && item->size == sizeof(*item));
    assert(!strcmp(item->type, "image/png") && item->length == 3 && !memcmp((void*)(uintptr_t)item->data, "png", 3));
    copied = item->serial;
    return 0;
}

ssize_t shot_send(int fd, const void* data, size_t size, int flags)
{
    assert(fd >= 0 && size == 1 && *(const unsigned char*)data == SHOT_AREA && flags == MSG_NOSIGNAL);
    return 1;
}

static void test_capture(void)
{
    uint32_t frame[18] = {4, 4, 0x112233};
    for (unsigned i = 0; i < 3; ++i)
    {
        int ends[2];
        assert(!pipe(ends));
        if (i == 2)
        {
            frame[0] = 8193;
        }
        size_t length = i == 1 ? sizeof(frame) - 1 : sizeof(frame);
        assert(write(ends[1], frame, length) == (ssize_t)length);
        close(ends[1]);
        static struct app client;
        client.channel = ends[0];
        client.mode = SHOT_AREA;
        int status = capture(&client);
        assert(i ? status == -1 : status == 0);
        if (!i)
        {
            gui_rect area = client.view.image.area;
            assert(area.x == 1 && area.y == 1 && area.width == 2 && area.height == 2);
            assert(client.view.image.pixels[0] == 0x112233);
        }
        free(client.view.image.pixels);
        client.view.image = (struct shot_image){0};
        close(ends[0]);
    }
}

int main(int argc, char** argv)
{
    static struct app app;
    static gui_window window;
    static uint32_t pixels[472 * 244];
    gui_canvas canvas;
    assert(argc == 2);
    test_capture();
    gui_canvas_init(&canvas, pixels, 472, 244, 472);
    assert(gui_chrome_open_app(&app.chrome, argv[1], "Screenshot", GUI_FACE_UI, OK_THEME_FONT_UI));
    struct shot_view* v = &app.view;
    assert(!shot_init(v, &app.chrome));
    app.window = &window;
    shot_page(v, FAILED);
    v->image.error = EACCES;
    shot_draw(v, &canvas);
    uint32_t failure = gui_canvas_digest(&canvas);
    v->image.error = ENOSPC;
    shot_draw(v, &canvas);
    assert(gui_canvas_digest(&canvas) == failure);
    v->image.error = 0;
    shot_page(v, CHOOSE);
    shot_draw(v, &canvas);
    assert(gui_canvas_digest(&canvas) != failure);
    for (unsigned i = 0; i < 4; ++i)
    {
        app.channel = i == 0 ? -1 : 3;
        app.shown = i != 1;
        app.chrome.focused = i != 2;
        window.press = i == 3 ? 0 : 10;
        v->action = v->primary;
        act(&app);
        assert(v->page == UNAVAILABLE && !app.confirmed && !hidden);
        timer(&app);
        assert(!window.quit);
        shot_page(v, CHOOSE);
    }

    gui_report(
        "OK_SHOT ready window=472x244 font=%d chooser=1 language=0 title=53637265656e73686f74\n",
        OK_THEME_FONT_UI
    );
    focus(&app, 1);
    draw(&app, &canvas);
    presented(&app, 1, gui_canvas_digest(&canvas));
    gui_key right = {.sym = GUI_KEY_RIGHT, .code = 106, .pressed = 1};
    key(&app, &right);
    key(&app, &(gui_key){.sym = GUI_KEY_TAB, .code = 15, .pressed = 1});
    key(&app, &right);
    draw(&app, &canvas);
    presented(&app, 2, gui_canvas_digest(&canvas));
    window.press = 42;
    key(&app, &(gui_key){.sym = GUI_KEY_ENTER, .code = 28, .pressed = 1});
    assert(app.confirmed && app.mode == SHOT_WINDOW && hidden == 1 && app.serial == 42);
    now = 3999;
    timer(&app);
    assert(app.confirmed && !window.quit);
    now++;
    timer(&app);
    assert(app.confirmed && window.quit);

    window.quit = app.confirmed = 0;
    v->image.png = (unsigned char*)"png";
    v->image.length = 3;
    assert(!copy_image(&window, 0, &v->image) && !copied);
    assert(copy_image(&window, app.serial, &v->image) && copied == 42);
    v->image.length = OK_WINDOW_MAX_CLIPBOARD + 1;
    assert(!copy_image(&window, 43, &v->image) && copied == 42);
    app.due = 0;
    finished(&app, 0);
    assert(!app.due && v->page == SAVED && !v->copy->visible);
    app.drawn = v->page;
    presented(&app, 3, 0);
    assert(app.due == now + 8000);
    now += 8000;
    timer(&app);
    assert(window.quit && !app.open_files);
    window.quit = 0;
    key(&app, &(gui_key){.sym = GUI_KEY_ENTER, .code = 28, .pressed = 1});
    assert(app.open_files && window.quit);
    app.open_files = window.quit = 0;
    shot_page(v, WRITING);
    key(&app, &(gui_key){.sym = GUI_KEY_ENTER, .code = 28, .pressed = 1});
    assert(!v->closing && !window.quit);
    close_request(&app);
    assert(v->closing && !window.quit);
    key(&app, &(gui_key){.sym = GUI_KEY_ESCAPE, .pressed = 1});
    assert(!v->closing && !window.quit);
    shot_page(v, SELECT_AREA);
    close_request(&app);
    assert(v->page == DISCARD && !window.quit && gui_focused(&v->ui) == v->primary);
    key(&app, &(gui_key){.sym = GUI_KEY_LEFT, .pressed = 1});
    assert(gui_focused(&v->ui) == v->secondary);
    key(&app, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 2});
    assert(!window.quit && v->page == DISCARD);
    key(&app, &right);
    key(&app, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 1});
    assert(v->page == SELECT_AREA && !window.quit);
    close_request(&app);
    v->action = v->secondary;
    act(&app);
    assert(window.quit && !app.open_files);
    gui_ui_free(&v->ui);
    gui_chrome_close(&app.chrome);
    return 0;
}
