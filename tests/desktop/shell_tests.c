/*
 * Unit tests of the shell's pure parts (hosted model tests): sessiond's
 * client lines, secrets, key repeat, the settings files, the desktop entries,
 * the greeter's states and the panel's geometry.
 *
 *   shell_tests FONT_DIR NAMES_TSV ENTRIES_DIR SCRATCH_DIR
 */
#include "desktop.h"
#include "greeter.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t largest;
void* __real_malloc(size_t);

void* __wrap_malloc(size_t size)
{
    if (size > largest)
    {
        largest = size;
    }
    return __real_malloc(size);
}

static int icons;
int __real_gui_icon_find(const char* name);

int __wrap_gui_icon_find(const char* name)
{
    ++icons;
    return __real_gui_icon_find(name);
}

static int checks, failures;

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            ++failures;                                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                                \
        }                                                                                                              \
    } while (0)

static gui_key press(uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    return key;
}

enum
{
    K_ESC = 1,
    K_BACKSPACE = 14,
    K_TAB = 15,
    K_ENTER = 28,
    K_CTRL = 29,
    K_A = 30,
    K_LEFT = 105,
    K_RIGHT = 106,
    K_UP = 103,
    K_DOWN = 108,
    K_U = 22
};

/* ---- the client of sessiond ------------------------------------------------------- */

static struct sc_reply parsed(const char* line)
{
    struct sc_reply reply;
    sc_parse(line, &reply);
    return reply;
}

static void test_client(void)
{
    char line[SC_LINE], small[40];
    CHECK(sc_encode(SC_STATE, NULL, 0, NULL, 0, line, sizeof(line)) == 14 && !strcmp(line, "OKSESS1 STATE\n"));
    CHECK(
        sc_encode(SC_AUTHENTICATE, "ann", 0, "Pw\xff", 3, line, sizeof(line))
        && !strcmp(line, "OKSESS1 AUTHENTICATE user=ann secret=5077ff\n")
    );
    CHECK(
        sc_encode(SC_UNLOCK, NULL, 7, "a", 1, line, sizeof(line)) && !strcmp(line, "OKSESS1 UNLOCK id=7 secret=61\n")
    );
    CHECK(sc_encode(SC_LOGOUT, NULL, 3, NULL, 0, line, sizeof(line)) && !strcmp(line, "OKSESS1 LOGOUT id=3\n"));
    CHECK(
        sc_encode(SC_FAULT, "files", 11, NULL, 0, line, sizeof(line))
        && !strcmp(line, "OKSESS1 FAULT app=files signal=11\n")
    );
    CHECK(!sc_encode(SC_FAULT, "editor path=private", 11, NULL, 0, line, sizeof(line)));
    /* The longest valid request fits; nothing is cut. */
    char longest[GUI_SECRET_MAX];
    memset(longest, 'x', sizeof(longest));
    CHECK(
        sc_encode(SC_ENROLL_LOGIN, "abcdefghijabcdefghijabcdefghija", 0, longest, sizeof(longest), line, sizeof(line))
        > 300
    );
    CHECK(!strncmp(line, "OKSESS1 ENROLL_LOGIN ", 21));
    CHECK(
        sc_encode(SC_ENROLL_LOGIN, "ann", 0, "a", 1, line, sizeof(line))
        && !strcmp(
            line,
            gui_names_locale() == GUI_LOCALE_ZH ? "OKSESS1 ENROLL_LOGIN user=ann secret=61 locale=zh\n"
                                                : "OKSESS1 ENROLL_LOGIN user=ann secret=61 locale=en\n"
        )
    );
    CHECK(!sc_encode(SC_ENROLL_LOGIN, "ann", 0, longest, sizeof(longest), small, sizeof(small)));
    CHECK(
        sc_encode(SC_APPEARANCE, "112", 7, NULL, 0, line, sizeof(line))
        && !strcmp(line, "OKSESS1 APPEARANCE id=7 look=112\n")
    );
    CHECK(!sc_encode(SC_APPEARANCE, "000", 0, NULL, 0, line, sizeof(line)));
    CHECK(!sc_encode(SC_APPEARANCE, "001", 1, NULL, 0, line, 16));
    CHECK(!sc_encode(SC_APPEARANCE, "001 extra", 1, NULL, 0, line, sizeof(line)));
    CHECK(!sc_encode(SC_LOCK, NULL, 0, NULL, 0, line, sizeof(line)));
    CHECK(!sc_encode(SC_AUTHENTICATE, "ann", 0, "", 0, line, sizeof(line)));
    CHECK(!sc_encode(SC_AUTHENTICATE, "ann secret=00", 0, "a", 1, line, sizeof(line)));
    CHECK(
        sc_name_valid("_a-9") && sc_name_valid("_abcdefghijabcdefghijabcdefghij") && !sc_name_valid("")
        && !sc_name_valid("9a") && !sc_name_valid("Ann") && !sc_name_valid("a b")
        && !sc_name_valid("abcdefghijabcdefghijabcdefghijab")
    );

    struct sc_reply reply = parsed("OKSESS1 STATE accounts=unconfigured greeter=1 active=0");
    CHECK(reply.kind == SC_STATE_LINE && reply.unconfigured && !reply.active);
    reply = parsed("OKSESS1 STATE accounts=ready greeter=1 active=12");
    CHECK(reply.kind == SC_STATE_LINE && !reply.unconfigured && reply.active == 12);
    CHECK(parsed("OKSESS1 STATE accounts=maybe active=1").kind == SC_BAD);
    reply = parsed("USER uid=1000 name=ann");
    CHECK(reply.kind == SC_USER && reply.uid == 1000 && !strcmp(reply.text, "ann"));
    CHECK(parsed("USER uid=01 name=ann").kind == SC_BAD && parsed("USER uid=1 name=A/B").kind == SC_BAD);
    CHECK(parsed("END").kind == SC_END && parsed("OKSESS1 OK").kind == SC_OK);
    reply = parsed("OKSESS1 ERROR code=denied");
    CHECK(reply.kind == SC_ERROR && !strcmp(reply.text, "denied"));
    CHECK(parsed("OKSESS1 CREATED id=4").id == 4 && parsed("OKSESS1 CREATED id=0").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED id=4294967296").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED id=4294967295").kind == SC_CREATED);
    CHECK(parsed("OKSESS1 CREATED id=4 id=5").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED id=4 other=5").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED other=5 id=4").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED id=4 ").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED id=04").kind == SC_BAD);
    CHECK(parsed("OKSESS1 CREATED").kind == SC_BAD);
    const char hidden[] = "OKSESS1 CREATED id=4\0 id=5\n";
    struct sc_call call = {.fd = -1, .request = SC_ENROLL_LOGIN, .used = sizeof(hidden) - 1};
    memcpy(call.line, hidden, call.used);
    CHECK(sc_read(&call, &reply) && reply.kind == SC_BAD && sc_final(&call, &reply));
    CHECK(!parsed("EVENT locked id=9 extra=x look=111").look[0]);
    CHECK(!parsed("EVENT locked id=9 look=113").look[0]);
    CHECK(!parsed("EVENT unlocked id=9 look=111").look[0]);
    reply = parsed("EVENT locked id=9");
    CHECK(reply.kind == SC_EVENT && reply.id == 9 && !strcmp(reply.text, "locked"));
    CHECK(parsed("EVENT shutdown").kind == SC_EVENT && parsed("EVENT locked").kind == SC_BAD);
    CHECK(parsed("").kind == SC_BAD && parsed("HTTP/1.1 200 OK").kind == SC_BAD);
}

