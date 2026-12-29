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

static void test_network_layout(void)
{
    prefs_app* app = &window.prefs;
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    assert(!prefs_init(app, NULL, NULL, &(prefs_io){0}, 440, 420));
    assert(!strcmp(app->network->text, "Network"));
    assert(app->display->x == 18 && app->sound->x == 118 && app->password->x == 210);
    assert(app->names->x + app->names->width < app->network->x && app->network->y == app->names->y);
    assert(app->network->x + app->network->width <= app->done->x + app->done->width);
    gui_focus(&app->ui, app->network);
    prefs_key(app, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 1});
    assert(app->network_page && app->net_status->visible);
    prefs_key(app, &(gui_key){.sym = GUI_KEY_RIGHT, .pressed = 1});
    assert(app->values[0]->visible && !app->mode->visible);
    prefs_key(app, &(gui_key){.sym = GUI_KEY_RIGHT, .pressed = 1});
    assert(app->mode->visible && app->temporary->visible);
    assert(app->values[2]->y + app->values[2]->height < app->cancel->y);
    prefs_free(app);
}

int main(void)
{
    test_network_layout();
    gui_key enter = {.sym = GUI_KEY_ENTER, .pressed = 1};
    gui_key tab = {.sym = GUI_KEY_TAB, .pressed = 1, .mods = GUI_MOD_SHIFT};
    gui_key escape = {.sym = GUI_KEY_ESCAPE, .pressed = 1};
    gui_text_state state = {0};
    prefs_app* app = &window.prefs;
    prefs_io io = {.change = change_password, .context = &window};
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    assert(!prefs_init(app, NULL, NULL, &io, 440, 420) && !strcmp(app->password->text, "口令"));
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
    prefs_key(app, &escape);
    assert(!app->password_page && app->network->visible && !strcmp(app->network->text, "网络"));
    app->io.network_save = network_save;
    window.network = (struct network_job){.fd = -1, .master = -1, .slave = -1};
    app->network->action(app->network, 0, app);
    assert(app->network_page && !app->network->visible && app->net_status->visible);
    app->tabs->action(app->tabs, 1, app);
    gui_set_text(app->values[0], "192.0.2.8/24");
    gui_set_text(app->values[1], "192.0.2.1");
    gui_set_text(app->values[2], "192.0.2.53");
    app->tabs->action(app->tabs, 2, app);
    assert(app->mode->visible && !app->values[0]->length);
    app->mode->selected = 1;
    app->temporary->selected = 1;
    gui_set_text(app->values[0], "2001:db8::8/64");
    gui_set_text(app->values[1], "fe80::1");
    gui_set_text(app->values[2], "2001:db8::53");
    app->tabs->action(app->tabs, 3, app);
    assert(app->admin->visible && !gui_ui_text_state(&app->ui, &state));
    setenv("TEST_NETWORK", "1", 1);
    setenv("TEST_USER_SERVER", "1", 1);
    type("old\n");
    assert(!app->saving_network);
    empty(app);
    unsetenv("TEST_USER_SERVER");
    type("old\n");
    empty(app);
    assert(app->saving_network && app->tabs->disabled);
    for (int i = 0; i < 40 && app->saving_network; i++)
    {
        timeout(&window);
    }
    assert(!app->saving_network && strstr(app->status->text, "已保存") && window.network.fd < 0);
    prefs_key(app, &escape);
    assert(!app->network_page && app->network->visible && !app->admin->visible);
    prefs_free(app);
    empty(app);
    return 0;
}
