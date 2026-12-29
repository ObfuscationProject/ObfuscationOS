/*
 * The ObfuscationOS Wayland compositor (WT3.2, the desktop session).
 *
 * One process, one output, software composition with pixman. Globals:
 * wl_compositor (5), wl_subcompositor (1), wl_shm (libwayland's, ARGB8888 and
 * XRGB8888), wl_output (3), wl_seat (5: keyboard with an XKB keymap, pointer
 * with cursor images), wl_data_device_manager (3: the clipboard), xdg_wm_base (1: toplevels and popups),
 * zxdg_decoration_manager_v1 (1: server-side frames) and ok_shell_v1 (1:
 * layers and the task list). Output and input come from the seat backend
 * (backend.h): the kernel's seat0 UAPI in the distribution.
 * docs/COMPOSITOR.md has the design and limits, docs/plans/DESKTOP_CONTRACT.md
 * the interfaces of the graphical session.
 *
 * Files:
 *   main.c         options, start and the loop
 *   launch.c       the `-- CLIENT` mode of the gates
 *   session.c      sessions: sockets, peers, which session is shown, idle time
 *   control.c      OKCOMP1, sessiond's control socket
 *   seat_client.c  OKSEAT1, seatd's client: when the seat lease is held
 *   surface.c      wl_surface, subsurfaces, buffers
 *   window.c       mapping, stacking, focus policy, frames, move and resize
 *   title.c        the title in a server-side frame
 *   xdg.c          xdg-shell and xdg-decoration
 *   shell.c        ok_shell_v1: layer surfaces, exclusive zones, the task list
 *   data_device.c  wl_data_device: each session's clipboard
 *   seat.c         wl_seat: keyboard and pointer events
 *   render.c       composition, presents, the cursor plane
 *   output.c       wl_output and the present watchdog
 *
 * Exactly one session is shown (comp_server.shown) or none; only its surfaces
 * are composed and only they get input. Everything a client can reach hangs
 * off its session, so two sessions never see each other's objects.
 */
#ifndef OK_COMPOSITOR_H
#define OK_COMPOSITOR_H

#include "../../lib/gui/theme.h"
#include "../seat/display_size.h"
#include "../seat/present.h"
#include "backend.h"
#include "frame_digest.h"
#include "pointer_frame.h"

#include <sys/types.h>

#include <pixman.h>
#include <stdint.h>
#include <wayland-server.h>

#ifdef OK_WAYLAND_BRIDGE
#include "bridge_protocol.h"
#endif

struct comp_server;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

/* Server-side frames (lib/gui/theme.h): the title bar's height counts from the
 * frame's outer top edge, its border and focus line included. */
#define COMP_TITLE_HEIGHT OK_THEME_TITLE_HEIGHT
#define COMP_BORDER OK_THEME_BORDER_WINDOW
#define COMP_SHADOW OK_THEME_SHADOW_WINDOW
#define COMP_RESIZE_MARGIN 6 /* grab area outside the border */
#define COMP_RESIZE_CORNER 16

#define COMP_MAX_SIZE 16384 /* sizes and offsets clients may ask for */

/* Input devices the compositor reads (OK_INPUT_MAX_DEVICES). */
#define COMP_MAX_DEVICES 8

enum comp_role
{
    COMP_ROLE_NONE,
    COMP_ROLE_TOPLEVEL,
    COMP_ROLE_POPUP,
    COMP_ROLE_SUBSURFACE,
    COMP_ROLE_CURSOR,
    COMP_ROLE_INPUT_POPUP, /* an input method's candidate window (input_method.c) */
    COMP_ROLE_LAYER,
};

