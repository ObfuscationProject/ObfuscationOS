/*
 * The Settings window's core (wlsettings): the display-name style
 * (整活名 / 正常名, docs/NAMING.md; 正常名, plain, by default) and the UI
 * language and wallpaper as segmented toggles, with separate Display, Sound,
 * Network and Password pages. Password fields never go through the settings writer. The
 * window's own title follows the style. Independent of Wayland and of the
 * file system, so the hosted reference renderer replays it like the other
 * apps.
 */
#ifndef OK_PREFS_H
#define OK_PREFS_H

#include "../../../lib/audio/audio.h"
#include "../../passwd/client.h"

enum
{
    PREFS_LOCALE_AUTO,
    PREFS_LOCALE_ZH,
    PREFS_LOCALE_EN
};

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
    int network_page, network_tab, saving_network;
    prefs_network policy;
    gui_widget *network, *tabs, *mode, *temporary, *values[3], *admin, *net_status;
    unsigned trial, drawn_trial, visible_trial;
    int plain, locale_mode, wallpaper_choice, quit; /* wallpaper_choice: GUI_WALLPAPER_* */
    int chinese;                                    /* the window's own language, fixed when it opens */
    /* The window title in each style (fun, plain); empty: no retitle. */
    char titles[2][128];
    int retitled; /* the style changed the title: the caller retitles the window */
} prefs_app;

int prefs_init(prefs_app* app, gui_fontset* fonts, gui_chrome* chrome, const prefs_io* io, int width, int height);
void prefs_network_result(prefs_app* app, int status);
void prefs_refresh_sound(prefs_app* app);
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
void prefs_draw(prefs_app* app, gui_canvas* canvas);

#endif
