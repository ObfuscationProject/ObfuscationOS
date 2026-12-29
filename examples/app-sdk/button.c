#include <gui/gui.h>
#include <stdio.h>

struct app
{
    gui_window* window;
    gui_ui ui;
    unsigned clicks;
};

static void count(gui_widget* button, int index, void* user)
{
    (void)index;
    struct app* app = user;
    char label[32];
    snprintf(label, sizeof(label), "Clicks: %u", ++app->clicks);
    gui_set_text(button, label);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, OK_THEME_PAPER);
    gui_ui_draw(&app->ui, canvas);
}

static void pointer(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    gui_window_redraw(app->window);
}

static void cancel(void* user)
{
    struct app* app = user;
    gui_ui_pointer_cancel(&app->ui);
    gui_window_redraw(app->window);
}

static void key(void* user, const gui_key* event)
{
    struct app* app = user;
    gui_ui_key(&app->ui, event);
    gui_window_redraw(app->window);
}

static void quit(void* user)
{
    struct app* app = user;
    gui_window_quit(app->window, 0);
}

int main(void)
{
    static struct app app;
    gui_fontset* fonts = gui_open_ui_fonts(NULL, OK_THEME_FONT_UI);
    if (!fonts)
    {
        perror("open desktop fonts");
        return 1;
    }
    gui_ui_init(&app.ui, fonts);
    gui_widget* button = gui_button(&app.ui, 40, 32, 160, 40, "Click me", count, &app);
    int status = 1;
    if (button)
    {
        button->primary = 1;
        gui_focus(&app.ui, button);
        const gui_window_handlers handlers = {
            .draw = draw,
            .key = key,
            .pointer_button = pointer,
            .pointer_cancel = cancel,
            .close = quit,
            .widgets = &app.ui
        };
        app.window = gui_window_open("Counter", "org.example.counter", 240, 104, &handlers, &app);
        if (app.window)
        {
            status = gui_window_run(app.window);
            gui_window_close(app.window);
        }
        else
        {
            perror("open desktop window");
        }
    }
    gui_ui_free(&app.ui);
    gui_fontset_close(fonts);
    return status;
}