struct comp_surface
{
    struct comp_server* server;
    struct comp_session* session; /* its client's */
    struct wl_resource* resource;
    struct wl_list link; /* server->surfaces */
    uint32_t id;         /* for markers */
    enum comp_role role;
    /* Pending state (wl_surface.commit applies it). Damage is kept in buffer
     * coordinates (scale 1, normal transform: the same as surface ones). */
    struct wl_resource* pending_buffer;
    struct wl_listener pending_buffer_destroy;
    int pending_attached;
    pixman_region32_t input, pending_input, cached_input;
    int input_pending, input_cached;
    pixman_region32_t pending_damage;
    struct wl_list pending_frames;
    /* A synchronized subsurface's commit is cached until its parent commits. */
    int cached;
    pixman_image_t* cached_image;
    pixman_region32_t cached_damage;
    struct wl_list cached_frames;
    /* Current state. Buffer pixels are copied at commit (only the damaged
     * part when the size stays), so wl_buffer.release goes out at once. */
    pixman_image_t* image;
    int width, height;
    struct wl_list frames; /* committed callbacks, done at the next vblank */
    /* Scratch clips between the two passes of a repaint. */
    pixman_region32_t visible_pixels, visible_frame;
    int content_changed; /* report its content digest after the repaint */
    /* Placement: absolute output position of the surface's origin. */
    int mapped;
    int x, y;
    /* Roles. */
    struct comp_xdg_surface* xdg; /* toplevel or popup */
    struct comp_layer* layer;     /* an ok_layer_surface_v1 */
    struct comp_subsurface* sub;  /* this surface as a subsurface */
    struct wl_list children;      /* comp_subsurface.link, bottom to top */
#ifdef OK_WAYLAND_BRIDGE
    struct wl_list pending_order, parent_plane, commits;
    struct bridge_hit* hit;
    int hit_x, hit_y;
    uint64_t generation, captured;
    unsigned queued;
    int order_pending;
#endif
    struct wl_list stack_link; /* session->stack or session->layers[] while mapped, bottom to top */
    int destroying;            /* its wl_surface is being destroyed: no events may name it */
};

struct comp_subsurface
{
    struct comp_surface* surface;
    struct comp_surface* parent; /* NULL once the parent is gone */
    struct wl_resource* resource;
    struct wl_list link; /* parent->children */
#ifdef OK_WAYLAND_BRIDGE
    struct wl_list pending_link;
    int order_pending;
#endif
    int32_t x, y, pending_x, pending_y;
    int position_pending;
    int sync;
    int above; /* drawn above the parent (else below) */
};

struct comp_positioner
{
    int32_t width, height;
    int32_t anchor_x, anchor_y, anchor_width, anchor_height;
    uint32_t anchor, gravity, constraint_adjustment;
    int32_t offset_x, offset_y;
};

struct comp_xdg_surface
{
    struct comp_surface* surface;
    struct wl_resource* resource;
    struct wl_resource* toplevel;
    struct wl_resource* popup;
    struct wl_resource* decoration; /* zxdg_toplevel_decoration_v1 */
#ifdef OK_WAYLAND_BRIDGE
    struct bridge_role native;
#endif
    uint32_t last_configure, last_ack;
    uint32_t first_configure; /* of the current mapping: older acks are too late to count */
    int configured_once;
    int acked;
    int activated;
    int ssd; /* the compositor draws the frame */
    /* Toplevel size the compositor asks for (0: the client chooses). */
    int32_t configure_width, configure_height;
    int32_t min_width, min_height, max_width, max_height; /* the client's limits, 0: none */
    int resizing;
    uint32_t resize_edges;           /* the edges an interactive resize moves, until its last commit */
    uint32_t resize_serial;          /* the configure that ends it (0: still running) */
    int32_t last_width, last_height; /* committed size, to keep the opposite edge in place */
    int minimized, maximized;
    int32_t restore[4]; /* geometry before maximizing (width 0: none) */
    int place_pending;  /* move to place[] when `place_serial` is acknowledged and committed */
    uint32_t place_serial;
    int32_t place[2];
    /* Popup: parent and position relative to the parent's origin. */
    struct comp_surface* parent;
    int32_t popup_x, popup_y;
    struct comp_positioner positioner;
    /* The task list's id (0 while unmapped) and strings, UTF-8 without controls. */
    uint32_t toplevel_id;
    char title[256];
    char app_id[128];
    pixman_image_t* title_mask; /* the title as drawn in the frame, once it was (title.c) */
};

