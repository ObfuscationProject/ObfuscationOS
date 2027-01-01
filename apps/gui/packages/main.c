#include "notify.h"
#include "packages.h"

#include <errno.h>

#include <string.h>

enum
{
    WIDTH = 620,
    HEIGHT = GUI_CONTENT_Y + 408
};

struct app
{
    struct packages view;
    struct pkg_job job;
    gui_window* window;
    gui_chrome chrome;
    unsigned events, drawn;
    int focus, browsing, replay, report;
};

/* Only the opening catalogue is replayed. No key or password frames. */
static void record(void* user, const char* text, size_t size)
{
    struct app* app = user;
    if (app->replay && gui_reporting() && size < 1024)
    {
        char hex[2049];
        gui_hex(hex, text, size);
        gui_report("OK_PACKAGES ev=%u sample=%s\n", ++app->events, hex);
    }
    packages_record(&app->view, text, size);
    if (app->view.page != READING)
    {
        app->view.ui.dirty = 1;
    }
}

static void finish(struct app* app, int failed)
{
    struct packages* p = &app->view;
    gui_window_set_timer(app->window, 0);
    pkg_dispose(&app->job);
    if (app->replay)
    {
        gui_report("OK_PACKAGES ev=%u select=%d\n", ++app->events, failed);
    }
    if (p->page == AUTHORIZING)
    {
        if (!p->error)
        {
            p->error = gui_text("Could not confirm access. Try again later.", "暂时无法验证管理员权限，请稍后重试。");
        }
        packages_page(p, BROWSE);
    }
    else
    {
        int changing = p->page == CHANGING;
        packages_finish(p, failed);
        if (changing)
        {
            gui_notify(
                failed || p->failed || p->error ? gui_text("Package change failed.", "软件包更改失败。")
                                                : gui_text("Package change complete.", "软件包更改完成。"),
                1
            );
        }
    }
}

static void after(struct app* app)
{
    struct packages* p = &app->view;
    if (p->quit)
    {
        gui_window_quit(app->window, 0);
        return;
    }
    if (p->submit)
    {
        p->submit = 0;
        int failed = pkg_auth(&app->job, &p->password);
        packages_page(p, AUTHORIZING);
        if (failed)
        {
            finish(app, 1);
        }
        else
        {
            gui_window_set_timer(app->window, 50);
        }
    }
    if (p->reload)
    {
        p->reload = 0;
        if (pkg_read(&app->job))
        {
            finish(app, 1);
        }
        else
        {
            gui_window_set_timer(app->window, 50);
        }
    }
    if (p->page == BROWSE && app->job.fd >= 0)
    {
        /* Cancelled while waiting for AUTH. RUN has not been sent. */
        gui_window_set_timer(app->window, 0);
        pkg_dispose(&app->job);
    }
    if (p->ui.dirty)
    {
        gui_window_redraw(app->window);
    }
}

static void timer(void* user)
{
    struct app* app = user;
    if (app->job.fd < 0)
    {
        return;
    }
    int result = pkg_poll(&app->job, &app->view, record, app);
    if (result)
    {
        finish(app, result < 0);
    }
    after(app);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    packages_draw(&app->view, canvas);
    app->drawn = app->events;
    app->focus = app->chrome.focused;
    app->browsing = app->view.page == BROWSE;
    app->report = app->replay;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    if (app->report)
    {
        gui_report(
            "OK_PACKAGES frame=%u events=%u browse=%d focus=%d digest=0x%08x\n",
            frame,
            app->drawn,
            app->browsing,
            app->focus,
            digest
        );
    }
}

static void key(void* user, const gui_key* key)
{
    struct app* app = user;
    if (key->pressed && app->view.page != READING)
    {
        app->replay = 0;
    }
    packages_key(&app->view, key);
    after(app);
}

static void close_request(void* user)
{
    struct app* app = user;
    app->replay = 0;
    packages_close(&app->view);
    after(app);
}

static void button(void* user, int x, int y, uint32_t b, int pressed)
{
    struct app* app = user;
    if (pressed && b == 0x110u)
    {
        int hit = gui_chrome_hit(WIDTH, x, y);
        if (hit == GUI_CHROME_CLOSE)
        {
            close_request(user);
            return;
        }
        if (hit == GUI_CHROME_MINIMIZE)
        {
            gui_window_minimize(app->window);
        }
    }
    if (pressed && app->view.page != READING)
    {
        app->replay = 0;
    }
    packages_button(&app->view, x, y, b, pressed);
    after(app);
}

static void motion(void* user, int x, int y)
{
    struct app* app = user;
    if (gui_ui_pointer_motion(&app->view.ui, x, y))
    {
        after(app);
    }
}

static void cancel(void* user)
{
    struct app* app = user;
    gui_ui_pointer_cancel(&app->view.ui);
    after(app);
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    app->replay = 0;
    packages_wheel(&app->view, x, y, steps);
    after(app);
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    app->chrome.focused = focused;
    if (!focused)
    {
        gui_secret_clear(&app->view.password);
    }
    gui_window_redraw(app->window);
}

static int text_state(void* user, gui_text_state* out)
{
    struct app* app = user;
    return gui_ui_text_state(&app->view.ui, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct app* app = user;
    app->replay = 0;
    packages_text(&app->view, edit);
    after(app);
}

static void paste(void* user, const char* text, size_t size, int error)
{
    struct app* app = user;
    if (!error && app->view.page == BROWSE && gui_ui_paste(&app->view.ui, text, size))
    {
        packages_filter(&app->view);
        after(app);
    }
}

int main(int argc, char** argv)
{
    static struct app app = {.job = {.fd = -1, .master = -1, .slave = -1}, .replay = 1};
    const char* dir = NULL;
    if (argc == 3 && !strcmp(argv[1], "--font-dir"))
    {
        dir = argv[2];
    }
    else if (argc != 1)
    {
        return 2;
    }
    int status = 1;
    const char* title = gui_display_name("pkg", "Package Manager");
    if (!gui_chrome_open_app(&app.chrome, dir, title, GUI_FACE_UI, OK_THEME_FONT_UI)
        || packages_init(&app.view, &app.chrome))
    {
        goto end;
    }
    gui_window_handlers handlers = {
        .widgets = &app.view.ui,
        .draw = draw,
        .key = key,
        .pointer_button = button,
        .pointer_motion = motion,
        .pointer_cancel = cancel,
        .wheel = wheel,
        .paste = paste,
        .close = close_request,
        .focus = focus,
        .text_state = text_state,
        .text_edit = text_edit,
        .timer = timer,
        .presented = presented
    };
    app.window = gui_window_open(title, "org.obfuscationos.pkg", WIDTH, HEIGHT, &handlers, &app);
    if (!app.window)
    {
        goto end;
    }
    app.view.ui.clipboard = gui_window_clipboard(app.window);
    char hex[260];
    gui_hex(hex, title, strlen(title));
    gui_report(
        "OK_PACKAGES ready window=%dx%d font=%d catalog=1 language=%d title=%s\n",
        WIDTH,
        HEIGHT,
        OK_THEME_FONT_UI,
        gui_names_locale() == GUI_LOCALE_ZH,
        hex
    );
    after(&app);
    status = gui_window_run(app.window);
    gui_window_close(app.window);
end:
    pkg_dispose(&app.job);
    packages_free(&app.view);
    gui_chrome_close(&app.chrome);
    if (status)
    {
        gui_message("OK_PACKAGES fail=window errno=%d\n", errno);
    }
    gui_report("OK_PACKAGES exit=%d\n", status);
    return status;
}
