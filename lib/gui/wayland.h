/* okgui's Wayland internals, shared by window.c and shell.c (not for applications). */
#ifndef OK_GUI_WAYLAND_H
#define OK_GUI_WAYLAND_H

#include <stddef.h>
#include <stdint.h>
#include <wayland-client.h>

struct gui_shm_buffer
{
    struct wl_buffer* buffer;
    uint32_t* pixels;
    int busy; /* attached and not yet released */
};

/* One sealed memfd pool of one or two buffers of the same size. */
struct gui_shm
{
    void* data;
    size_t size;
    struct gui_shm_buffer buffers[2];
};

/* 0, or -1 with errno; `format` is a wl_shm format of 32 bits. */
int gui_shm_create(struct gui_shm* pool, struct wl_shm* shm, int width, int height, int count, uint32_t format);
void gui_shm_destroy(struct gui_shm* pool);
/* A buffer the compositor does not hold, or NULL (a release will come). */
struct gui_shm_buffer* gui_shm_idle(struct gui_shm* pool);

uint64_t gui_now_ms(void); /* CLOCK_MONOTONIC */

/*
 * A repeat waits for two round trips after it came due (pace.c). A compositor
 * that is late, composing a frame for longer than the repeat delay, still has
 * the key's release to read; after two round trips it has sent it, and a tap
 * acts once however slow the machine is.
 */
struct gui_pace
{
    struct wl_callback* callback;
    int answers;
};
struct gui_repeat;
/* Before the flush: asks when a repeat is due. */
void gui_pace_ask(struct gui_pace* pace, struct wl_display* display, const struct gui_repeat* repeat);
/* The poll timeout for the repeat: -1 while an answer is awaited. */
int gui_pace_timeout(const struct gui_pace* pace, const struct gui_repeat* repeat);
/* After the dispatch: 1 when the repeat may fire. */
int gui_pace_answered(struct gui_pace* pace);
void gui_pace_drop(struct gui_pace* pace);

#endif