/* ---- toolkit parts ------------------------------------------------------------------ */

static void test_secret(void)
{
    gui_secret secret = {0}, other = {0};
    gui_key a = press(K_A, 0), shift_a = press(K_A, GUI_MOD_SHIFT), back = press(K_BACKSPACE, 0);
    CHECK(gui_secret_key(&secret, &a) && gui_secret_key(&secret, &shift_a) && secret.length == 2);
    CHECK(!memcmp(secret.bytes, "aA", 2));
    CHECK(gui_secret_key(&secret, &back) && secret.length == 1 && secret.bytes[1] == 0);
    CHECK(!gui_secret_equal(&secret, &other));
    gui_secret_key(&other, &a);
    CHECK(gui_secret_equal(&secret, &other));
    for (int index = 0; index < 200; ++index)
    {
        gui_secret_key(&secret, &a);
    }
    CHECK(secret.length == GUI_SECRET_MAX && secret.overflow == 73);
    CHECK(!gui_secret_equal(&secret, &secret));
    CHECK(gui_secret_key(&secret, &back) && secret.overflow == 72 && secret.length == GUI_SECRET_MAX);
    gui_key ctrl_u = press(K_U, GUI_MOD_CTRL);
    CHECK(gui_secret_key(&secret, &ctrl_u) && secret.length == 0 && !secret.overflow);
    int left = 0;
    for (size_t index = 0; index < sizeof(secret.bytes); ++index)
    {
        left |= secret.bytes[index];
    }
    CHECK(left == 0);
}

static void test_repeat(void)
{
    gui_repeat repeat = {0};
    gui_key a = press(K_A, 0), enter = press(K_ENTER, 0), ctrl_a = press(K_A, GUI_MOD_CTRL), out;
    gui_repeat_key(&repeat, &a, 0);
    CHECK(gui_repeat_timeout(&repeat, 0) == -1); /* no repeat_info yet */
    gui_repeat_configure(&repeat, 25, 400);
    gui_repeat_key(&repeat, &a, 1000);
    CHECK(gui_repeat_timeout(&repeat, 1000) == 400 && !gui_repeat_fire(&repeat, 0, 1399, &out));
    CHECK(gui_repeat_fire(&repeat, GUI_MOD_SHIFT, 1400, &out) && out.pressed == 2 && !strcmp(out.utf8, "A"));
    CHECK(gui_repeat_timeout(&repeat, 1400) == 40);
    /* A client that was away for a second sends one repetition, not 25. */
    CHECK(gui_repeat_fire(&repeat, 0, 2400, &out) && !gui_repeat_fire(&repeat, 0, 2401, &out));
    CHECK(!gui_repeat_fire(&repeat, GUI_MOD_CTRL, 2440, &out) && !repeat.held);
    gui_repeat_key(&repeat, &a, 2450);
    CHECK(!gui_repeat_fire(&repeat, GUI_MOD_ALT, 2850, &out) && !repeat.held);
    gui_repeat_key(&repeat, &a, 2900);
    a.pressed = 0;
    gui_repeat_key(&repeat, &a, 2950);
    CHECK(gui_repeat_timeout(&repeat, 2950) == -1);
    gui_repeat_key(&repeat, &enter, 3000);
    CHECK(gui_repeat_timeout(&repeat, 3000) == -1);
    gui_ui ui = {.menu_open = 1, .text_field = 1};
    gui_key back = press(14, 0);
    gui_repeat_input(&repeat, &ui, &back, 3000);
    CHECK(repeat.held);
    ui.menu_open = -1;
    gui_repeat_sync(&repeat, &ui);
    CHECK(!gui_repeat_fire(&repeat, 0, 3400, &out));
    gui_repeat_input(&repeat, &ui, &back, 3500);
    ++ui.text_field;
    gui_repeat_sync(&repeat, &ui);
    CHECK(!gui_repeat_fire(&repeat, 0, 3900, &out));
    gui_repeat_key(&repeat, &ctrl_a, 3000);
    CHECK(gui_repeat_timeout(&repeat, 3000) == -1);
}

static void test_settings(const char* scratch)
{
    char path[512], value[32], *text = NULL;
    size_t length;
    gui_name_style style;
    gui_locale locale;
    int locale_set;
    /* A nested path that does not exist: the directories are made. */
    snprintf(path, sizeof(path), "%s/home/.config/okgui/settings.conf", scratch);
    unlink(path);
    setenv("OKGUI_SETTINGS", path, 1);
    CHECK(!gui_settings_get("wallpaper", value, sizeof(value)) && !gui_settings_own("wallpaper"));
    const char *key = "wallpaper", *paper = "paper";
    CHECK(
        gui_settings_set(&key, &paper, 1) == 0 && gui_settings_get("wallpaper", value, sizeof(value))
        && !strcmp(value, "paper")
    );
    CHECK(gui_settings_own("wallpaper") && !gui_settings_own("locale"));
    CHECK(gui_settings_save(GUI_NAMES_FUN, 1, GUI_LOCALE_ZH) == 0 && gui_settings_own("locale"));
    CHECK(
        gui_settings_read(&style, &locale, &locale_set) == 0 && style == GUI_NAMES_FUN && locale_set
        && locale == GUI_LOCALE_ZH
    );
    CHECK(gui_settings_get("wallpaper", value, sizeof(value)) && !strcmp(value, "paper"));
    /* Unknown keys and comments stay; a set key is not doubled. */
    CHECK(gui_durable_write(path, "# mine\nfuture = 1\nnames = fun\nwallpaper=plain", 45) == 0);
    CHECK(gui_settings_save(GUI_NAMES_PLAIN, 0, GUI_LOCALE_EN) == 0);
    CHECK(
        gui_read_file(path, 4096, &text, &length) == 0
        && !strcmp(text, "# mine\nfuture = 1\nwallpaper=plain\nnames = plain\n")
    );
    free(text);
    char link_path[544];
    snprintf(link_path, sizeof(link_path), "%s.link", path);
    CHECK(!symlink("settings.conf", link_path));
    setenv("OKGUI_SETTINGS", link_path, 1);
    CHECK(!gui_settings_get("wallpaper", value, sizeof(value)));
    CHECK(gui_settings_set(&key, &paper, 1) != 0);
    CHECK(!unlink(link_path));
    unsetenv("OKGUI_SETTINGS");
}