/* ok_layer_surface_v1. Requests set `pending`; wl_surface.commit applies it. */
enum comp_layer_index
{
    COMP_LAYER_BACKGROUND,
    COMP_LAYER_PANEL,
    COMP_LAYER_OVERLAY,
    COMP_LAYER_LOCK,
    COMP_LAYERS
};

struct comp_layer_state
{
    uint32_t anchor, width, height, zone, keyboard;
    int32_t margin_top, margin_right, margin_bottom, margin_left;
};

struct comp_layer
{
    struct comp_surface* surface;
    struct wl_resource* resource;
    enum comp_layer_index index;
    struct comp_layer_state pending, current;
    int configured_once, acked;
    int32_t acked_width, acked_height;

    /* Configures sent and not yet acknowledged, oldest first. */
    struct
    {
        uint32_t serial;
        int32_t width, height;
    } sent[8];

    int sent_count, resize_deferred;
    int32_t sent_width, sent_height; /* the last configure's size */
};

enum comp_session_kind
{
    COMP_SESSION_LOCAL,   /* the `-- CLIENT` mode's one session */
    COMP_SESSION_GREETER, /* the greeter's socket: login and lock screen */
    COMP_SESSION_USER,
};

/* One clipboard (data_device.c): everything a session needs to own. */
#define COMP_SELECTION_TYPES 32
#define COMP_SELECTION_TYPE_LENGTH 255
#define COMP_SELECTION_SERIALS 64

struct comp_data_source;

struct comp_selection
{
    struct comp_data_source* source; /* the selection, or NULL */
    struct wl_list devices;          /* wl_data_device resources */
    struct wl_client* focus;         /* the client with the keyboard focus, or NULL */
    int withheld;                    /* locked: offered to nobody */
    uint32_t serial;                 /* of the event that set the selection */
    int serial_valid;

    /* The latest input serials and the clients they were sent to. */
    struct
    {
        const struct wl_client* client;
        uint32_t serial;
    } serials[COMP_SELECTION_SERIALS];

    int next_serial;
};

struct comp_session
{
    struct comp_server* server;
    struct wl_list link; /* server->sessions */
    enum comp_session_kind kind;
    uint32_t id; /* sessiond's; 0 unless a user session */
    uid_t uid;   /* the only peer uid its socket accepts */
    int listen_fd;
    struct wl_event_source* listen_source;
    char path[108];
    struct wl_list clients; /* comp_client.link */
    unsigned client_count;
    /* Scene, bottom to top: background, stack (toplevels and popups), panel,
     * overlay, lock. */
    struct wl_list stack;
    struct wl_list layers[COMP_LAYERS];
    int usable[4];              /* the output without the exclusive zones: x, y, width, height */
    struct comp_surface* focus; /* the window or on-demand layer surface last chosen for the keyboard */
    uint32_t next_toplevel;
    struct wl_list toplevel_lists;          /* ok_toplevel_list_v1 resources */
    struct wl_list text_inputs;             /* comp_text_input.link (text_input.c) */
    struct comp_input_method* input_method; /* the engine, or NULL (input_method.c) */
    struct wl_list input_popups;            /* its mapped candidate windows, above the overlays */
    struct comp_selection selection;        /* the clipboard; withheld while locked */
    int ready;                              /* it mapped its first surface */
    int locked;
    int ending; /* END: waiting for its toplevels to close */
    struct wl_event_source* end_timer;
};

struct comp_client
{
    struct comp_session* session;
    struct wl_list link; /* session->clients */
    struct wl_client* client;
    struct wl_listener destroy;
    pid_t pid;
};

enum comp_grab
{
    COMP_GRAB_NONE,
    COMP_GRAB_MOVE,
    COMP_GRAB_RESIZE
};

struct comp_input_frame
{
    struct comp_pointer_frame pointer;
    unsigned keys;

