/* wlcalc: the display connection and the events replayed by the hosted renderer. */
#include "calc.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct app
{
    calculator calc;
    gui_window* window;
    gui_chrome chrome;
    unsigned events, drawn;
    int focus;
    unsigned warning;
    char state[160];
};

static int fail(const char* step)
{
    gui_message("OK_CALC fail=%s errno=%d\n", step, errno);
    return 1;
}

static void after(struct app* app)
{
    if (app->calc.quit)
    {
        gui_window_quit(app->window, 0);
    }
    else if (app->calc.ui.dirty)
    {
        gui_window_redraw(app->window);
    }
    else
    {
        gui_report("OK_CALC unchanged=%u drawn=%u\n", app->events, app->drawn);
    }
}

static void key(void* user, const gui_key* event)
{
    struct app* app = user;
    gui_report("OK_CALC ev=%u key=%u mods=%u pressed=%d\n", ++app->events, event->code, event->mods, event->pressed);
    calc_key(&app->calc, event);
    after(app);
}

static void button(void* user, int x, int y, uint32_t b, int pressed)
{
    struct app* app = user;
    gui_report("OK_CALC ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, b, pressed, x, y);
    if (b == 0x110u && pressed && gui_chrome_hit(app->calc.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    calc_button(&app->calc, x, y, b, pressed);
    after(app);
}

static void cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_CALC ev=%u cancel\n", ++app->events);
    gui_ui_pointer_cancel(&app->calc.ui);
    after(app);
}

static void motion(void* user, int x, int y)
{
    struct app* app = user;
    if (app->calc.ui.drag >= 0)
    {
        gui_report("OK_CALC ev=%u motion x=%d y=%d\n", ++app->events, x, y);
        calc_motion(&app->calc, x, y);
        after(app);
    }
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    gui_report("OK_CALC ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    calc_wheel(&app->calc, x, y, steps);
    after(app);
}

static int copy(void* context, const char* text, size_t length)
{
    int result = gui_window_copy(context, text, length);
    gui_report("OK_CALC copy result=%d\n", result ? errno : 0);
    return result;
}

static void paste(void* user, const char* text, size_t length, int error)
{
    struct app* app = user;
    if (length > GUI_ENTRY_LIMIT)
    {
        error = EFBIG;
    }
    if (error)
    {
        gui_report("OK_CALC ev=%u paste-error=%d\n", ++app->events, error);
        calc_paste_failed(&app->calc, error);
    }
    else
    {
        if (gui_reporting())
        {
            static char hex[2 * GUI_ENTRY_LIMIT + 1];
            gui_hex(hex, text, length);
            gui_report(
                "OK_CALC ev=%u paste=%s bytes=%lu fnv=0x%08x\n",
                ++app->events,
                length ? hex : "-",
                (unsigned long)length,
                gui_fnv1a(text, length)
            );
        }
        calc_paste(&app->calc, text, length);
    }
    after(app);
}

static int text_state(void* user, gui_text_state* out)
{
    struct app* app = user;
    return gui_ui_text_state(&app->calc.ui, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct app* app = user;
    gui_report_text("OK_CALC", ++app->events, edit);
    calc_text(&app->calc, edit);
    after(app);
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    app->chrome.focused = focused;
    gui_window_redraw(app->window);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    calculator* c = &app->calc;
    calc_draw(c, canvas);
    app->drawn = app->events;
    app->warning = c->warning;
    app->focus = app->chrome.focused;
    if (gui_reporting())
    {
        snprintf(
            app->state,
            sizeof(app->state),
            "result=%s error=%d base=%d history=%d",
            c->plain[0] ? c->plain : "-",
            c->error,
            c->base,
            c->count
        );
    }
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    app->calc.shown = app->warning;
    gui_report(
        "OK_CALC frame=%u events=%u %s focus=%d digest=0x%08x\n",
        frame,
        app->drawn,
        app->state,
        app->focus,
        digest
    );
}

static void close_request(void* user)
{
    struct app* app = user;
    gui_report("OK_CALC ev=%u close\n", ++app->events);
    calc_close(&app->calc);
    after(app);
}

int main(int argc, char** argv)
{
    static struct app app;
    int width = 580, height = GUI_CONTENT_Y + 390, size = OK_THEME_FONT_UI;
    const char* dir = NULL;
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "--font-dir") && i + 1 < argc)
        {
            dir = argv[++i];
        }
        else if (!strcmp(argv[i], "--font-size") && i + 1 < argc)
        {
            size = atoi(argv[++i]);
        }
        else if (!strcmp(argv[i], "--size") && i + 1 < argc)
        {
            if (sscanf(argv[++i], "%dx%d", &width, &height) != 2)
            {
                return 2;
            }
        }
        else
        {
            fprintf(stderr, "usage: wlcalc [--size WxH] [--font-dir DIR] [--font-size PX]\n");
            return 2;
        }
    }
    if (size < 12 || size > 17)
    {
        return 2;
    }
    const char* title = gui_display_name("calc", "Calculator");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, dir, title, GUI_FACE_UI, size);
    if (!fonts || calc_init(&app.calc, fonts, &app.chrome, width, height))
    {
        gui_ui_free(&app.calc.ui);
        gui_chrome_close(&app.chrome);
        return fail("init");
    }
    gui_window_handlers handlers = {
        .widgets = &app.calc.ui,
        .draw = draw,
        .key = key,
        .pointer_button = button,
        .pointer_cancel = cancel,
        .pointer_motion = motion,
        .wheel = wheel,
        .paste = paste,
        .close = close_request,
        .focus = focus,
        .presented = presented,
        .text_state = text_state,
        .text_edit = text_edit
    };
    app.window = gui_window_open(title, "org.obfuscationos.calc", width, height, &handlers, &app);
    if (!app.window)
    {
        gui_ui_free(&app.calc.ui);
        gui_chrome_close(&app.chrome);
        return fail("window");
    }
    app.calc.ui.clipboard = gui_window_clipboard(app.window);
    app.calc.ui.clipboard.copy = copy;
    char hex[260];
    gui_hex(hex, title, strlen(title));
    gui_report(
        "OK_CALC ready window=%dx%d font=%d mode=math language=%d title=%s\n",
        width,
        height,
        size,
        app.calc.zh,
        hex
    );
    int status = gui_window_run(app.window);
    if (status && errno != ENXIO)
    {
        fail("dispatch");
    }
    gui_window_close(app.window);
    gui_ui_free(&app.calc.ui);
    gui_chrome_close(&app.chrome);
    gui_report("OK_CALC exit=%d\n", status);
    return status;
}