static void test_entries(const char* directory)
{
    static const char good[] = "# c\nID=x\nEXEC=/bin/x -a b\nNAME_KEY=files\nORDER=5\n";
    dk_entry entry, all[DK_MAX_ENTRIES];
    char buffer[256], *argv[8];
    CHECK(
        dk_entry_parse("x", good, &entry) == 0 && entry.order == 5 && !strcmp(entry.icon, "files")
        && !strcmp(entry.app_id, "org.obfuscationos.files")
    );
    CHECK(dk_entry_argv(&entry, buffer, sizeof(buffer), argv, 8) == 3 && !strcmp(argv[2], "b") && !argv[3]);
    CHECK(dk_entry_argv(&entry, buffer, sizeof(buffer), argv, 3) == -1);
    CHECK(dk_entry_parse("y", good, &entry) == -1);
    static const char* const bad[] = {
        "ID=x\nEXEC=/bin/x\nNAME_KEY=files\n",             /* no ORDER */
        "ID=x\nEXEC=bin/x\nNAME_KEY=files\nORDER=1\n",     /* a relative path */
        "ID=x\nEXEC=/bin/x  a\nNAME_KEY=files\nORDER=1\n", /* two spaces */
        "ID=x\nEXEC=/bin/x\nNAME_KEY=files\nORDER=1000\n",
        "ID=x\nID=x\nEXEC=/bin/x\nNAME_KEY=files\nORDER=1\n",      /* twice */
        "ID=x\nEXEC=/bin/x\nNAME_KEY=files\nORDER=1\nSHELL=yes\n", /* unknown */
        "ID=x\nEXEC=/bin/x\nNAME_KEY=files\nORDER=1\nnonsense\n",
        "",
        "[Desktop Entry]\nName=X\n",
    };
    for (size_t index = 0; index < sizeof(bad) / sizeof(bad[0]); ++index)
    {
        CHECK(dk_entry_parse("x", bad[index], &entry) == -1);
    }
    int skipped, count = dk_entries_load(directory, all, DK_MAX_ENTRIES, &skipped, NULL);
    CHECK(count >= 7 && skipped == 0 && !strcmp(all[0].id, "terminal"));
    int screenshot = 0, calculators = 0, clocks = 0, viewers = 0, packages = 0;
    for (int index = 0; index < count; ++index)
    {
        screenshot += !strcmp(all[index].id, "screenshot") && !strcmp(all[index].exec, "/bin/wlshot");
        packages += !strcmp(all[index].id, "pkg") && !strcmp(all[index].exec, "/bin/wlpkg")
                    && !strcmp(all[index].name_key, "pkg") && !strcmp(all[index].icon, "pkg");
        clocks += !strcmp(all[index].id, "clock") && !strcmp(all[index].exec, "/bin/wlclock");
        calculators += !strcmp(all[index].id, "calc") && !strcmp(all[index].exec, "/bin/wlcalc");
        viewers += !strcmp(all[index].id, "viewer") && !strncmp(all[index].exec, "/bin/wlviewer ", 14);
        CHECK(gui_icon_find(all[index].icon) >= 0);
        CHECK(gui_name_kind_of(all[index].name_key) == GUI_NAME_APP);
        CHECK(!index || all[index].order >= all[index - 1].order);
    }
    CHECK(screenshot == 1);
    CHECK(calculators == 1);
    CHECK(clocks == 1);
    CHECK(viewers == 1);
    CHECK(packages == 1);
}

static void test_network(void)
{
    dk_net net;
    dk_net_parse("interface eth0\nmethod dhcp\naddress 10.0.2.15/24\ngateway 10.0.2.2\n", &net);
    CHECK(net.state == DK_NET_UP && !strcmp(net.address, "10.0.2.15/24") && !strcmp(net.gateway, "10.0.2.2"));
    dk_net_parse("interface eth0\n", &net);
    CHECK(net.state == DK_NET_WAIT);
    dk_net_parse("method none\naddress 0.0.0.0/0\napplied no\n", &net);
    CHECK(net.state == DK_NET_WAIT && !*net.address);
    dk_net_parse("address6 2001:db8::1/64\ngateway6 fe80::1\n", &net);
    CHECK(net.state == DK_NET_UP && !strcmp(net.address6, "2001:db8::1/64") && !strcmp(net.gateway6, "fe80::1"));
    dk_net_parse("link down\naddress6 2001:db8::1/64\n", &net);
    CHECK(net.state == DK_NET_OFF);
    dk_net_parse("link unplugged\naddress 10.0.2.15/24\n", &net);
    CHECK(net.state == DK_NET_OFF);
    dk_net_parse(NULL, &net);
    CHECK(net.state == DK_NET_OFF);
}

/* ---- the greeter -------------------------------------------------------------------------- */

static void reply(gr_app* app, const char* line)
{
    struct sc_reply r = parsed(line);
    gr_reply(app, &r);
}

static int asks(gr_app* app, enum sc_request request, gr_call* call)
{
    return gr_take(app, call) && call->request == request;
}

static void type(gr_app* app, const char* text)
{
    /* a..z only: the evdev codes of the letters. */
    static const unsigned char codes[] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                          49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
    for (; *text; ++text)
    {
        gui_key key = press(codes[*text - 'a'], 0);
        gr_key(app, &key);
    }
}

static void tap(gr_app* app, uint32_t code)
{
    gui_key key = press(code, 0);
    gr_key(app, &key);
}

static int wiped(const gr_app* app)
{
    int left = 0;
    for (size_t index = 0; index < GUI_SECRET_MAX; ++index)
    {
        left |= app->secret.bytes[index] | app->again.bytes[index];
    }
    return !left && !app->secret.length && !app->again.length;
}

static void test_lock_appearance(const gui_font_data* fonts)
{
    static gr_app app;
    gui_names_configure(GUI_NAMES_FUN, GUI_LOCALE_ZH);
    CHECK(!gr_init(&app, fonts, 800, 600, GUI_WALLPAPER_PLAIN));
    for (int locale = 0; locale <= 1; ++locale)
    {
        for (int style = 0; style <= 1; ++style)
        {
            for (int wallpaper = 0; wallpaper < GUI_WALLPAPERS; ++wallpaper)
            {
                char look[] = {'0' + locale, '0' + style, '0' + wallpaper, 0};
                gr_begin(&app, 1, 7, "ann", look);
                CHECK(
                    app.mode == GR_LOCK && (int)gui_names_locale() == locale && (int)gui_names_style() == style
                    && app.wallpaper == wallpaper
                );
            }
        }
    }
    const char* invalid[] = {NULL, "", "00", "200", "020", "003", "0000", "00/", "/home/ann"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
    {
        gr_begin(&app, 1, 7, "ann", "000");
        gr_begin(&app, 1, 7, "ann", invalid[i]);
        CHECK(
            app.mode == GR_LOCK && gui_names_locale() == GUI_LOCALE_ZH && gui_names_style() == GUI_NAMES_FUN
            && app.wallpaper == GUI_WALLPAPER_PLAIN
        );
    }
    gr_begin(&app, 1, 7, "ann", "000");
    struct sc_reply event = parsed("EVENT locked id=8 look=000 extra=x");
    CHECK(gr_event(&app, &event) && app.mode == GR_LOCK && app.session == 8 && !app.lock_user[0]);
    CHECK(
        gui_names_locale() == GUI_LOCALE_ZH && gui_names_style() == GUI_NAMES_FUN
        && app.wallpaper == GUI_WALLPAPER_PLAIN
    );
    gr_begin(&app, 1, 8, "bob", "000");
    gr_begin(&app, 0, 0, NULL, "000");
    CHECK(
        gui_names_locale() == GUI_LOCALE_ZH && gui_names_style() == GUI_NAMES_FUN
        && app.wallpaper == GUI_WALLPAPER_PLAIN
    );
    gr_free(&app);
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
}

static void test_greeter_focus(const gui_font_data* fonts)
{
    static gr_app app;
    gr_call call;
    CHECK(!gr_init(&app, fonts, 1024, 768, 0));
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "END");
    tap(&app, K_ENTER);
    type(&app, "a");
    CHECK(!gr_resize(&app, 640, 480));
    type(&app, "b");
    CHECK(!app.name[0] && app.secret.length == 2 && gui_focused(&app.ui) == app.secret_field);
    tap(&app, K_ENTER);
    CHECK(!gr_resize(&app, 1024, 768));
    type(&app, "a");
    CHECK(app.again.length == 1 && app.secret.length == 2);
    for (int i = 0; i < 2; ++i)
    {
        gui_widget* language = &app.ui.widgets[app.ui.count - 1];
        int x = language->x + 4, y = language->y + 4;
        gr_pointer_button(&app, x, y, 0x110, 1);
        gr_pointer_button(&app, x, y, 0x110, 0);
        CHECK(gui_focused(&app.ui) == app.again_field);
    }
    type(&app, "b");
    gui_key held = press(48, 0);
    held.pressed = 2;
    int x = app.name_entry->x + 4, y = app.name_entry->y + 4;
    gr_pointer_button(&app, x, y, 0x110, 1);
    gr_pointer_button(&app, x, y, 0x110, 0);
    gr_key(&app, &held);
    CHECK(!app.name[0] && gui_secret_equal(&app.secret, &app.again));
    type(&app, "ann");
    tap(&app, K_ENTER);
    tap(&app, K_ENTER);
    CHECK(!gr_resize(&app, 800, 600) && gui_focused(&app.ui) == app.again_field);
    gr_free(&app);
}