    struct
    {
        uint32_t code;
        int32_t value;
    } key[64];
};

struct comp_seat
{
    struct wl_list keyboards; /* wl_keyboard resources */
    struct wl_list pointers;  /* wl_pointer resources */
    struct comp_surface* keyboard_focus;
    struct comp_surface* pointer_focus;
    wl_fixed_t pointer_x, pointer_y;                   /* output coordinates */
    struct comp_input_frame pending[COMP_MAX_DEVICES]; /* per device, until its SYN_REPORT */
    uint32_t buttons_down;
    unsigned button_grab; /* presses delivered to this focus and held */
    uint8_t buttons_sent[0x160u - COMP_BTN_MISC];
    uint32_t last_button_serial;
#ifdef OK_WAYLAND_BRIDGE
    uint32_t enter_serial;
#endif
    unsigned press_device; /* whose button that was, */
    uint32_t press_code;   /* and which: what a grab started then depends on */
    /* Keys held down (evdev codes), and those whose press the focused client got. */
    uint8_t keys_down[96], keys_sent[96], keys_hidden[96];
    struct comp_pressed pressed;
    uint8_t partial, unsynced, keyboards_seen;
    uint64_t input_after;
    /* XKB: the keymap every keyboard gets, and the seat's state. */
    struct xkb_context* xkb_context;
    struct xkb_keymap* xkb_keymap;
    struct xkb_state* xkb_state;
    char* keymap_text;
    size_t keymap_size;
    uint32_t keymap_digest;
    uint32_t depressed, latched, locked, group;
    int32_t repeat_rate, repeat_delay;
    /* Interactive move or resize of a toplevel. */
    enum comp_grab grab;
    struct comp_surface* grab_surface;
    uint32_t grab_edges;
    unsigned grab_device; /* whose press started it */
    wl_fixed_t grab_pointer_x, grab_pointer_y;
    int grab_x, grab_y, grab_width, grab_height;
    /* Cursor image: a client surface (cursor role) or the built-in arrow. */
    struct comp_surface* cursor_surface;
    int32_t cursor_hotspot_x, cursor_hotspot_y;
    int cursor_hidden;
};

struct comp_modes
{
    struct display_size sizes[8];
    char rollback[600];

    uint32_t count, active;
    struct display_trial trial;
    int suggested;
    const char* path;
    struct wl_list clients;
    struct wl_resource* owner;
    struct wl_event_source* timer;
};

