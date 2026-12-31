/*
 * The greeter's core (wlgreeter): the first account, login, the lock screen
 * and power, as one full-screen view. Independent of Wayland, of the clock
 * and of sessiond: main.c feeds keys, replies and the time, takes the next
 * request with gr_take, and draws. A frame is a function of what gr_describe
 * writes plus the user list, the typed name and the number of dots, so
 * tests/desktop/shell_reference.c draws the same frame from the marker.
 *
 * Passwords live in `secret` and `again` only. They are cleared when the
 * request that needs them was sent, when a field is left by Escape or a mode
 * change, and at the end. gr_describe says only whether a field is filled.
 */
#ifndef OK_GREETER_H
#define OK_GREETER_H

#include "client.h"
#include "gui.h"

#include <time.h>

#define GR_MAX_USERS 17 /* administrator and up to 16 ordinary users */

enum gr_mode
{
    GR_STARTING, /* waiting for sessiond */
    GR_ENROLL,   /* create the first ordinary account */
    GR_LOGIN,
    GR_LOCK,
    GR_OPENING, /* accepted: the session is about to show */
    GR_POWER,   /* shutting down or restarting */
    GR_MODES
};

enum gr_message
{
    GR_NOTHING,
    GR_DENIED,     /* wrong password */
    GR_NO_SERVICE, /* sessiond is not there or closed the connection */
    GR_REFUSED,    /* another error of sessiond */
    GR_BAD_NAME,
    GR_EMPTY,
    GR_MISMATCH, /* the two passwords differ */
    GR_POWER_FAILED,
    GR_NAME_TAKEN,
    GR_BUSY, /* another check or a session is running */
    GR_ACCOUNT_EXISTS,
    GR_TOO_LONG,
    GR_MESSAGES
};

/* What main.c sends next. The secret stays in the app until gr_sent. */
typedef struct gr_call
{
    enum sc_request request;
    const char* user;
    unsigned id;
    const gui_secret* secret; /* NULL: none */
} gr_call;

typedef struct gr_app
{
    int width, height;
    const gui_font_data* data;
    gui_fontset *ui_fonts, *bold, *small, *heading, *clock, *date, *seal;
    int wallpaper;
    int system_wallpaper;
    gui_locale system_locale;
    gui_name_style system_style;

    enum gr_mode mode;
    enum gr_message message, enrollment_error;
    int confirm; /* SC_SHUTDOWN or SC_REBOOT while asking, else 0 */
    int busy;    /* a password check or a power request runs */
    int elapsed; /* seconds of the busy state */
    int caps;
    unsigned session; /* lock: the session to open */
    char users[GR_MAX_USERS][SC_NAME];
    unsigned uid[GR_MAX_USERS], pending_uid[GR_MAX_USERS];
    gui_locale (*language)(unsigned uid, int last, gui_locale fallback);
    int user_count, user, pending_users;
    char snapshot[GR_MAX_USERS][SC_NAME];
    int retry_users, loading, refresh_in, editing, watched;
    char lock_user[SC_NAME];
    char name[64]; /* enroll: the typed name */
    gui_secret secret, again;
    struct tm now;

    int wanted; /* enum sc_request, -1: nothing to send */
    enum sc_request running;
    gui_ui ui;
    gui_widget *name_entry, *secret_field, *again_field, *user_list;
    gui_widget** last_field; /* The language button takes focus on press. */
    int allow_repeat, layout_failed, first_start, large;
    int card_y, card_height, compact;
} gr_app;

/* 0, or -1 when memory or a font fails. */
int gr_init(gr_app* app, const gui_font_data* fonts, int width, int height, int wallpaper);
void gr_free(gr_app* app);
int gr_size(gr_app* app, int large);
int gr_resize(gr_app* app, int width, int height); /* another output size: 0 or -1 */
/* Lock mode for a named session (OK_GREETER_MODE=lock); else sessiond's
 * USERS decides between the first account and login. */
void gr_begin(gr_app* app, int lock, unsigned session, const char* user, const char* look);
/* The request to send now: 1 and *call. */
int gr_take(gr_app* app, gr_call* call);
/* It was sent (error 0) or could not be (an errno value). */
void gr_sent(gr_app* app, int error);
void gr_reply(gr_app* app, const struct sc_reply* reply);
/* A WATCH line. 1 when it changed the mode: an answer still on its way is moot. */
int gr_event(gr_app* app, const struct sc_reply* event);
/* The time and the seconds since the busy state began: 1 when a visible
 * value changed. */
int gr_tick(gr_app* app, const struct tm* now, int busy_seconds);
int gr_text_state(gr_app* app, gui_text_state* out);
void gr_text_edit(gr_app* app, const gui_text_edit* edit);
void gr_key(gr_app* app, const gui_key* key);
void gr_pointer_button(gr_app* app, int x, int y, uint32_t button, int pressed);
void gr_wheel(gr_app* app, int x, int y, int steps);
gui_rect gr_clock_area(const gr_app* app);
gui_rect gr_card_area(const gr_app* app);
gui_rect gr_busy_area(const gr_app* app);
void gr_draw(gr_app* app, gui_canvas* canvas);

int gr_filled(const gr_app* app); /* a shown password field is not empty */
/* The visible state as `key=value` words without names or secrets, and back. */
void gr_describe(const gr_app* app, char* out, size_t capacity);
int gr_restore(gr_app* app, const char* line);

#endif
