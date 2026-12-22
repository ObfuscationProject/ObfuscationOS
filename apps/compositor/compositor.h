/*
 * The ObfuscationOS Wayland compositor (WT3.2).
 *
 * One process, one output, software composition with pixman. Globals:
 * wl_compositor (5), wl_subcompositor (1), wl_shm (libwayland's, ARGB8888 and
 * XRGB8888), wl_output (3), wl_seat (5: keyboard with an XKB keymap, pointer
 * with cursor images), wl_data_device_manager (3: the clipboard), xdg_wm_base (1: toplevels and popups) and
 * zxdg_decoration_manager_v1 (1: server-side frames). Output and input come
 * from the seat backend (backend.h): the kernel's seat0 UAPI in the
 * distribution. docs/COMPOSITOR.md has the design and limits.
 *
 * Rendering: surfaces and decorations are composed into an offscreen scene
 * image, only inside the accumulated damage region; the damaged part of the
 * scene and the cursor's old and new rectangles are then copied to the
 * scanout buffer, and the cursor is drawn on top (a software cursor plane).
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
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

/* Server-side decoration geometry around a toplevel's content. */
#define COMP_TITLE_HEIGHT 24
#define COMP_BORDER 4
/* Colours: title bar (focused, unfocused), border, the close box. */
#define COMP_TITLE_FOCUSED 0x003a6ea5u
#define COMP_TITLE_UNFOCUSED 0x00606060u
#define COMP_BORDER_COLOUR 0x00202020u

enum comp_role {
    COMP_ROLE_NONE,
    COMP_ROLE_TOPLEVEL,
    COMP_ROLE_POPUP,
    COMP_ROLE_SUBSURFACE,
    COMP_ROLE_CURSOR,
};

struct comp_surface {
    struct comp_server *server;
    struct wl_resource *resource;
    struct wl_list link; /* server->surfaces */
    uint32_t id;         /* for markers */
    enum comp_role role;
    /* Pending state (wl_surface.commit applies it). Damage is kept in buffer
     * coordinates (scale 1, normal transform: the same as surface ones). */
    struct wl_resource *pending_buffer;
    struct wl_listener pending_buffer_destroy;
    int pending_attached;
    pixman_region32_t pending_damage;
    struct wl_list pending_frames;
    /* A synchronized subsurface's commit is cached until its parent commits. */
    int cached;
    pixman_image_t *cached_image;
    pixman_region32_t cached_damage;
    struct wl_list cached_frames;
    /* Current state. Buffer pixels are copied at commit (only the damaged
     * part when the size stays), so wl_buffer.release goes out at once. */
    pixman_image_t *image;
    int width, height;
    struct wl_list frames; /* committed callbacks, done at the next vblank */
    int content_changed;   /* report its content digest after the repaint */
    /* Placement: absolute output position of the surface's origin. */
    int mapped;
    int x, y;
    /* Roles. */
    struct comp_xdg_surface *xdg;   /* toplevel or popup */
    struct comp_subsurface *sub;    /* this surface as a subsurface */
    struct wl_list children;        /* comp_subsurface.link, bottom to top */
    struct wl_list stack_link;      /* server->stack (toplevels and popups), bottom to top */
};

struct comp_subsurface {
    struct comp_surface *surface;
    struct comp_surface *parent; /* NULL once the parent is gone */
    struct wl_resource *resource;
    struct wl_list link;         /* parent->children */
    int32_t x, y, pending_x, pending_y;
    int position_pending;
    int sync;
    int above; /* drawn above the parent (else below) */
};

struct comp_positioner {
    int32_t width, height;
    int32_t anchor_x, anchor_y, anchor_width, anchor_height;
    uint32_t anchor, gravity, constraint_adjustment;
    int32_t offset_x, offset_y;
};