struct comp_server
{
    struct wl_display* display;
    struct wl_event_loop* loop;
    /* Output and input devices, from backend_open. The compositor composes
     * into `scene` and copies to the scanout buffer (frame_pixels, pitch
     * bytes per row) behind `frame`. */
    uint32_t width, height, pitch, refresh_mhz;
    struct comp_modes modes;
    struct wl_list outputs;
    char output_name[32];
#ifdef OK_WAYLAND_BRIDGE
    struct wl_list outputs;
#endif
    const char* requested_display; /* --display NAME, or NULL: the first display */
    uint64_t lease_generation;
    uint32_t* frame_pixels;
    pixman_image_t* frame;
    uint32_t* scene_pixels;
    pixman_image_t* scene;
    uint32_t background;
    unsigned device_count;
    char device_names[COMP_MAX_DEVICES][32];
    struct comp_abs_axis device_axes[COMP_MAX_DEVICES][2]; /* X and Y of absolute devices */
    const char* xkb_root;
    const char* font_dir; /* of the titles in server-side frames */
    /* Scene. */
    struct wl_list surfaces;
    uint32_t next_surface_id;
    struct wl_list sessions;
    struct comp_session* shown;     /* composed and focused; NULL: only the background */
    struct comp_session* active;    /* the user session the screen belongs to, locked or not */
    struct comp_session* greeter;   /* NULL until GREETER */
    struct comp_session* local;     /* the `-- CLIENT` mode */
    struct comp_session* accepting; /* whose socket is accepting a client right now */
    struct wl_listener client_created;
    struct comp_seat seat;
    pixman_image_t* default_cursor;
    /* Repaint. */
    pixman_region32_t damage; /* scene damage, output coordinates */
    int cursor_drawn;         /* the cursor is on the scanout at cursor_rect */
    int32_t cursor_rect[4];
    int cursor_changed;
    int repaint_needed;
    int present_pending, present_failed;
    int retry_waiting, retry_ms;
    struct activation activation;
    uint32_t frame_serial, picture_frame;
    uint32_t presents;
    struct wl_list presenting; /* callbacks of the frame in flight */
    struct wl_event_source* present_watchdog;
    /* The seat: composing and input need the lease (seat_client.c). */
    int ready_fd;
    int lease_held, lease_presented;
    /* The graphical session's options (main.c). */
    const char* session_dir; /* the sockets' directory */
    const char* seatd_path;  /* NULL: take the lease without seatd */
    uid_t control_uid;       /* the uid of sessiond and seatd: 0 outside the hosted tests */
    uint32_t idle_period_ms;
    uint32_t last_input_ms;
    struct wl_event_source* idle_timer;
    /* The client of the `-- CLIENT` mode. */
    pid_t client_pid;
    int client_status;
    int client_reaped;
    int client_gone;
    struct wl_event_source* reap_timeout;
    struct wl_event_source* signal_source; /* SIGCHLD with a client of our own, else SIGTERM */
    struct wl_client* client;
    struct wl_listener client_destroy;
    int exit_with_client;
    int quit;
    int revoked;
};

/* main.c */
void comp_log(const char* format, ...) __attribute__((format(printf, 1, 2)));
/* Records for the gates (every frame, key and focus change): only with --trace
 * or in the `-- CLIENT` mode. Password clients have their keys hidden. */
extern int comp_tracing;
extern int comp_reports;
#define comp_trace(...)                                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
        if (comp_tracing)                                                                                              \
            comp_log(__VA_ARGS__);                                                                                     \
    } while (0)
void comp_schedule_repaint(struct comp_server* server);
uint32_t comp_now_ms(void);

/* session.c */
int comp_session_init(struct comp_server* server);
void comp_session_fini(struct comp_server* server);
/* Creates a session; with a path it listens there. NULL with errno set. */
struct comp_session* comp_session_create(
    struct comp_server* server,
    enum comp_session_kind kind,
    uint32_t id,
    uid_t uid,
    const char* path
);
struct comp_session* comp_session_find(struct comp_server* server, uint32_t id);
/* The session a client connected to. */
/* accept4 for our own sockets. Out of descriptors it closes the peer instead
 * of leaving it queued, which would keep the loop spinning. */
int comp_accept(int fd, int flags);
struct comp_session* comp_session_of(struct wl_client* client);
/* Closes the session's toplevels, then (at once when it has none, after 5 s
 * at most) destroys its clients and socket and calls comp_control_ended. */
void comp_session_end(struct comp_session* session);
void comp_session_destroy(struct comp_session* session);
/* A surface of the session was mapped or unmapped. */
void comp_session_surface_mapped(struct comp_session* session);
void comp_session_surface_unmapped(struct comp_session* session);
/* Shows the session the state asks for; call after changing active, locked,
 * ready, greeter or lease_held. */
void comp_session_update_shown(struct comp_server* server);
/* A surface that is composed: of the shown session and not minimized. */
int comp_surface_visible(struct comp_surface* surface);

/* control.c */
int comp_control_init(struct comp_server* server);
void comp_control_fini(struct comp_server* server);
void comp_control_ready(struct comp_session* session);                /* EVENT ready */
void comp_control_idle(struct comp_server* server, uint32_t seconds); /* EVENT idle */
void comp_control_ended(struct comp_server* server, uint32_t id);     /* END's reply */
/* Frame `serial` was presented, or (suspended) the lease has ended: LOCK's reply
 * when the picture before it is off the screen. */
