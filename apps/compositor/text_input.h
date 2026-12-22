/*
 * Text input and the input method: the interface between text_input.c (the
 * applications' zwp_text_input_v3), input_method.c (the engine's
 * zwp_input_method_v2, its keyboard grab, candidate popups and virtual
 * keyboard) and the few places of the compositor that call them.
 *
 * A session has any number of text inputs, at most one of them active, and at
 * most one engine. The active text input is the enabled one of the surface
 * with the keyboard focus, unless its content is secret.
 */
#ifndef OK_COMPOSITOR_TEXT_INPUT_H
#define OK_COMPOSITOR_TEXT_INPUT_H

#include "compositor.h"

/* The state an application commits. */
struct comp_text_state {
    char *surrounding; /* NULL: the application did not tell */
    int32_t cursor, anchor;
    uint32_t cause, hint, purpose;
    int32_t rect[4]; /* the caret, surface coordinates: x, y, width, height */
    int rect_known;
};

/* What an engine commits, applied by the application in this order: remove
 * the old preedit, delete, insert `commit`, insert the new preedit. */
struct comp_text_edit {
    char *commit, *preedit; /* NULL: empty */
    int32_t cursor_begin, cursor_end;
    uint32_t before, after;
};

struct comp_text_input {
    struct wl_resource *resource;
    struct wl_list link; /* session->text_inputs */
    struct comp_session *session;
    struct comp_surface *surface; /* entered, or NULL */
    int enabled;
    uint32_t commits; /* the serial of `done` */
    struct comp_text_state current, pending;
    int pending_enable, pending_disable;
    int pending_surrounding, pending_content, pending_rect;
};

/* text_input.c */
int comp_text_input_init(struct comp_server *server); /* the global */
/* The keyboard focus moved. Called after wl_keyboard.leave and .enter. */
void comp_text_input_focus(struct comp_server *server, struct comp_surface *surface);
/* The session's active text input, or NULL. */
struct comp_text_input *comp_text_input_active(struct comp_session *session);
void comp_text_input_send(struct comp_text_input *input, const struct comp_text_edit *edit);

/* input_method.c */
int comp_input_method_init(struct comp_server *server); /* the globals */
/* The session's active text input changed or committed new state. */
void comp_input_method_update(struct comp_session *session, struct comp_text_input *input, int restarted);
/* A key of the shown session: 1 when the engine's grab took it. The grab gets
 * the release of every key whose press it got, and of no other. */
int comp_input_method_key(struct comp_server *server, uint32_t time_ms, uint32_t code, uint32_t state,
                          int modifiers_changed);
/* A key event of the seat (as comp_seat_key gets it) that must wait for keys
 * the engine still has to give back: 1 when kept, for comp_seat_key later. */
int comp_input_method_hold(struct comp_server *server, uint32_t time_ms, uint32_t code, int32_t value);
/* The seat's input was reset: nothing kept is delivered. */
void comp_input_method_forget(struct comp_server *server);
/* The session leaves the screen, which still has the focus: what is kept is
 * delivered, and keys down in its grab are forgotten, since
 * they are released, or pressed again, where the session must not see it. */
void comp_input_method_hidden(struct comp_session *session);
/* wl_surface.commit and destruction of a candidate popup's surface. */
void comp_input_popup_commit(struct comp_surface *surface);
void comp_input_popup_surface_gone(struct comp_surface *surface);
/* Puts the session's popups at the caret again (its window moved). */
void comp_input_popup_place(struct comp_session *session);

#endif
