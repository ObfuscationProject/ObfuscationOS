#include "../../time/zone_read.h"
#include "setup.h"

#include <sys/stat.h>
#include <unistd.h>

#include <stdlib.h>

struct installer
{
    struct setup flow;
    gui_window* window;
    gui_chrome chrome;
};

static void update(struct installer* app)
{
    setenv("OK_KEYBOARD", app->flow.prefs.keyboard ? "gb" : "us", 1);
    setup_open(&app->flow);
    gui_window_redraw(app->window);
}

static void close_request(void* user)
{
    struct installer* app = user;
    if (app->flow.page != PROGRESS)
    {
        gui_window_quit(app->window, 0);
    }
}

static void key(void* user, const gui_key* k)
{
    struct installer* app = user;
    if (k->pressed == 1 && (k->mods & GUI_MOD_CTRL) && k->sym == GUI_KEY_CHAR)
    {
        if (k->utf8[0] == 'q')
        {
            close_request(app);
            return;
        }
        if (k->utf8[0] == 's')
        {
            setup_action(&app->flow, SAVE);
        }
    }
    setup_key(&app->flow, k);
    update(app);
}

static void button(void* user, int x, int y, uint32_t b, int pressed)
{
    struct installer* app = user;
    if (b != 0x110 || pressed != 1)
    {
        return;
    }
    int hit = gui_chrome_hit(WIDTH + 4, x, y);
    if (hit == GUI_CHROME_CLOSE)
    {
        close_request(app);
    }
    else if (hit == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    else
    {
        setup_click(&app->flow, x, y);
    }
    update(app);
}

static void wheel(void* user, int x, int y, int steps)
{
    (void)x;
    (void)y;
    struct installer* app = user;
    if (app->flow.page == DISKS || app->flow.page == ZONE)
    {
        setup_action(&app->flow, steps > 0 ? FOLLOWING : PREVIOUS);
        update(app);
    }
}

static void tick(void* user)
{
    struct installer* app = user;
    if (setup_poll(&app->flow))
    {
        update(app);
    }
}

static void focus(void* user, int focused)
{
    struct installer* app = user;
    app->chrome.focused = focused;
    gui_window_redraw(app->window);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct installer* app = user;
    gui_chrome_draw(&app->chrome, canvas, canvas->width, canvas->height, NULL);
    setup_draw(&app->flow, canvas, 2, GUI_CONTENT_Y);
    gui_report(
        "OK_INSTALL page=%d stage=%u percent=%u rows=%u error=%d saved=%d matched=%d target=%s\n",
        app->flow.page,
        app->flow.stage,
        app->flow.percent,
        app->flow.count,
        app->flow.error,
        app->flow.saved,
        setup_matches(&app->flow),
        app->flow.page == REVIEW ? app->flow.rows[app->flow.selected].target : "-"
    );
}

int main(void)
{
    struct stat marker;
    if (geteuid() != 1000 || lstat(SETUP_SESSION, &marker))
    {
        return 1;
    }
    static struct installer app;
    setup_init(&app.flow, 0, NULL);
    app.flow.rows = calloc(SETUP_MAX_ROWS, sizeof(*app.flow.rows));
    const char* name = gui_display_name("installer", "Installer");
    char rule[TS_ZONE_SIZE];
    struct ts_zone zone = ts_zone_read(rule);
    app.flow.prefs.zone = zone.city >= 0 ? zone.city : 0;
    app.flow.prefs.language = gui_names_locale() == GUI_LOCALE_ZH;
    if (!app.flow.rows || gui_chrome_open(&app.chrome, NULL, name) || !setup_fonts(&app.flow, app.chrome.data))
    {
        return 1;
    }
    gui_window_handlers handlers = {
        .draw = draw,
        .key = key,
        .pointer_button = button,
        .wheel = wheel,
        .close = close_request,
        .timer = tick,
        .focus = focus
    };
    app.chrome.window = app.window =
        gui_window_open(name, "org.obfuscationos.installer", WIDTH + 4, HEIGHT + GUI_CONTENT_Y + 2, &handlers, &app);
    if (!app.window)
    {
        return 1;
    }
    gui_window_set_timer(app.window, 100);
    int result = gui_window_run(app.window);
    gui_report("OK_INSTALL closed\n");
    gui_window_close(app.window);
    setup_free(&app.flow);
    gui_chrome_close(&app.chrome);
    return result;
}