void comp_control_presented(struct comp_server* server, uint32_t serial);
void comp_control_suspended(struct comp_server* server);

/* seat_client.c */
/* The seat lease came or went: input state, the shown session and the repaint
 * loop follow. The caller acquires before and releases after. */
void comp_seat_resume(struct comp_server* server);
void comp_seat_suspend(struct comp_server* server);
int comp_seat_client_init(struct comp_server* server);
void comp_seat_client_fini(struct comp_server* server);
/* Report the first vblank, activation timeout or revocation to seatd. */
void comp_seat_client_presented(struct comp_server* server);
void comp_seat_client_revoked(struct comp_server* server);
void comp_seat_client_failed(struct comp_server* server, int error);

/* modes.c */
int comp_modes_init(struct comp_server* server);
void comp_modes_resume(struct comp_server* server);
void comp_modes_cancel(struct comp_server* server);
void comp_modes_tick(struct comp_server* server, uint32_t now);
void comp_modes_changed(struct comp_server* server);

/* output.c */
#ifdef OK_WAYLAND_BRIDGE
void comp_output_resize(struct comp_server* server, unsigned width, unsigned height);
#else
int comp_output_resize(
    struct comp_server* server,
    uint32_t width,
    uint32_t height,
    uint32_t pitch,
    uint32_t refresh,
    uint32_t* pixels
);
#endif
void comp_layer_resize(struct comp_layer* layer);
void comp_seat_resize(struct comp_server* server, uint32_t old_width, uint32_t old_height);
int comp_output_init(struct comp_server* server); /* wl_output and the present watchdog */

/* launch.c: the `-- CLIENT` mode */
int comp_launch_init(struct comp_server* server, int with_client);
int comp_launch_client(struct comp_server* server, char** argv);
/* Ends and reaps the client; its exit status, or -1 when none was started. */
int comp_launch_finish(struct comp_server* server);

/* surface.c */
int comp_surface_init(struct comp_server* server);
int comp_subcompositor_init(struct comp_server* server);
struct comp_surface* comp_surface_from_resource(struct wl_resource* resource);
/* Gives a surface a role; posts the protocol error and returns -1 when it has another. */
int comp_surface_set_role(
    struct comp_surface* surface,
    enum comp_role role,
    struct wl_resource* error_resource,
    uint32_t error_code
);
/* The toplevel or popup a surface belongs to (itself, or a subsurface's root). */
struct comp_surface* comp_surface_root(struct comp_surface* surface);
struct comp_surface* comp_tree_at(struct comp_surface* surface, int x, int y);
/* Subsurface positions from their parents', after the parent moved. */
void comp_surface_reposition(struct comp_surface* surface);
/* Maps or unmaps the subsurfaces after `surface` was mapped or unmapped. */
void comp_surface_map_children(struct comp_surface* surface);
/* Damage helpers, in output coordinates: a rectangle; the whole output; a
 * surface and its subsurfaces (nothing while it is not visible). */
void comp_new_picture(struct comp_server* server);
void comp_damage_all(struct comp_server* server);
void comp_damage_rect(struct comp_server* server, int x, int y, int width, int height);
void comp_surface_damage_tree(struct comp_surface* surface);

/* window.c */
void comp_surface_map(struct comp_surface* surface); /* toplevels, popups and layer surfaces */
void comp_surface_unmap(struct comp_surface* surface);
void comp_raise(struct comp_surface* surface);
/* Unminimizes, raises and focuses a toplevel; hides it. */
void comp_window_activate(struct comp_surface* surface);
void comp_window_minimize(struct comp_surface* surface);
void comp_window_set_maximized(struct comp_surface* surface, int maximized);
/* A button press hit `root` (NULL: nothing): raising, focus, dismissed overlays. */
void comp_window_pressed(struct comp_server* server, struct comp_surface* root);
/* Gives the keyboard to the surface the policy names: the topmost mapped
 * exclusive layer surface, else session->focus, else the top window. */
