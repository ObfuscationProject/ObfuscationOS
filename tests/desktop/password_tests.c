/* Real Settings fields, focus, reports and request. No display server. */
#define main settings_main
#include "../../apps/gui/settings/wlsettings.c"
#undef main
#include <assert.h>
#include <stdarg.h>

static int timer, watched, reports;
static struct app window;

int gui_reporting(void)
{
    return 1;
}

void gui_message(const char* format, ...)
{
    char message[256];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    assert(
        !strcmp(message, "OK_PREFS password-frame=3 digest=-\n") || !strcmp(message, "OK_PREFS password=failed\n")
        || !strcmp(message, "OK_PREFS password=changed\n")
    );
    ++reports;
}

void gui_window_set_timer(gui_window* w, int ms)
{
    timer = ms;
}

int gui_window_watch(gui_window* w, int fd, short events)
{
    assert(events == POLLIN && !watched);
    watched = fd;
    return 0;
}

void gui_window_unwatch(gui_window* w, int fd)
{
    assert(watched == fd);
    watched = 0;
}

void gui_window_set_title(gui_window* w, const char* title)
{
    abort();
}

void gui_window_quit(gui_window* w, int status)
{
}

void gui_window_redraw(gui_window* w)
{
}

int gui_text_width(gui_fontset* fonts, const char* text, size_t length)
{
    return (int)length * 8;
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    return 16;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    return 12;
}

int gui_text_caret_x(gui_fontset* fonts, const char* text, size_t length, size_t offset)
{
    return 0;
}

static void type(const char* text)
{
    while (*text)
    {
        gui_key press = {.sym = *text == '\n' ? GUI_KEY_ENTER : GUI_KEY_CHAR, .pressed = 1, .utf8 = {*text++}};
        key(&window, &press);
        press.pressed = 0;
        key(&window, &press);
    }
}

static void empty(prefs_app* app)
{
    const gui_secret zero[3] = {0};
    assert(!memcmp(zero, app->secrets, sizeof(zero)));
}

#ifdef OK_GUI_NATIVE
static int save_desktop(void* context, const char* key, const char* value)
{
    return gui_settings_set(&key, &value, 1);
}

static void desktop_page(prefs_app* app)
{
    gui_key enter = {.sym = GUI_KEY_ENTER, .code = 28, .pressed = 1};
    gui_focus(&app->ui, app->desktop);
    prefs_key(app, &enter);
    assert(app->options->visible && app->options->item_count == 4 + GUI_SC_COUNT);
    assert(gui_focused(&app->ui) == app->options);
    for (int i = 0; i < 3; ++i)
    {
        app->options->selected = i;
        prefs_key(app, &enter);
        assert(gui_access_read() == (2u << i) - 1);
    }
    app->options->selected = 3;
    prefs_key(app, &(gui_key){.sym = GUI_KEY_LEFT, .pressed = 1});
    assert(gui_desktops_read() == 8);
    prefs_key(app, &enter);
    assert(gui_desktops_read() == 2);
    app->options->selected = 4 + GUI_SC_FILES;
    prefs_key(app, &enter);
    assert(app->capture);
    prefs_key(app, &(gui_key){.code = 32, .mods = GUI_MOD_SUPER, .pressed = 1});
    assert(!app->capture && strstr(app->status->text, "已使用"));
    assert(!gui_settings_own("shortcuts"));
    prefs_key(app, &enter);
    prefs_key(app, &(gui_key){.code = 33, .mods = GUI_MOD_SUPER, .pressed = 1});
    gui_shortcuts keys;
    gui_shortcuts_load(&keys);
    assert(keys.chord[GUI_SC_FILES] == gui_chord(33, GUI_MOD_SUPER));
    assert(strstr(app->options->items[4 + GUI_SC_FILES], "Super+F"));
    gui_focus(&app->ui, app->defaults);
    prefs_key(app, &enter);
    gui_shortcuts_load(&keys);
    assert(keys.chord[GUI_SC_FILES] == gui_chord(18, GUI_MOD_SUPER));
    prefs_key(app, &(gui_key){.sym = GUI_KEY_ESCAPE, .pressed = 1});
    assert(!app->options->visible && gui_focused(&app->ui) == app->desktop);
    gui_focus(&app->ui, app->names);
}
#endif

int main(void)
{
    gui_key enter = {.sym = GUI_KEY_ENTER, .pressed = 1};
    gui_key tab = {.sym = GUI_KEY_TAB, .pressed = 1, .mods = GUI_MOD_SHIFT};
    gui_key escape = {.sym = GUI_KEY_ESCAPE, .pressed = 1};
    gui_text_state state = {0};
    prefs_app* app = &window.prefs;
    prefs_io io = {.change = change_password, .context = &window};
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    assert(!prefs_init(app, NULL, NULL, &io, 440, 420) && !strcmp(app->password->text, "口令"));
#ifdef OK_GUI_NATIVE
    setenv("OKGUI_SETTINGS", "settings.conf", 1);
    app->io.save = save_desktop;
    desktop_page(app);
#endif
    prefs_key(app, &tab);
    prefs_key(app, &enter);
    assert(app->password_page && !app->display->visible && gui_focused(&app->ui) == app->fields[0]);
    assert(!gui_ui_text_state(&app->ui, &state));
    type("old\nnew\nother\n");
    assert(!app->waiting && strstr(app->status->text, "不一样"));
    empty(app);
    type("old\n");
    for (int i = 0; i < 129; ++i)
    {
        type("x");
    }
    type("\nnew\n");
    assert(!app->waiting && strstr(app->status->text, "ASCII"));
    empty(app);
    type("old");
    assert(app->secrets[0].length == 3 && !app->fields[0]->length);
    window.drawn_password = 1;
    presented(&window, 3, 12345);
    assert(reports == 1);
    window.chrome.focused = 1;
    focus(&window, 0);
    empty(app);
    type("old\nnew\nnew\n");
    empty(app);
    assert(timer && watched && app->waiting);
    type("ignored\n");
    prefs_key(app, &escape);
    assert(app->password_page);
    empty(app);
    while (watched)
    {
        ready(&window, watched, POLLIN);
    }
    assert(reports == 2 && !timer && !app->waiting && !strcmp(app->status->text, "口令已更改。"));
    type("old\nnew\nnew\n");
    assert(app->waiting);
    timeout(&window);
    assert(!watched && !timer && !app->waiting && strstr(app->status->text, "未确认"));
    type("old");
    prefs_key(app, &escape);
    empty(app);
    assert(!app->password_page && app->display->visible);
    prefs_key(app, &enter);
    type("old");
    prefs_free(app);
    empty(app);
    return 0;
}