struct comp_xdg_surface {
    struct comp_surface *surface;
    struct wl_resource *resource;
    struct wl_resource *toplevel;
    struct wl_resource *popup;
    struct wl_resource *decoration; /* zxdg_toplevel_decoration_v1 */
    uint32_t last_configure;
    int configured_once;
    int acked;
    int activated;
    int ssd; /* the compositor draws the frame */
    /* Toplevel size the compositor asks for (0: the client chooses). */
    int32_t configure_width, configure_height;
    int resizing;
    /* Popup: parent and position relative to the parent's origin. */
    struct comp_surface *parent;
    int32_t popup_x, popup_y;
    struct comp_positioner positioner;
    char title[64];
    char app_id[64];
};

enum comp_grab { COMP_GRAB_NONE, COMP_GRAB_MOVE, COMP_GRAB_RESIZE };

struct comp_seat {
    struct wl_list keyboards; /* wl_keyboard resources */
    struct wl_list pointers;  /* wl_pointer resources */
    struct comp_surface *keyboard_focus;
    struct comp_surface *pointer_focus;
    wl_fixed_t pointer_x, pointer_y; /* output coordinates */
    int32_t pending_dx, pending_dy;
    int32_t pending_wheel;
    uint32_t buttons_down;
    uint32_t last_button_serial;
    /* XKB: the keymap every keyboard gets, and the seat's state. */
    struct xkb_context *xkb_context;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;
    char *keymap_text;
    size_t keymap_size;
    uint32_t keymap_digest;
    uint32_t depressed, latched, locked, group;
    int32_t repeat_rate, repeat_delay;
    /* Interactive move or resize of a toplevel. */
    enum comp_grab grab;
    struct comp_surface *grab_surface;
    wl_fixed_t grab_pointer_x, grab_pointer_y;
    int grab_x, grab_y, grab_width, grab_height;
    /* Cursor image: a client surface (cursor role) or the built-in arrow. */
    struct comp_surface *cursor_surface;
    int32_t cursor_hotspot_x, cursor_hotspot_y;
    int cursor_hidden;
};

/* One clipboard (data_device.c): everything a session needs to own. */
#define COMP_SELECTION_TYPES 32
#define COMP_SELECTION_TYPE_LENGTH 255
#define COMP_SELECTION_SERIALS 64

struct comp_data_source;

struct comp_selection {
    struct comp_data_source *source; /* the selection, or NULL */
    struct wl_list devices;          /* wl_data_device resources */
    struct wl_client *focus;         /* the client with the keyboard focus, or NULL */
    int withheld;                    /* locked: offered to nobody */
    uint32_t serial;                 /* of the event that set the selection */
    int serial_valid;
    /* The latest input serials and the clients they were sent to. */
    struct {
        const struct wl_client *client;
        uint32_t serial;
    } serials[COMP_SELECTION_SERIALS];
    int next_serial;
};

struct comp_server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    /* Output and input devices, from backend_open. The compositor composes
     * into `scene` and copies to the scanout buffer (frame_pixels, pitch
     * bytes per row) behind `frame`. */
    uint32_t width, height, pitch, refresh_mhz;
    char output_name[32];
    const char *requested_display; /* --display NAME, or NULL: the first display */
    uint64_t lease_generation;
    uint32_t *frame_pixels;
    pixman_image_t *frame;
    uint32_t *scene_pixels;
    pixman_image_t *scene;
    uint32_t background;
    unsigned device_count;
    char device_names[8][32];
    const char *xkb_root;
    /* Scene. */
    struct wl_list surfaces;
    struct wl_list stack;
    uint32_t next_surface_id;
    struct comp_seat seat;
    struct comp_selection selection;
    pixman_image_t *default_cursor;
    /* Repaint. */
    pixman_region32_t damage;   /* scene damage, output coordinates */
    int cursor_drawn;           /* the cursor is on the scanout at cursor_rect */
    int32_t cursor_rect[4];
    int cursor_changed;
    int repaint_needed;
    int present_pending;
    uint32_t frame_serial;
    uint32_t presents;
    struct wl_list presenting; /* callbacks of the frame in flight */
    struct wl_event_source *present_watchdog;
    /* Session. */
    pid_t client_pid;
    int client_status;
    int client_reaped;
    int client_gone;
    struct wl_event_source *reap_timeout;
    struct wl_event_source *sigchld_source;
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
/* Gives a surface a role; posts the protocol error and returns -1 when it has another. */
int comp_surface_set_role(struct comp_surface *surface, enum comp_role role, struct wl_resource *error_resource,
                          uint32_t error_code);
