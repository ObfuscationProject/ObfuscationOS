/*
 * The ObfuscationOS Wayland compositor (WT3.2, first increment).
 *
 * One process, one output, software composition with pixman. Globals:
 * wl_compositor (5), wl_subcompositor is absent, wl_shm (libwayland's,
 * ARGB8888 and XRGB8888), wl_output (3), wl_seat (5: keyboard and pointer)
 * and xdg_wm_base (1: toplevels; popups and positioners are refused). The
 * output and input come from the seat backend (backend.h): the kernel's seat0
 * UAPI in the distribution. docs/COMPOSITOR.md has the design and limits.
 */
#ifndef OK_COMPOSITOR_H
#define OK_COMPOSITOR_H

#include <pixman.h>
#include <stdint.h>
#include <sys/types.h>
#include <wayland-server.h>

#include "backend.h"
#include "frame_digest.h"

struct comp_server;

struct comp_surface {
    struct comp_server *server;
    struct wl_resource *resource;
    struct wl_list link;       /* server->surfaces */
    struct wl_list stack_link; /* server->stack while mapped, bottom to top */
    /* Double-buffered state (wl_surface.commit applies it). */
    struct wl_resource *pending_buffer;
    struct wl_listener pending_buffer_destroy;
    int pending_attached;
    int32_t pending_dx, pending_dy;
    struct wl_list pending_frames; /* wl_callback resources */
    /* Current state. The buffer's pixels are copied at commit, so the client
     * gets wl_buffer.release at once and composition never reads client
     * memory that may change. */
    pixman_image_t *image;
    int width, height;
    struct wl_list frames; /* committed callbacks, done after the next present */
    /* Role: an xdg_surface (NULL: none). */
    struct comp_xdg_surface *xdg;
    int mapped;
    int x, y;
    uint32_t id; /* for markers */
};

struct comp_xdg_surface {
    struct comp_surface *surface;
    struct wl_resource *resource;
    struct wl_resource *toplevel;
    uint32_t last_configure;
    int configured_once; /* a configure was sent */
    int acked;           /* the client acked a configure */
    int activated;
    char title[64];
    char app_id[64];
};

struct comp_seat {
    struct wl_list keyboards; /* wl_keyboard resources */
    struct wl_list pointers;  /* wl_pointer resources */
    struct comp_surface *keyboard_focus;
    struct comp_surface *pointer_focus;
    wl_fixed_t pointer_x, pointer_y; /* output coordinates */
    int32_t pending_dx, pending_dy;
    int32_t pending_wheel;
    uint32_t modifiers;
};

struct comp_server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    /* Output and input devices, from backend_open. The compositor composes
     * into the scanout buffer itself (frame_pixels, pitch bytes per row). */
    uint32_t width, height, pitch, refresh_mhz;
    char output_name[32];
    const char *requested_display; /* --display NAME, or NULL: the first display */
    uint64_t lease_generation;
    uint32_t *frame_pixels;
    pixman_image_t *frame;
    uint32_t background;
    unsigned device_count;
    char device_names[8][32];
    /* Scene. */
    struct wl_list surfaces;
    struct wl_list stack;
    uint32_t next_surface_id;
    struct comp_seat seat;
    /* Repaint. */
    int repaint_needed;
    int present_pending;
    uint32_t frame_serial;
    uint32_t pending_rect[4];
    uint32_t pending_rect_digest, pending_frame_digest;
    uint32_t presents;
    struct wl_list presenting; /* callbacks of the frame in flight */
    /* Session. */
    pid_t client_pid;
    struct wl_client *client;
    struct wl_listener client_destroy;
    int exit_with_client;
    int quit;
    int revoked;
};

/* main.c */
void comp_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
void comp_schedule_repaint(struct comp_server *server);
uint32_t comp_now_ms(void);

/* surface.c */
int comp_surface_init(struct comp_server *server);
struct comp_surface *comp_surface_from_resource(struct wl_resource *resource);
void comp_surface_map(struct comp_surface *surface);
void comp_surface_unmap(struct comp_surface *surface);
void comp_raise(struct comp_surface *surface);
struct comp_surface *comp_surface_at(struct comp_server *server, wl_fixed_t x, wl_fixed_t y);
void comp_repaint(struct comp_server *server);
/* Backend callbacks: a presented frame's vblank `sequence` started at
 * `time_ms`; the kernel revoked the seat lease. */
void comp_frame_presented(struct comp_server *server, uint64_t sequence, uint32_t time_ms);
void comp_revoked(struct comp_server *server);

/* xdg.c */
int comp_xdg_init(struct comp_server *server);
/* Called by surface.c at wl_surface.commit for an xdg_surface role. Returns
 * nonzero when a protocol error was posted. */
int comp_xdg_commit(struct comp_surface *surface, int buffer_attached);
void comp_xdg_set_activated(struct comp_surface *surface, int activated);
void comp_xdg_surface_destroyed(struct comp_surface *surface);

/* seat.c */
int comp_seat_init(struct comp_server *server);
void comp_seat_input(struct comp_server *server, unsigned device, uint32_t type, uint32_t code, int32_t value,
                     uint64_t timestamp_ns);
void comp_seat_focus_keyboard(struct comp_server *server, struct comp_surface *surface);
void comp_seat_surface_gone(struct comp_server *server, struct comp_surface *surface);
void comp_seat_pointer_update(struct comp_server *server, uint32_t time_ms);

#endif