void comp_focus_update(struct comp_server* server);
/* The exclusive zones changed: the usable area, maximized and covered windows. */
void comp_session_layout(struct comp_session* session);
void comp_window_move(struct comp_surface* surface, int x, int y);
/* The topmost surface (subsurfaces included) under an output point, its
 * local coordinates in *sx, *sy; or NULL. */
struct comp_surface* comp_surface_at(struct comp_server* server, int x, int y, int* sx, int* sy);
/* A window's outer rectangle (content plus a server-side frame), and its
 * damage (frame, shadow, subsurfaces). */
void comp_window_box(struct comp_surface* surface, int box[4]);
void comp_damage_window(struct comp_surface* surface);
/* The hard shadow is drawn for framed toplevels and for opaque ones that draw
 * their own frame, unless maximized. */
int comp_window_shadow(struct comp_surface* surface);
/* The frame's buttons: x offsets in the frame of outer width `width`, y offset. */
int comp_frame_close_x(int width);
int comp_frame_minimize_x(int width);
int comp_frame_button_y(void);

/* What a press at local (sx, sy) of a toplevel's content does to its
 * server-side frame; the edges of a resize in *edges. */
enum comp_frame_part
{
    COMP_FRAME_NONE,
    COMP_FRAME_TITLE,
    COMP_FRAME_CLOSE,
    COMP_FRAME_MINIMIZE,
    COMP_FRAME_RESIZE,
};
enum comp_frame_part comp_window_frame_part(struct comp_surface* root, int sx, int sy, uint32_t* edges);
/* Interactive move or resize of a toplevel at the pointer. */
void comp_window_grab_begin(
    struct comp_server* server,
    struct comp_surface* surface,
    enum comp_grab grab,
    uint32_t edges
);
void comp_window_grab_motion(struct comp_server* server);
void comp_window_grab_end(struct comp_server* server, uint32_t time_ms);

/* shell.c */
int comp_shell_init(struct comp_server* server);
/* wl_surface.commit of a layer surface; nonzero when a protocol error was posted. */
int comp_layer_commit(struct comp_surface* surface, int buffer_attached);
void comp_layer_surface_destroyed(struct comp_surface* surface);
void comp_layer_place(struct comp_surface* surface); /* its position from anchor, size and margins */
/* The output edge (an anchor bit) a layer surface's exclusive zone belongs to, 0: none. */
uint32_t comp_layer_zone_edge(const struct comp_layer_state* state);
/* Sends `dismissed` to the shown session's overlays except `hit`. */
void comp_layer_dismiss(struct comp_server* server, struct comp_surface* hit);
/* The task list: a toplevel mapped, changed or is gone. */
void comp_shell_toplevel_mapped(struct comp_surface* surface);
void comp_shell_toplevel_changed(struct comp_surface* surface);
void comp_shell_toplevel_unmapped(struct comp_surface* surface);

/* render.c */
void comp_repaint(struct comp_server* server);
/* Backend callbacks: a presented frame's vblank `sequence` started at
 * `time_ms`; the kernel revoked the seat lease. */
void comp_frame_presented(struct comp_server* server, uint64_t sequence, uint32_t time_ms);
void comp_revoked(struct comp_server* server); /* main.c */
/* The cursor image changed (role surface commit, set_cursor, default). */
void comp_cursor_changed(struct comp_server* server);
int comp_cursor_init(struct comp_server* server);

/* title.c */
/* 0 when there was no memory for the title. */
int comp_title_draw(
    struct comp_server* server,
    pixman_image_t* target,
    struct comp_xdg_surface* xdg,
    int x,
    int y,
    int width,
    uint32_t rgb
);
void comp_title_changed(struct comp_xdg_surface* xdg); /* also before the surface is freed */
void comp_title_fini(void);

/* xdg.c */
int comp_xdg_init(struct comp_server* server);
/* Called by surface.c at wl_surface.commit for an xdg_surface role. Returns
 * nonzero when a protocol error was posted. */