void comp_surface_map(struct comp_surface *surface);
void comp_surface_unmap(struct comp_surface *surface);
void comp_raise(struct comp_surface *surface);
/* Subsurface positions from their parents', after the parent moved. */
void comp_surface_reposition(struct comp_surface *surface);
/* The topmost surface (subsurfaces included) under an output point, its
 * local coordinates in *sx, *sy; or NULL. */
struct comp_surface *comp_surface_at(struct comp_server *server, int x, int y, int *sx, int *sy);
/* The toplevel or popup a surface belongs to (itself, or a subsurface's root). */
struct comp_surface *comp_surface_root(struct comp_surface *surface);
/* Damage helpers, in output coordinates. */
void comp_damage_rect(struct comp_server *server, int x, int y, int width, int height);
void comp_damage_window(struct comp_surface *surface); /* a root, its frame, its subsurfaces */
/* A window's outer rectangle (content plus a server-side frame). */
void comp_window_box(struct comp_surface *surface, int box[4]);
void comp_repaint(struct comp_server *server);
/* Backend callbacks: a presented frame's vblank `sequence` started at
 * `time_ms`; the kernel revoked the seat lease. */
void comp_frame_presented(struct comp_server *server, uint64_t sequence, uint32_t time_ms);
void comp_revoked(struct comp_server *server);
int comp_subcompositor_init(struct comp_server *server);
/* The cursor image changed (role surface commit, set_cursor, default). */
void comp_cursor_changed(struct comp_server *server);
int comp_cursor_init(struct comp_server *server);

/* xdg.c */
int comp_xdg_init(struct comp_server *server);
/* Called by surface.c at wl_surface.commit for an xdg_surface role. Returns
 * nonzero when a protocol error was posted. */
int comp_xdg_commit(struct comp_surface *surface, int buffer_attached);
void comp_xdg_set_activated(struct comp_surface *surface, int activated);
void comp_xdg_surface_destroyed(struct comp_surface *surface);
/* Interactive resize: ask the toplevel for a size (resizing state while a grab runs). */
void comp_xdg_request_size(struct comp_surface *surface, int32_t width, int32_t height, int resizing);
/* Dismisses the popups of a client (a click outside them). */
void comp_xdg_dismiss_popups(struct comp_server *server, struct wl_client *except);

/* seat.c */
int comp_seat_init(struct comp_server *server);
void comp_seat_input(struct comp_server *server, unsigned device, uint32_t type, uint32_t code, int32_t value,
                     uint64_t timestamp_ns);
void comp_seat_focus_keyboard(struct comp_server *server, struct comp_surface *surface);
void comp_seat_surface_gone(struct comp_server *server, struct comp_surface *surface);
void comp_seat_pointer_update(struct comp_server *server, uint32_t time_ms);
/* Starts an interactive move or resize of a toplevel at the pointer. */
void comp_seat_begin_grab(struct comp_server *server, struct comp_surface *surface, enum comp_grab grab);
/* XKB: builds the keymap from `root` (an xkeyboard-config tree). */
int comp_seat_keymap_init(struct comp_server *server);
void comp_seat_keymap_fini(struct comp_server *server);

/* data_device.c */
int comp_data_device_init(struct comp_server *server); /* the global */
void comp_selection_init(struct comp_selection *selection);
void comp_selection_fini(struct comp_selection *selection);
/* An input event with `serial` was sent to `client`: it may set the selection. */
void comp_selection_input_serial(struct comp_selection *selection, struct wl_client *client, uint32_t serial);
/* The keyboard focus moves to a surface of `client` (NULL: nowhere). Called
 * before wl_keyboard.enter. */
void comp_selection_focus(struct comp_selection *selection, struct wl_client *client);
/* Hide (1) or show (0) the selection: a locked session's clients get none. */
void comp_selection_withhold(struct comp_selection *selection, int withheld);

#endif