#ifndef OK_GUI_NATIVE
int test_window_leave(gui_ui* ui);
int test_layer_leave(gui_ui* ui);

static void clicked(gui_widget* widget, int index, void* user)
{
    (void)widget;
    (void)index;
    ++*(int*)user;
}

/* A pointer that leaves takes its press with it. */
static void test_leave(void)
{
    gui_ui test;
    gui_ui_init(&test, NULL);
    int clicks = 0;
    gui_widget* button = gui_button(&test, 0, 0, 80, 30, "Done", clicked, &clicks);
    CHECK(button && gui_ui_pointer_button(&test, 10, 10, 0x110, 1) && button->pressed);
    test.dirty = 0;
    CHECK(test_window_leave(&test) && !button->pressed && test.dirty && !clicks);
    CHECK(gui_ui_pointer_button(&test, 10, 10, 0x110, 1) && button->pressed);
    test.drag = 0;
    test.dirty = 0;
    CHECK(test_layer_leave(&test) && !button->pressed && test.drag < 0 && test.dirty && !clicks);
    gui_ui_free(&test);
}
#endif

static void test_greeter(const gui_font_data* fonts)
{
    static gr_app app;
    gr_call call;
    CHECK(gr_init(&app, fonts, 1024, 768, 0) == 0);
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(app.mode == GR_STARTING && asks(&app, SC_USERS, &call) && !call.secret && !gr_take(&app, &call));
#ifndef OK_GUI_NATIVE
    test_leave();
#endif
    /* No sessiond yet: said, and asked again with the clock. */
    gr_sent(&app, ECONNREFUSED);
    CHECK(app.message == GR_NO_SERVICE);
    tap(&app, K_ESC);
    struct tm now = {.tm_hour = 21, .tm_min = 30, .tm_mday = 18, .tm_mon = 11, .tm_wday = 5};
    gr_tick(&app, &now, 0);
    CHECK(asks(&app, SC_USERS, &call));
    gr_sent(&app, 0);
    /* Answers slower than the clock's tick: the question is not asked over itself. */
    gr_tick(&app, &now, 0);
    CHECK(!gr_take(&app, &call));
    reply(&app, "OKSESS1 ERROR code=state");
    CHECK(app.mode == GR_STARTING && app.message == GR_NO_SERVICE);
    gr_tick(&app, &now, 0);
    app.ui.dirty = 0;
    CHECK(asks(&app, SC_USERS, &call) && app.message == GR_NOTHING && app.ui.dirty);
    gr_sent(&app, 0);

    reply(&app, "USER uid=0 name=ann");
    gr_reply(&app, &(struct sc_reply){.kind = SC_CLOSED});
    CHECK(app.mode == GR_STARTING && app.message == GR_NO_SERVICE);
    gr_tick(&app, &now, 0);
    CHECK(asks(&app, SC_USERS, &call));
    gr_tick(&app, &now, 0);
    CHECK(!gr_take(&app, &call));
    reply(&app, "OKSESS1 ERROR code=lock-timeout");
    CHECK(app.mode == GR_STARTING && app.message == GR_NO_SERVICE);
    gr_tick(&app, &now, 0);
    CHECK(asks(&app, SC_USERS, &call));

    /* A missed registration is repaired by an idle refresh. */
    reply(&app, "END");
    for (int i = 0; i < 10; ++i)
    {
        gr_tick(&app, &now, 0);
    }
    CHECK(asks(&app, SC_USERS, &call));
    gr_tick(&app, &now, 0);
    CHECK(!gr_take(&app, &call));
    reply(&app, "USER uid=0 name=ada");
    CHECK(app.mode == GR_ENROLL);
    reply(&app, "END");
    CHECK(app.mode == GR_LOGIN);

    /* The first account. */
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "END");
    CHECK(app.mode == GR_ENROLL && gui_focused(&app.ui) == app.name_entry);
    gui_text_state entry = {0};
    gui_text_edit name = {.commit = "ann", .commit_length = 3, .preedit = ""};
    CHECK(gr_text_state(&app, &entry));
    tap(&app, K_ENTER);
    unsigned generation = app.ui.text_field;
    CHECK(!gr_resize(&app, 640, 480) && app.ui.text_field != generation);
    CHECK(gui_focused(&app.ui) == app.secret_field);
    type(&app, "a");
    CHECK(!app.name[0] && app.secret.length == 1);
    tap(&app, K_ESC);
    CHECK(!gr_text_state(&app, &entry));
    gr_text_edit(&app, &name);
    CHECK(wiped(&app) && !app.name[0]);
    tap(&app, K_ENTER);
    CHECK(!gr_resize(&app, 1024, 768));
    CHECK(gui_focused(&app.ui) == app.again_field && !gr_text_state(&app, &entry));
    gr_text_edit(&app, &name);
    CHECK(wiped(&app) && !app.name[0]);
    tap(&app, K_ENTER);
    CHECK(app.message == GR_BAD_NAME && !gr_take(&app, &call) && gui_focused(&app.ui) == app.name_entry);
    gr_text_edit(&app, &name);
    CHECK(!strcmp(app.name, "ann") && gr_text_state(&app, &entry) && entry.length == 3);
    tap(&app, K_ENTER);
    for (int field = 0; field < 2; ++field)
    {
        for (unsigned i = 0; i < GUI_SECRET_MAX; ++i)
        {
            type(&app, "a");
        }
        type(&app, field ? "b" : "a");
        CHECK(app.message == GR_TOO_LONG);
        tap(&app, K_ENTER);
    }
    CHECK(app.message == GR_TOO_LONG && !gr_take(&app, &call));
    CHECK(gui_focused(&app.ui) == app.secret_field);
    tap(&app, K_BACKSPACE);
    CHECK(app.message == GR_TOO_LONG && !app.secret.overflow);
    tap(&app, K_ENTER);
    tap(&app, K_ENTER);
    CHECK(gui_focused(&app.ui) == app.again_field && !gr_take(&app, &call));
    tap(&app, K_BACKSPACE);
    CHECK(app.message == GR_NOTHING && gui_secret_equal(&app.secret, &app.again));
    tap(&app, K_ESC);
    gui_focus(&app.ui, app.secret_field);
    type(&app, "secret");
    tap(&app, K_ENTER);
    type(&app, "secres");
    CHECK(gr_filled(&app));
    tap(&app, K_ENTER);
    CHECK(app.message == GR_MISMATCH && app.again.length == 0 && app.secret.length == 6 && !gr_take(&app, &call));
    type(&app, "secret");
    CHECK(app.message == GR_NOTHING);
    tap(&app, K_ENTER);
    CHECK(app.busy && asks(&app, SC_ENROLL_LOGIN, &call) && !strcmp(call.user, "ann") && call.secret->length == 6);
    gr_sent(&app, 0);
    struct sc_reply created = parsed("EVENT created id=3");
    CHECK(!gr_event(&app, &created) && app.busy && !gr_take(&app, &call));
    /* The service refuses the name: both passwords go, the name stays. */
    reply(&app, "OKSESS1 ERROR code=name");
    CHECK(
        app.mode == GR_ENROLL && app.message == GR_NAME_TAKEN && !app.busy && wiped(&app) && !app.again.length
        && !strcmp(app.name, "ann") && gui_focused(&app.ui) == app.name_entry
    );
    tap(&app, K_ENTER);
    type(&app, "secret");
    tap(&app, K_ENTER);
    type(&app, "secret");
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_ENROLL_LOGIN, &call));
    gr_sent(&app, 0);
    CHECK(wiped(&app) && !app.again.length && !gr_take(&app, &call));
    /* Keys and clicks do nothing while the check runs; the seconds count. */
    type(&app, "x");
    CHECK(wiped(&app) && gr_tick(&app, &now, 5) == 1 && app.elapsed == 5);
    reply(&app, "OKSESS1 CREATED id=5");
    CHECK(app.mode == GR_OPENING && app.session == 5 && !strcmp(app.lock_user, "ann") && !gr_take(&app, &call));

    /* Console registration invalidates an idle enrollment form. */
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "END");
    type(&app, "pw");
    tap(&app, K_ENTER);
    type(&app, "pw");
    CHECK(gr_filled(&app) && app.again.length);
    CHECK(!gr_event(&app, &created) && app.mode == GR_ENROLL && gr_filled(&app) && !gr_take(&app, &call));
    tap(&app, K_ESC);
    gr_tick(&app, &now, 0);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "USER uid=0 name=ada");
    reply(&app, "END");
    CHECK(app.mode == GR_LOGIN && !strcmp(app.users[0], "ada"));

    /* Enrollment may have committed before the connection broke. */
    const enum sc_kind interrupted[] = {SC_CLOSED, SC_BAD, SC_OK};

    for (size_t i = 0; i < sizeof(interrupted) / sizeof(interrupted[0]); ++i)
    {
        gr_begin(&app, 0, 0, NULL, NULL);
        CHECK(asks(&app, SC_USERS, &call));
        reply(&app, "END");
        type(&app, "pw");
        tap(&app, K_ENTER);
        type(&app, "pw");
        tap(&app, K_ENTER);
        CHECK(asks(&app, SC_ENROLL_LOGIN, &call));
        gr_sent(&app, 0);
        gr_reply(&app, &(struct sc_reply){.kind = interrupted[i]});
        CHECK(app.mode == GR_STARTING && !app.busy && wiped(&app) && !app.again.length);
        CHECK(asks(&app, SC_USERS, &call));
        reply(&app, "USER uid=0 name=ann");
        reply(&app, "END");
        CHECK(app.mode == GR_LOGIN && app.message == GR_ACCOUNT_EXISTS);
    }

    const char* errors[] = {"failed", "busy", "display"};
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i)
    {
        gr_begin(&app, 0, 0, NULL, NULL);
        CHECK(asks(&app, SC_USERS, &call));
        reply(&app, "END");
        type(&app, "pw");
        tap(&app, K_ENTER);
        type(&app, "pw");
        tap(&app, K_ENTER);
        CHECK(asks(&app, SC_ENROLL_LOGIN, &call));
        gr_sent(&app, 0);
        struct sc_reply error = {.kind = SC_ERROR};
        strcpy(error.text, errors[i]);
        gr_reply(&app, &error);
        CHECK(asks(&app, SC_USERS, &call));
        gr_sent(&app, ECONNREFUSED);
        gr_tick(&app, &now, 0);
        CHECK(asks(&app, SC_USERS, &call));
        reply(&app, "END");
        CHECK(app.mode == GR_ENROLL && wiped(&app) && !app.again.length);
        CHECK(app.message == (i == 1 ? GR_BUSY : GR_REFUSED));
        /* The interrupted worker may commit after this empty snapshot. */
        for (int tick = 0; tick < 10; ++tick)
        {
            gr_tick(&app, &now, 0);
        }
        CHECK(asks(&app, SC_USERS, &call));
        reply(&app, "USER uid=0 name=ann");
        reply(&app, "END");
        CHECK(app.mode == GR_LOGIN && app.message == GR_ACCOUNT_EXISTS);
    }

    /* The console can also win while the graphical request is in flight. */
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "END");
    CHECK(gui_focused(&app.ui) == app.secret_field); /* the name typed before is still there */
    type(&app, "pw");
    tap(&app, K_ENTER);
    type(&app, "pw");
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_ENROLL_LOGIN, &call));
    gr_sent(&app, 0);
    reply(&app, "OKSESS1 ERROR code=configured");
    CHECK(app.mode == GR_STARTING && wiped(&app) && asks(&app, SC_USERS, &call));

    reply(&app, "USER uid=0 name=ada");
    reply(&app, "END");
    CHECK(app.mode == GR_LOGIN && app.message == GR_ACCOUNT_EXISTS);

    /* The accounts arrive while the screen asks whether to switch off: the
     * question stays, and the answer to it is not given to another form. */
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    app.confirm = SC_SHUTDOWN;
    app.ui.dirty = 0;
    reply(&app, "USER uid=0 name=ann");
    reply(&app, "END");
    CHECK(app.mode == GR_STARTING && app.confirm == SC_SHUTDOWN && !app.loading);
    CHECK(app.user_count == 1 && !strcmp(app.users[0], "ada")); /* as before the question */
    gr_tick(&app, &now, 0);
    CHECK(app.confirm == SC_SHUTDOWN && !gr_take(&app, &call));
    app.confirm = 0;
    gr_tick(&app, &now, 0);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "USER uid=0 name=ann");
    reply(&app, "END");
    CHECK(app.mode == GR_LOGIN && app.user_count == 1);

    /* Login with several users, a wrong and then a good password. */
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "USER uid=0 name=ann");
    CHECK(app.mode == GR_STARTING && !gr_take(&app, &call));
    reply(&app, "USER uid=1001 name=bob");
    reply(&app, "END");
    CHECK(app.mode == GR_LOGIN && app.user_count == 2 && app.user_list && gui_focused(&app.ui) == app.secret_field);
    CHECK(app.user == 1); /* not the administrator, who was the only one before */
    type(&app, "x");
    gui_focus(&app.ui, app.user_list);
    tap(&app, K_UP);
    CHECK(app.user == 0 && wiped(&app));
    gui_focus(&app.ui, app.secret_field);
    tap(&app, K_ENTER);
    CHECK(app.message == GR_EMPTY && !gr_take(&app, &call));
    for (unsigned i = 0; i <= GUI_SECRET_MAX; ++i)
    {
        type(&app, "a");
    }
    tap(&app, K_ENTER);
    CHECK(app.message == GR_TOO_LONG && !gr_take(&app, &call));
    tap(&app, K_ESC);
    type(&app, "wrong");
    gui_focus(&app.ui, app.user_list);
    tap(&app, K_DOWN);
    CHECK(app.user == 1 && wiped(&app)); /* another user, another password */
    CHECK(!gr_event(&app, &created) && asks(&app, SC_USERS, &call));
    reply(&app, "USER uid=0 name=ann");
    reply(&app, "USER uid=1000 name=alice");
    CHECK(!strcmp(app.users[app.user], "bob"));
    reply(&app, "USER uid=1001 name=bob");
    reply(&app, "END");
    CHECK(app.user == 2 && !strcmp(app.users[app.user], "bob"));

    struct sc_reply watch = parsed("OKSESS1 OK");
    gr_event(&app, &watch);
    gr_event(&app, &watch);
    CHECK(asks(&app, SC_USERS, &call));
    type(&app, "x");
    reply(&app, "USER uid=0 name=ada");
    reply(&app, "END");
    CHECK(app.secret.length == 1 && app.user_count == 3 && !strcmp(app.users[app.user], "bob"));
    tap(&app, K_ESC);
    gr_tick(&app, &now, 0);
    CHECK(asks(&app, SC_USERS, &call));
    reply(&app, "USER uid=0 name=ann");
    reply(&app, "USER uid=1001 name=bob");
    reply(&app, "END");
    CHECK(app.user == 1 && app.user_count == 2);
    gui_focus(&app.ui, app.user_list);
    tap(&app, K_ENTER);
    type(&app, "right");
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_AUTHENTICATE, &call) && !strcmp(call.user, "bob"));
    gr_sent(&app, 0);
    reply(&app, "OKSESS1 ERROR code=denied");
    CHECK(app.mode == GR_LOGIN && app.message == GR_DENIED && !app.busy && wiped(&app));
    type(&app, "right");
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_AUTHENTICATE, &call));
    gr_sent(&app, 0);
    struct sc_reply event = parsed("EVENT created id=4"); /* it may overtake the reply */
    CHECK(!gr_event(&app, &event) && app.busy);
    reply(&app, "OKSESS1 CREATED id=4");
    CHECK(app.mode == GR_OPENING && app.session == 4 && wiped(&app));

    /* The running greeter becomes the lock screen of that session. */
    event = parsed("OKSESS1 EVENT locked id=4 look=111");
    CHECK(gr_event(&app, &event));
    CHECK(app.mode == GR_LOCK && !strcmp(app.lock_user, "bob"));
    CHECK(
        gui_names_locale() == GUI_LOCALE_ZH && gui_names_style() == GUI_NAMES_FUN
        && app.wallpaper == GUI_WALLPAPER_PAPER
    );
    type(&app, "right");
    tap(&app, K_TAB);
    tap(&app, K_ESC);
    CHECK(wiped(&app) && gui_focused(&app.ui) == app.secret_field);
    type(&app, "right");
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_UNLOCK, &call) && call.id == 4 && !call.user && call.secret->length == 5);
    gr_sent(&app, 0);
    reply(&app, "OKSESS1 OK");
    CHECK(app.mode == GR_OPENING && wiped(&app));
    event = parsed("EVENT ended id=4");
    CHECK(gr_event(&app, &event));
    CHECK(app.mode == GR_STARTING && asks(&app, SC_USERS, &call));

    CHECK(
        gui_names_locale() == app.system_locale && gui_names_style() == app.system_style
        && app.wallpaper == app.system_wallpaper
    );

    /* A greeter started as a lock screen; the service going away is not an unlock. */
    gr_begin(&app, 1, 7, "ann", NULL);
    CHECK(app.mode == GR_LOCK && app.session == 7 && !strcmp(app.lock_user, "ann") && !gr_take(&app, &call));
    type(&app, "pw");
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_UNLOCK, &call));
    struct sc_reply closed = {.kind = SC_CLOSED};
    gr_reply(&app, &closed);
    CHECK(app.mode == GR_LOCK && app.message == GR_NO_SERVICE && wiped(&app));

    /* A lock screen cannot end the session behind it, so it offers no power. */
    for (int index = 0; index < app.ui.count; ++index)
    {
        CHECK(
            app.ui.widgets[index].icon != gui_icon_find("shutdown") + 1
            && app.ui.widgets[index].icon != gui_icon_find("restart") + 1
        );
    }

    /* Shutdown asks first; Enter alone cancels, and typed passwords go. */
    gr_begin(&app, 0, 0, NULL, NULL);
    CHECK(asks(&app, SC_USERS, &call));
    gr_sent(&app, 0);
    reply(&app, "USER uid=0 name=ann");
    reply(&app, "END");
    CHECK(app.mode == GR_LOGIN);
    type(&app, "pw");
    int count = app.ui.count;
    gui_widget* off = NULL;
    for (int index = 0; index < count; ++index)
    {
        if (app.ui.widgets[index].icon == gui_icon_find("shutdown") + 1)
        {
            off = &app.ui.widgets[index];
        }
    }
    CHECK(off != NULL);
    int x = off ? off->x + 4 : 0, y = off ? off->y + 4 : 0;
    gr_pointer_button(&app, x, y, 0x110, 1);
    gr_pointer_button(&app, x, y, 0x110, 0);
    CHECK(app.confirm == SC_SHUTDOWN && wiped(&app) && !gr_take(&app, &call));
    CHECK(!app.ui.focus);
    tap(&app, K_RIGHT);
    CHECK(app.ui.focus == 1);
    tap(&app, K_LEFT);
    CHECK(!app.ui.focus);
    tap(&app, K_ENTER);
    CHECK(!app.confirm && !gr_take(&app, &call));
    gr_pointer_button(&app, x, y, 0x110, 1);
    gr_pointer_button(&app, x, y, 0x110, 0);
    tap(&app, K_TAB);
    tap(&app, K_ENTER);
    CHECK(asks(&app, SC_SHUTDOWN, &call) && !call.secret);
    gr_sent(&app, 0);
    reply(&app, "OKSESS1 OK");
    CHECK(app.mode == GR_POWER);

    /* describe and restore give the same frame. */
    uint32_t* pixels = calloc(2 * 640 * 480, 4);
    gui_canvas first, second;
    gui_canvas_init(&first, pixels, 640, 480, 640);
    gui_canvas_init(&second, pixels + 640 * 480, 640, 480, 640);
    char state[400], again[400];
    CHECK(!gr_resize(&app, 1920, 1080));
    CHECK(gr_resize(&app, 640, 480) == 0 && app.compact);
    CHECK(gr_resize(&app, 0, 0) < 0 && app.width == 640 && app.height == 480);
    gr_begin(&app, 1, 7, "ann", NULL);
    largest = 0;
    gr_draw(&app, &first);
    gr_describe(&app, state, sizeof(state));
    CHECK(!strstr(state, "ann"));
    CHECK(largest < 640 * 480 * 4);
    for (int y = 0; y < 480; y += 80)
    {
        second.bounds = (gui_rect){0, y, 640, 80};
        gui_canvas_unclip(&second);
        gr_draw(&app, &second);
    }
    second.bounds = (gui_rect){0, 0, 640, 480};
    gui_canvas_unclip(&second);
    CHECK(gui_canvas_digest(&first) == gui_canvas_digest(&second));
    app.message = GR_DENIED;
    gr_draw(&app, &second);
    CHECK(gui_frame_digest(NULL, 1) == 0);
    CHECK(gui_frame_digest(&first, 0) == gui_canvas_digest(&first));
    CHECK(gui_canvas_digest(&first) != gui_canvas_digest(&second));
    CHECK(gr_restore(&app, state) == 0);
    gr_draw(&app, &second);
    gr_describe(&app, again, sizeof(again));
    CHECK(gui_canvas_digest(&first) == gui_canvas_digest(&second) && !strcmp(state, again));
    CHECK(gr_restore(&app, "mode=root") == -1);
    /* The state tells that a password was typed, never what or how much. */
    type(&app, "abcdef");
    gr_describe(&app, again, sizeof(again));
    CHECK(gr_filled(&app) && !strcmp(state, again));
    first.bounds = gr_card_area(&app);
    gui_canvas_unclip(&first);
    gr_draw(&app, &first);
    gr_draw(&app, &second);
    CHECK(first.bounds.width < 640 && gui_canvas_digest(&first) == gui_canvas_digest(&second));
    first.bounds = gr_clock_area(&app);
    ++app.now.tm_min;
    gui_rect next = gr_clock_area(&app);
    if (next.width > first.bounds.width)
    {
        first.bounds = next;
    }
    gui_canvas_unclip(&first);
    gr_draw(&app, &first);
    gr_draw(&app, &second);
    CHECK(first.bounds.height < 240 && gui_canvas_digest(&first) == gui_canvas_digest(&second));
    /* Every card fits the small output too. */
    gr_begin(&app, 0, 0, NULL, NULL);
    asks(&app, SC_USERS, &call);
    reply(&app, "END");
    CHECK(app.card_y + app.card_height <= app.height - 44);
    free(pixels);
    gr_free(&app);
}

