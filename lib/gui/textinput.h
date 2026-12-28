/* The window's text input. The application model is in gui.h. */
#ifndef OK_GUI_TEXTINPUT_H
#define OK_GUI_TEXTINPUT_H

#include "gui.h"

#ifdef OK_GUI_NATIVE
#include "textinput_protocol.h"
#else
#include <wayland-client.h>
#endif

struct gui_text_input;

struct gui_text_input* gui_text_input_new(
    int (*state)(void* user, gui_text_state* out),
    void (*edit)(void* user, const gui_text_edit* edit),
    void* user
);
#ifdef OK_GUI_NATIVE
/* The descriptor remains the window's. Feed events before application callbacks. */
void gui_text_input_attach(struct gui_text_input* input, int windows, uint32_t window, gui_ui* widgets);
void gui_text_input_recipient(struct gui_text_input* input, const gui_text_recipient* recipient);
int gui_text_input_event(struct gui_text_input* input, const ti_event* event);
/* After each event, including consumed presses. Sync only after draining. */
void gui_text_input_dispatched(struct gui_text_input* input);
/* Before an application operation that may change the field or caret. */
void gui_text_input_finish(struct gui_text_input* input);
/* Poll for input or hangup and call sync. -1 when disconnected. */
int gui_text_input_can_repeat(struct gui_text_input* input);
void gui_text_input_repeated(struct gui_text_input* input);
int gui_text_input_timeout(struct gui_text_input* input);
int gui_text_input_fd(const struct gui_text_input* input);
#else
/* 1 when the global was the text-input manager. */
int gui_text_input_bind(
    struct gui_text_input* input,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface
);
void gui_text_input_seat(struct gui_text_input* input, struct wl_seat* seat);
#endif
/* Once per loop, after application changes. */
void gui_text_input_sync(struct gui_text_input* input);
void gui_text_input_free(struct gui_text_input* input);

#endif
