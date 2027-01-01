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

size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step)
{
    (void)fonts, (void)text, (void)length, (void)caret, (void)anchor, (void)step;
    abort();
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

static int edit_settings(void* context, const char* key, const char* value, const gui_settings_edit* edit)
{
    int replaced;
    return gui_settings_apply(&key, &value, 1, &replaced, edit);
}

static const gui_key activate = {.sym = GUI_KEY_ENTER, .code = 28, .pressed = 1};

static void open_desktop(struct app* w)
{
    prefs_io io = {.save = save_desktop, .edit = edit_settings, .context = w};
    assert(!prefs_init(&w->prefs, NULL, NULL, &io, 440, 420));
    gui_focus(&w->prefs.ui, w->prefs.desktop);
    prefs_key(&w->prefs, &activate);
    assert(w->prefs.options->visible && !w->prefs.system->visible);
}

static struct app first, second;

static void two_windows(const char* file)
{
    assert(!setenv("OKGUI_SETTINGS", file, 1));
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    open_desktop(&first);
    open_desktop(&second);
}

static void close_windows(void)
{
    prefs_free(&first.prefs);
    prefs_free(&second.prefs);
}

static void edit_row(struct app* w, int index)
{
    w->prefs.options->selected = index;
    prefs_key(&w->prefs, &activate);
}

static void access_merge(void)
{
    two_windows("access.conf");
    edit_row(&first, 0);
    edit_row(&second, 1);
    assert(gui_access_read() == (GUI_LESS_MOTION | GUI_LARGE_TEXT));
    close_windows();
}

static void count_merge(void)
{
    two_windows("desktops.conf");
    edit_row(&first, 3);
    edit_row(&second, 3);
    assert(gui_desktops_read() == 4);
    close_windows();
}

static void focus_refresh(void)
{
    two_windows("focus.conf");
    edit_row(&first, 2);
    edit_row(&first, 3);
    second.prefs.options->selected = 7;
    focus(&second, 1);
    assert(second.prefs.access == GUI_CONTRAST && second.prefs.desktops == 3);
    assert(second.prefs.options->selected == 7 && strstr(second.prefs.options->items[2], "On"));
    focus(&second, 0);
    close_windows();
}

static void bind_key(struct app* w, int row, unsigned code)
{
    edit_row(w, 4 + row);
    assert(w->prefs.capture);
    prefs_key(&w->prefs, &(gui_key){.code = code, .mods = GUI_MOD_SUPER, .pressed = 1});
    assert(!w->prefs.capture);
}

static void shortcut_merge(void)
{
    two_windows("merge.conf");
    bind_key(&first, GUI_SC_FILES, 33);
    bind_key(&second, GUI_SC_LOCK, 34);
    gui_shortcuts keys;
    gui_shortcuts_load(&keys);
    assert(keys.chord[GUI_SC_FILES] == gui_chord(33, GUI_MOD_SUPER));
    assert(keys.chord[GUI_SC_LOCK] == gui_chord(34, GUI_MOD_SUPER));
    close_windows();
}

static void shortcut_conflict(void)
{
    two_windows("conflict.conf");
    bind_key(&first, GUI_SC_FILES, 33);
    bind_key(&second, GUI_SC_LOCK, 33);
    assert(strstr(second.prefs.status->text, "already uses"));
    gui_shortcuts keys;
    gui_shortcuts_load(&keys);
    assert(keys.chord[GUI_SC_FILES] == gui_chord(33, GUI_MOD_SUPER));
    close_windows();
}

static void capture_extended(void)
{
    two_windows("extended.conf");
    edit_row(&first, 4 + GUI_SC_AREA);
    prefs_key(&first.prefs, &(gui_key){.code = 355, .pressed = 1});
    assert(!first.prefs.capture && !gui_settings_own("shortcuts"));
    assert(strstr(first.prefs.status->text, "cannot be used"));
    gui_key reserved[] =
        {{.code = 49, .mods = GUI_MOD_CTRL | GUI_MOD_ALT}, {.code = 66}, {.code = 68, .mods = GUI_MOD_SHIFT}};
    for (unsigned i = 0; i < sizeof(reserved) / sizeof(*reserved); ++i)
    {
        edit_row(&first, 4 + GUI_SC_AREA);
        reserved[i].pressed = 1;
        prefs_key(&first.prefs, &reserved[i]);
        assert(!first.prefs.capture && !gui_settings_own("shortcuts"));
        assert(strstr(first.prefs.status->text, "Reserved"));
    }
    close_windows();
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
    assert(!app->options->visible && gui_focused(&app->ui) == app->desktop && app->system->visible);
    gui_focus(&app->ui, app->system);
    prefs_key(app, &enter);
    assert(app->page == PREFS_SYSTEM && !app->desktop->visible);
    for (int i = 0; i < 32; ++i)
    {
        assert(!gui_list_add(app->pages, "Row"));
    }
    prefs_wheel(app, app->pages->x + 8, app->pages->y + 8, 1);
    assert(app->pages->top == 3);
    prefs_key(app, &(gui_key){.sym = GUI_KEY_ESCAPE, .pressed = 1});
    assert(app->desktop->visible && app->system->visible);
    gui_focus(&app->ui, app->names);
}
#endif

static void test_network_layout(void)
{
    prefs_app* app = &window.prefs;
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    assert(!prefs_init(app, NULL, NULL, &(prefs_io){0}, 440, 420));
    assert(!strcmp(app->network->text, "Network"));
    assert(app->display->x == 18 && app->sound->x == 118 && app->password->x == 210);
    assert(app->language->x + app->language->width < app->network->x && app->network->y == app->language->y);
    assert(app->network->x + app->network->width <= app->done->x + app->done->width);
    gui_focus(&app->ui, app->network);
    prefs_key(app, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 1});
    assert(app->network_page && app->net_status->visible && !app->system->visible && !app->admin->visible);
#ifdef OK_GUI_NATIVE
    assert(!app->desktop->visible && app->network->y != app->desktop->y);
#endif
    prefs_key(app, &(gui_key){.sym = GUI_KEY_RIGHT, .pressed = 1});
    assert(app->values[0]->visible && !app->mode->visible);
    prefs_key(app, &(gui_key){.sym = GUI_KEY_RIGHT, .pressed = 1});
    assert(app->mode->visible && app->temporary->visible);
    assert(!strstr(app->status->text, "stored only"));
    gui_widget* list = app->net_status;
    network_status6(list, "manual6", "pending");
    network_status6(list, "manual6", "duplicate");
    network_status6(list, "manual6", "applied");
    network_status6(list, "manual6", "unsupported");
    network_status6(list, "error6", "SIOCADDRT=ENETUNREACH 101");
    network_status6(list, "temporary", "yes");
    assert(list->item_count == 6);
    assert(strstr(list->items[0], "Checking") && strstr(list->items[1], "Duplicate"));
    assert(strstr(list->items[2], "applied") && strstr(list->items[3], "unavailable"));
    assert(
        strstr(list->items[4], "router") && !strstr(list->items[4], "101") && !strstr(list->items[4], "SIOCADDRT")
        && strstr(list->items[5], "on")
    );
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
#ifdef OK_GUI_NATIVE
    access_merge();
    count_merge();
    focus_refresh();
    shortcut_merge();
    shortcut_conflict();
    capture_extended();
#endif
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    assert(!prefs_init(app, NULL, NULL, &io, 440, 420) && !strcmp(app->password->text, "口令"));
#ifdef OK_GUI_NATIVE
    setenv("OKGUI_SETTINGS", "settings.conf", 1);
    app->io.save = save_desktop;
    app->io.edit = edit_settings;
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
    assert(app->net_admin->visible && !gui_ui_text_state(&app->ui, &state));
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
    assert(!app->network_page && app->network->visible && !app->net_admin->visible);
    prefs_free(app);
    empty(app);
    return 0;
}