/* ---- the desktop ----------------------------------------------------------------------------- */

static void test_panel(const gui_font_data* data, const char* directory)
{
    dk_fonts fonts;
    static dk_entry entries[DK_MAX_ENTRIES];
    static dk_panel panel, copy;
    int skipped, count = dk_entries_load(directory, entries, DK_MAX_ENTRIES, &skipped, NULL), task;
    CHECK(dk_fonts_open(&fonts, data) == 0);
    panel.width = 1024;
    panel.now = (struct tm){.tm_hour = 9, .tm_min = 5, .tm_mday = 1, .tm_wday = 2};
    CHECK(dk_panel_hit(&panel, &fonts, 5, 5, &task) == DK_HIT_MENU);
    CHECK(dk_panel_hit(&panel, &fonts, 1020, 5, &task) == DK_HIT_POWER);
    CHECK(dk_panel_hit(&panel, &fonts, 500, 5, &task) == DK_HIT_NONE);
    CHECK(DK_MAX_TASKS >= 256);
    CHECK(dk_panel_hit(&panel, &fonts, 5, OK_THEME_PANEL_HEIGHT, &task) == DK_HIT_NONE);
    CHECK(dk_panel_task(&panel, 3, 1, "org.obfuscationos.files", "Files") == 1);
    CHECK(dk_panel_task(&panel, 3, 1, "org.obfuscationos.files", "Files") == 0);
    CHECK(dk_panel_task(&panel, 3, 2, "org.obfuscationos.files", "Files") == 1 && panel.task_count == 1);
    int seen_task = 0, seen_close = 0;
    for (int x = 0; x < panel.width; ++x)
    {
        enum dk_hit hit = dk_panel_hit(&panel, &fonts, x, 10, &task);
        seen_task += hit == DK_HIT_TASK && task == 0;
        seen_close += hit == DK_HIT_TASK_CLOSE && task == 0;
    }
    CHECK(seen_task > 100 && seen_close == 24);
    /* A cut title ends between characters. */
    char longer[200] = "";
    for (int index = 0; index < 60; ++index)
    {
        strcat(longer, "中");
    }
    dk_panel_task(&panel, 4, 0, "x", longer);
    CHECK(strlen(panel.tasks[1].title) == 93);
    /* Many tasks: every one is reachable through the +N button. */
    for (uint32_t id = 10; id < 40; ++id)
    {
        dk_panel_task(&panel, id, 0, "org.obfuscationos.terminal", "Terminal");
    }
    CHECK(panel.task_count == 32);
    char reached[32] = {0};
    for (int round = 0; round < 12; ++round)
    {
        for (int x = 0; x < panel.width; ++x)
        {
            if (dk_panel_hit(&panel, &fonts, x, 10, &task) == DK_HIT_TASK && task >= 0 && task < 32)
            {
                reached[task] = 1;
            }
        }
        dk_panel_scroll(&panel, &fonts, 1);
    }
    CHECK(!memchr(reached, 0, sizeof(reached)));
    snprintf(panel.im, sizeof(panel.im), "中");
    static char line[DK_LINE], again[DK_LINE];
    dk_panel_describe(&panel, line, sizeof(line));
    CHECK(dk_panel_restore(&copy, line) == 0);
    dk_panel_describe(&copy, again, sizeof(again));
    CHECK(!strcmp(line, again));
    static uint32_t pixels[2][1024 * OK_THEME_PANEL_HEIGHT];
    gui_canvas a, b;
    gui_canvas_init(&a, pixels[0], 1024, OK_THEME_PANEL_HEIGHT, 1024);
    gui_canvas_init(&b, pixels[1], 1024, OK_THEME_PANEL_HEIGHT, 1024);
    copy.width = 1024;
    icons = 0;
    gui_canvas_clip(&a, 0, 0, 5, OK_THEME_PANEL_HEIGHT);
    dk_panel_draw(&panel, &fonts, entries, count, &a);
    int clipped_icons = icons;
    gui_canvas_unclip(&a);
    icons = 0;
    dk_panel_draw(&panel, &fonts, entries, count, &a);
    CHECK(icons > clipped_icons);
    dk_panel_draw(&copy, &fonts, entries, count, &b);
    CHECK(gui_canvas_digest(&a) == gui_canvas_digest(&b));
    /* Hiding a task on another desktop must also skip its title and icon. */
    copy = panel;
    panel.tasks[0].state |= DK_OTHER_DESKTOP;
    CHECK(dk_panel_task_gone(&copy, panel.tasks[0].id));
    dk_panel_draw(&panel, &fonts, entries, count, &a);
    dk_panel_draw(&copy, &fonts, entries, count, &b);
    CHECK(gui_canvas_digest(&a) == gui_canvas_digest(&b));
    panel.tasks[0].state &= ~DK_OTHER_DESKTOP;
    dk_panel_draw(&panel, &fonts, entries, count, &a);
    struct tm minute = panel.now;
    ++minute.tm_min;
    a.bounds = dk_panel_clock(&panel, &fonts, &minute);
    gui_canvas_unclip(&a);
    dk_panel_draw(&panel, &fonts, entries, count, &a);
    dk_panel_draw(&panel, &fonts, entries, count, &b);
    CHECK(a.bounds.width < 256 && gui_canvas_digest(&a) == gui_canvas_digest(&b));
    CHECK(dk_panel_restore(&copy, "time=1-1-1-1-1 net=0 im=- open=0 first=0 tasks=2 1:1:61:62") == -1);
    CHECK(dk_panel_task_gone(&panel, 3) == 1 && dk_panel_task_gone(&panel, 3) == 0 && panel.task_count == 31);

    /* Fixed counts, so that a new program does not move the cells. */
    dk_entry names[] = {{.id = "editor"}, {.id = "tool"}, {.id = "terminal"}};
    dk_menu initials = {.entries = names, .count = 3};
    gui_key t = press(20, 0), e = press(18, GUI_MOD_SHIFT);
    CHECK(!dk_menu_key(&initials, &t) && initials.selected == 1);
    CHECK(!dk_menu_key(&initials, &e) && initials.selected == 2);
    CHECK(!dk_menu_key(&initials, &(gui_key){.pressed = 2, .sym = GUI_KEY_ENTER}));
    dk_menu menu = {.entries = entries, .count = 6};
    gui_key right = press(K_RIGHT, 0), down = press(K_DOWN, 0), enter = press(K_ENTER, 0), escape = press(K_ESC, 0);
    CHECK(dk_menu_key(&menu, &right) == 0 && menu.selected == 1);
    CHECK(dk_menu_key(&menu, &down) == 0 && menu.selected == 4);
    CHECK(dk_menu_key(&menu, &down) == 0 && menu.selected == 4);
    CHECK(dk_menu_key(&menu, &enter) == 1 && dk_menu_key(&menu, &escape) == -1);
    int width, height;
    dk_menu_size(&menu, &width, &height);
    CHECK(
        dk_menu_hit(&menu, 20, 20) == 0 && dk_menu_hit(&menu, width - 30, height - 30) == 5
        && dk_menu_hit(&menu, 20, height - 30) == 3 && dk_menu_hit(&menu, 2, 2) == -1
        && dk_menu_hit(&menu, 20, height) == -1
    );
    menu.count = 7;
    dk_menu_size(&menu, &width, &height);
    CHECK(dk_menu_hit(&menu, 20, height - 30) == 6 && dk_menu_hit(&menu, width - 30, height - 30) == -1);
    menu.count = 128;
    dk_menu_size(&menu, &width, &height);
    CHECK(width + 8 <= 640 && height + OK_THEME_PANEL_HEIGHT + 6 <= 480);
    gui_key end = press(107, 0), page_up = press(104, 0), page_down = press(109, 0);
    CHECK(!dk_menu_key(&menu, &end) && menu.selected == 127 && dk_menu_hit(&menu, 140, 22) == 127);
    CHECK(dk_menu_hit(&menu, 260, 22) < 0 && dk_menu_hit(&menu, 20, height - 30) < 0);
    CHECK(!dk_menu_key(&menu, &page_up) && menu.selected == 117);
    CHECK(!dk_menu_key(&menu, &page_down) && menu.selected == 126);
    CHECK(dk_menu_page(&menu, dk_menu_pager(&menu, 20, height - 30)) && menu.selected == 117);
    CHECK(dk_menu_page(&menu, dk_menu_pager(&menu, width - 30, height - 30)) && menu.selected == 126);
    CHECK(!dk_menu_page(&menu, 1));
    dk_powermenu power = {0};
    CHECK(dk_power_hit(20, 12) == DK_LOCK && dk_power_hit(20, 12 + 3 * 38) == DK_SHUTDOWN);
    CHECK(dk_power_key(&power, &down) == 0 && power.selected == DK_LOGOUT);
    CHECK(!dk_power_key(&power, &end) && power.selected == DK_SHUTDOWN);
    CHECK(!dk_power_key(&power, &page_up) && power.selected == DK_LOCK);
    gui_key restart = press(19, 0);
    CHECK(!dk_power_key(&power, &restart) && power.selected == DK_RESTART);
    /* The confirmation never says yes to a bare Enter. */
    CHECK(dk_leave_policy(0, -1, 1, 5000) == DK_OFFER_FORCE);
    CHECK(dk_leave_policy(1, 0, 4999, 5000) == DK_WAIT);
    CHECK(dk_leave_policy(0, 1, 5000, 5000) == DK_OFFER_FORCE);
    CHECK(dk_leave_policy(-1, 0, 5001, 5000) == DK_OFFER_FORCE);
    CHECK(dk_leave_policy(0, 0, 5001, 5000) == DK_PROCEED);
    dk_confirm confirm;
    CHECK(!dk_confirm_open(&confirm, &fonts, DK_LOGOUT, -2));
    CHECK(!strcmp(confirm.ui.widgets[1].text, gui_text("Force exit", "强制退出")));
    dk_confirm_key(&confirm, &right);
    dk_confirm_key(&confirm, &enter);
    CHECK(!confirm.answer && confirm.ui.focus == 0);
    confirm.presented = 1;
    dk_confirm_key(&confirm, &enter);
    CHECK(confirm.answer == -1);
    dk_confirm_close(&confirm);
    CHECK(dk_confirm_open(&confirm, &fonts, DK_SHUTDOWN, 2) == 0);
    gui_widget *no = &confirm.ui.widgets[0], *yes = &confirm.ui.widgets[1];
    dk_confirm_button(&confirm, yes->x + 5, yes->y + 5, 0x110, 1);
    confirm.ui.dirty = 0;
    dk_confirm_button(&confirm, no->x + 5, no->y + 5, 0x110, 0);
    CHECK(confirm.ui.dirty && !yes->pressed && !confirm.answer);
    dk_confirm_button(&confirm, no->x + 5, no->y + 5, 0x110, 1);
    confirm.ui.dirty = 0;
    dk_confirm_button(&confirm, yes->x + 5, yes->y + 5, 0x110, 0);
    CHECK(confirm.ui.dirty && !no->pressed && !confirm.answer);
    dk_confirm_key(&confirm, &enter);
    CHECK(confirm.answer == -1);
    confirm.answer = 0;
    dk_confirm_key(&confirm, &right);
    gui_key space = press(57, 0);
    space.pressed = 2;
    dk_confirm_key(&confirm, &space);
    CHECK(confirm.answer == 0);
    CHECK(gui_focused(&confirm.ui) == yes);
    dk_confirm_button(&confirm, yes->x + 2, yes->y + 2, 0x110, 1);
    gui_ui_pointer_cancel(&confirm.ui);
    dk_confirm_button(&confirm, yes->x + 2, yes->y + 2, 0x110, 0);
    CHECK(!yes->pressed && confirm.answer == 0);
    dk_confirm_key(&confirm, &enter);
    CHECK(confirm.answer == 1);
    dk_confirm_close(&confirm);
    dk_notice notice = {.title = "T"};
    int one, more;
    snprintf(notice.body, sizeof(notice.body), "short");
    dk_notice_size(&notice, &fonts, &width, &one);
    snprintf(
        notice.body,
        sizeof(notice.body),
        "有三个窗口开着，没有保存的内容会丢失。有三个窗口开着，没有保存的内容会丢失。"
    );
    dk_notice_size(&notice, &fonts, &width, &more);
    CHECK(more > one);
    dk_fonts_close(&fonts);
}

