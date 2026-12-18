/*
 * The Settings window's core (wlsettings): the display-name style
 * (整活名 / 正常名, docs/NAMING.md) and the UI language as segmented toggles,
 * saved at once through `prefs_io`. Independent of Wayland and of the file
 * system, so the hosted reference renderer replays it like the other apps.
 */
#ifndef OK_PREFS_H
#define OK_PREFS_H

#include "gui.h"

enum { PREFS_LOCALE_AUTO, PREFS_LOCALE_ZH, PREFS_LOCALE_EN };

typedef struct prefs_io {
    /* 0 or an errno value. */
    int (*save)(void *context, int plain, int locale_mode);
    void *context;
} prefs_io;

typedef struct prefs_app {
    gui_ui ui;
    gui_fontset *fonts;
    gui_chrome *chrome;
    prefs_io io;
    int width, height;
    gui_widget *names, *language, *done, *status;
    int plain, locale_mode, quit;
} prefs_app;

int prefs_init(prefs_app *app, gui_fontset *fonts, gui_chrome *chrome, const prefs_io *io, int width, int height);
void prefs_free(prefs_app *app);
/* The stored choice, shown without saving. */
void prefs_set(prefs_app *app, int plain, int locale_mode);
void prefs_key(prefs_app *app, const gui_key *key);
void prefs_pointer_button(prefs_app *app, int x, int y, unsigned button, int pressed);
void prefs_draw(prefs_app *app, gui_canvas *canvas);

#endif
