/* The settings model uses callbacks for device and system requests.
 * Password fields never go through the appearance writer. */
#ifndef OK_PREFS_H
#define OK_PREFS_H

#include "../../../lib/audio/audio.h"
#include "../../passwd/client.h"
#ifdef OK_GUI_NATIVE
#include "access.h"
#include "shortcuts.h"
#endif

enum
{
    PREFS_LOCALE_AUTO,
    PREFS_LOCALE_ZH,
    PREFS_LOCALE_EN
};

enum prefs_page
{
    PREFS_HOME,
    PREFS_SYSTEM,
    PREFS_NETWORK,
    PREFS_TIME,
    PREFS_KEYBOARD,
    PREFS_MOUSE,
    PREFS_STORAGE,
    PREFS_ABOUT,
    PREFS_DEFAULTS,
    PREFS_PAGES
};

typedef struct prefs_info
{
    int first, second, count;
    char address[24], gateway[20], dns[24], zone[12], summary[160], lines[80][112];
} prefs_info;

typedef struct prefs_network
{
    int mode, temporary;
    char values[6][64];
} prefs_network;

typedef struct prefs_io
{
    /* Zero on success, errno before replacement, negative errno after it. */
    int (*save)(void* context, const char* key, const char* value);
    enum pw_result (*change)(void* context, const gui_secret fields[3]);
    int (*sound)(enum audio_action action, const char* program, int value, struct audio_state* state);
    void (*network_read)(void* context, prefs_network* policy, gui_widget* status);
    int (*network_save)(void* context, const prefs_network* policy, gui_secret* password);
    void* context;
    void (*inspect)(enum prefs_page page, prefs_info* info);
    enum pw_result (*control)(void* context, const char* command, const gui_secret* secret);
    int administrator;
#ifdef OK_GUI_NATIVE
    int (*edit)(void* context, const char* key, const char* value, const gui_settings_edit* edit);
#endif
} prefs_io;

typedef struct prefs_app
{
    gui_ui ui;
    gui_fontset* fonts;
    gui_chrome* chrome;
    prefs_io io;
    int width, height;
    gui_widget *names, *language, *wallpaper, *done, *status;
    gui_widget *display, *sizes, *apply, *back;
    gui_display output;
    int display_page;
    int sound_page, available;
    struct audio_state audio;
    gui_widget *sound, *outputs, *quieter, *louder, *mute, *test, *notices, *sound_back;
    gui_widget *password, *fields[3], *cancel, *change;
    gui_secret secrets[3];
    int password_page, waiting;
    enum prefs_page page;
    prefs_info info;
    char city_query[64];
    int city_rows[80];
    gui_widget *system, *pages, *first, *second, *value, *router, *admin, *submit, *return_button;
    const char *first_label, *second_label;
#ifdef OK_GUI_NATIVE
    gui_widget *desktop, *options, *return_home, *defaults;
    int capture, desktops;
    unsigned access;
    gui_shortcuts keys;
#endif
    int network_page, network_tab, saving_network;
    prefs_network policy;
    gui_widget *network, *tabs, *mode, *temporary, *values[3], *net_admin, *net_status;
    unsigned trial, drawn_trial, visible_trial;
    int plain, locale_mode, wallpaper_choice, quit; /* wallpaper_choice: GUI_WALLPAPER_* */
    int chinese;                                    /* the window's own language, fixed when it opens */
    /* The window title in each style (fun, plain); empty: no retitle. */
    char titles[2][128];
    int retitled; /* the style changed the title: the caller retitles the window */
} prefs_app;

int prefs_init(prefs_app* app, gui_fontset* fonts, gui_chrome* chrome, const prefs_io* io, int width, int height);
void prefs_system_result(prefs_app* app, enum pw_result result);
int prefs_command(const prefs_app* app, char command[96]);
void prefs_network_result(prefs_app* app, int status);
int prefs_refresh_time(prefs_app* app);
void prefs_filter_cities(prefs_app* app);
void prefs_refresh_sound(prefs_app* app);
#ifdef OK_GUI_NATIVE
void prefs_refresh_desktop(prefs_app* app);
#endif
void prefs_display(prefs_app* app, const gui_display* output);
int prefs_presented(prefs_app* app);
void prefs_password_result(prefs_app* app, enum pw_result result);
void prefs_clear_password(prefs_app* app);
void prefs_free(prefs_app* app);
/* The stored choice, shown without saving. */
void prefs_set(prefs_app* app, int plain, int locale_mode, int wallpaper);
/* The window's title with fun and with plain names; the chrome shows the
 * one of the current style. */
void prefs_titles(prefs_app* app, const char* fun, const char* plain);
/* The title of the current style, or NULL without prefs_titles. */
const char* prefs_title(const prefs_app* app);
void prefs_key(prefs_app* app, const gui_key* key);
void prefs_pointer_button(prefs_app* app, int x, int y, unsigned button, int pressed);
void prefs_wheel(prefs_app* app, int x, int y, int steps);
void prefs_draw(prefs_app* app, gui_canvas* canvas);

#endif
