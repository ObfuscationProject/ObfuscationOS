/*
 * okgui clipboard internals: what window.c calls in clipboard.c. The public
 * interface is gui_window_copy, gui_window_paste and handlers.paste (gui.h).
 */
#ifndef OK_GUI_CLIPBOARD_H
#define OK_GUI_CLIPBOARD_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>

struct wl_registry;
struct wl_seat;
struct gui_clip;

#define GUI_CLIP_SENDS 8                 /* transfers to pasting clients at once */
#define GUI_CLIP_POLLS (GUI_CLIP_SENDS + 1)

/* `paste` gets every answer (gui.h, handlers.paste), always from the loop. */
struct gui_clip *gui_clip_new(void (*paste)(void *context, const char *text, size_t length, int error),
                              void *context);
void gui_clip_free(struct gui_clip *clip);
/* The compositor's wl_data_device_manager, then the seat. */
void gui_clip_bind(struct gui_clip *clip, struct wl_registry *registry, uint32_t name, uint32_t version);
void gui_clip_seat(struct gui_clip *clip, struct wl_seat *seat);
/* The latest input event's serial: a copy is made in its name. */
void gui_clip_serial(struct gui_clip *clip, uint32_t serial);
int gui_clip_copy(struct gui_clip *clip, const char *text, size_t length);
void gui_clip_paste(struct gui_clip *clip);
/* The loop: the descriptors to poll (their number) with *timeout_ms lowered
 * to the next deadline; then the work after the poll. */
int gui_clip_prepare(struct gui_clip *clip, struct pollfd fds[GUI_CLIP_POLLS], int *timeout_ms);
void gui_clip_dispatch(struct gui_clip *clip, const struct pollfd *fds, int count);

#endif