int comp_xdg_commit(struct comp_surface* surface, int buffer_attached);
void comp_xdg_set_activated(struct comp_surface* surface, int activated);
void comp_xdg_surface_destroyed(struct comp_surface* surface);
/* Interactive resize: ask the toplevel for a size (resizing state while a grab runs). */
void comp_xdg_request_size(struct comp_surface* surface, int32_t width, int32_t height, int resizing);
/* Dismisses the session's popups (a click outside them), or only those of `parent`. */
void comp_xdg_dismiss_popups(struct comp_session* session, struct comp_surface* parent);
void comp_xdg_close(struct comp_surface* surface); /* xdg_toplevel.close */
/* Sends a configure whose acknowledged commit moves the toplevel to (x, y). */
void comp_xdg_place(struct comp_surface* surface, int32_t width, int32_t height, int32_t x, int32_t y);
/* The size clamped to the client's minimum and maximum. */
void comp_xdg_clamp(const struct comp_xdg_surface* xdg, int32_t* width, int32_t* height);
/* A token for the records: spaces, controls and non-ASCII bytes become '_'. */
const char* comp_token(const char* text, char* out, size_t capacity);

/* seat.c */
int comp_seat_init(struct comp_server* server);
void comp_seat_input_lost(struct comp_server* server, unsigned device, uint32_t driver, uint32_t seat);
void comp_seat_input(
    struct comp_server* server,
    unsigned device,
    uint32_t type,
    uint32_t code,
    int32_t value,
    uint64_t timestamp_ns
);
void comp_seat_focus_keyboard(struct comp_server* server, struct comp_surface* surface);
void comp_seat_surface_gone(struct comp_server* server, struct comp_surface* surface);
void comp_seat_pointer_update(struct comp_server* server, uint32_t time_ms);
void comp_seat_send_button(
    struct comp_server* server,
    uint32_t serial,
    uint32_t time_ms,
    uint32_t code,
    uint32_t state
);
void comp_seat_send_axis(struct comp_server* server, uint32_t time_ms, uint32_t axis, wl_fixed_t value);
/* Takes the pointer focus away from its client (a grab, a hidden session). */
void comp_seat_release_pointer(struct comp_server* server);
/* Forgets held keys and buttons: their releases go to nobody (a lost lease). */
void comp_seat_discard_reports(struct comp_server* server);
void comp_seat_reset_input(struct comp_server* server);
/* XKB: builds the keymap from `root` (an xkeyboard-config tree). */
int comp_seat_keymap_init(struct comp_server* server);
void comp_seat_keymap_fini(struct comp_server* server);
/* A new memfd with the keymap's text, for a client; -1 when it cannot be made. */
int comp_seat_keymap_fd(struct comp_server* server);
/* An evdev key event of the seat (value 0, 1 or 2). */
void comp_seat_key(struct comp_server* server, unsigned device, uint32_t time_ms, uint32_t code, int32_t value);
/* The input method's virtual keyboard: a key and the masks for the focused client. */
void comp_seat_virtual_key(struct comp_server* server, uint32_t time_ms, uint32_t code, uint32_t state);
void comp_seat_virtual_modifiers(
    struct comp_server* server,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group
);
/* Tells the focused client the seat's modifiers again: the engine's grab ended. */
void comp_seat_sync_modifiers(struct comp_server* server);

/* data_device.c */
int comp_data_device_init(struct comp_server* server); /* the global */
void comp_selection_init(struct comp_selection* selection);
void comp_selection_fini(struct comp_selection* selection);
/* An input event with `serial` was sent to `client`: it may set the selection. */
void comp_selection_input_serial(struct comp_selection* selection, struct wl_client* client, uint32_t serial);
/* The keyboard focus moves to a surface of `client` (NULL: nowhere). Called
 * before wl_keyboard.enter. */
void comp_selection_focus(struct comp_selection* selection, struct wl_client* client);
/* Hide (1) or show (0) the selection: a locked session's clients get none. */
void comp_selection_withhold(struct comp_selection* selection, int withheld);

#endif