static void test_wallpaper(const gui_font_data* fonts)
{
    static const int sizes[][2] = {{640, 480}, {1024, 768}, {1280, 800}, {1920, 1080}, {800, 1280}, {1, 1}};
    for (size_t index = 0; index < sizeof(sizes) / sizeof(sizes[0]); ++index)
    {
        int width = sizes[index][0], height = sizes[index][1];
        uint32_t digests[GUI_WALLPAPERS], *pixels = calloc((size_t)width * (size_t)height, 4);
        gui_canvas canvas;
        for (int wallpaper = 0; wallpaper < GUI_WALLPAPERS; ++wallpaper)
        {
            gui_canvas_init(&canvas, pixels, width, height, width);
            gui_wallpaper_draw(&canvas, wallpaper, fonts);
            digests[wallpaper] = gui_canvas_digest(&canvas);
        }
        CHECK(width == 1 || (digests[0] != digests[1] && digests[1] != digests[2] && digests[0] != digests[2]));
        free(pixels);
    }
    CHECK(gui_wallpaper_find("paper") == GUI_WALLPAPER_PAPER && gui_wallpaper_find("") == -1);
}

int main(int argc, char** argv)
{
    setenv("OKGUI_TRACE", "1", 1);
    if (argc != 5)
    {
        fprintf(stderr, "usage: shell_tests FONT_DIR NAMES_TSV ENTRIES_DIR SCRATCH_DIR\n");
        return 2;
    }
    gui_font_data* fonts = gui_font_data_load(argv[1]);
    if (!fonts || gui_names_load(argv[2], "/dev/null"))
    {
        fprintf(stderr, "shell_tests: fonts or names: %s\n", strerror(errno));
        return 2;
    }
    test_client();
    test_secret();
    test_repeat();
    test_settings(argv[4]);
    test_entries(argv[3]);
    test_network();
    test_lock_appearance(fonts);
    test_greeter_focus(fonts);
    test_greeter(fonts);
    test_panel(fonts, argv[3]);
    test_wallpaper(fonts);
    gui_font_data_free(fonts);
    printf("checks=%d failures=%d\n", checks, failures);
    return failures != 0;
}
