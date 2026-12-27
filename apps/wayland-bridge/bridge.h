#ifndef OK_WAYLAND_BRIDGE_H
#define OK_WAYLAND_BRIDGE_H

#include "picture.h"

struct bridge
{
    struct comp_server globals;
    struct wl_list peers;
    size_t bytes;
    unsigned windows;
};

struct transfer
{
    struct bridge_peer* owner;
    struct wl_event_source* watch;
    int fd;
    uint32_t started;
    unsigned used, length;
    char* data;
};

struct clipboard
{
    struct transfer read, write;
    struct wl_listener destroyed;
    struct wl_resource* source;
    struct ok_window_clipboard put;
    uint32_t item;
};

#if OK_WINDOW_INPUT_METHOD_VERSION == 1
struct bridge_tag
{
    uint64_t field;
    uint32_t version, size, window, sequence, serial, reserved;
};

struct bridge_edit
{
    struct bridge_tag tag;
    char commit[512], preedit[256];
};

struct bridge_field
{
    uint64_t id;
    uint32_t window, pid, sequence;
    int socket;
    struct wl_event_source* watch;
    struct comp_text_input* input;
    struct bridge_edit edit;
    size_t used;
};

void bridge_text_event(struct bridge_peer* peer, const gui_native_wire* event);
void bridge_text_finish(struct bridge_peer* peer);
#endif

struct bridge_peer
{
    struct bridge* bridge;
    struct comp_server server;
    struct comp_session session;
    struct wl_client* client;
    struct wl_list link;
    int fd;
    struct wl_event_source* events;
    struct wl_listener created;
    unsigned resources, surfaces;
    size_t copied;
    unsigned windows;
    size_t bytes;
    int failed;
    struct clipboard clipboard;
#if OK_WINDOW_INPUT_METHOD_VERSION == 1
    struct bridge_field field;
#endif
    struct comp_surface *pointer_root, *keyboard_root, *grab;
    uint32_t press, serial;
    struct comp_surface* dismissing;
    uint32_t outside;
    int dismissal;
    uint32_t cursor_frame;
    int cursor_started;
    int button;
    uint8_t buttons[96];
};

struct bridge_window
{
    struct picture picture;
    struct comp_surface* root;
    struct wl_list presenting, hits;
    int accepted_x, accepted_y, refused_size;
    struct ok_window_set attributes;
};

static inline struct bridge_peer* peer_of(struct comp_server* server)
{
    struct bridge_peer* peer = wl_container_of(server, peer, server);
    return peer;
}

int bridge_reserve(struct bridge_peer* peer, size_t size);
void bridge_refund(struct bridge_peer* peer, size_t size);
int clipboard_timeout(struct bridge_peer* peer, uint32_t now);
void clipboard_refresh(struct bridge_peer* peer);
void clipboard_finish(struct bridge_peer* peer);
void bridge_clear_hits(struct bridge_window* window);
void bridge_accepted(struct bridge_window* window, uint32_t now);
void bridge_input(struct bridge_peer* peer, struct comp_surface* root, const struct ok_window_event* event);
int bridge_init(struct bridge* bridge, const char* xkb_root);
void bridge_finish(struct bridge* bridge);
struct bridge_peer* bridge_add(struct bridge* bridge, int socket, int fd);
uint32_t bridge_number(const char* value);
int bridge_monitor(int fd, uint32_t mask, void* data);
int bridge_main(int argc, char** argv);
int bridge_read(int fd, uint32_t mask, void* data);
int bridge_dispatch(struct bridge* bridge, int timeout);
void bridge_dismiss_pending(struct bridge_peer* peer);
void bridge_event(struct bridge_peer* peer, const struct ok_window_event* event);
void bridge_fail(struct bridge_peer* peer);
int bridge_picture_room(struct bridge* bridge, const struct picture* replacing, gui_rect size);
int bridge_paint(struct bridge_peer* peer, uint32_t now);

#endif
