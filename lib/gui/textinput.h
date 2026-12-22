/* The window's text input (textinput.c): zwp_text_input_v3 for the field the
 * application names. Used by window.c only; the model is in gui.h. */
#ifndef OK_GUI_TEXTINPUT_H
#define OK_GUI_TEXTINPUT_H

#include <wayland-client.h>

#include "gui.h"

struct gui_text_input;

struct gui_text_input *gui_text_input_new(int (*state)(void *user, gui_text_state *out),
                                          void (*edit)(void *user, const gui_text_edit *edit), void *user);
/* 1 when the global was the text-input manager. */
int gui_text_input_bind(struct gui_text_input *input, struct wl_registry *registry, uint32_t name,
                        const char *interface);
void gui_text_input_seat(struct gui_text_input *input, struct wl_seat *seat);
/* Tells the compositor what changed about the field; once per loop. */
void gui_text_input_sync(struct gui_text_input *input);
void gui_text_input_free(struct gui_text_input *input);

#endif
