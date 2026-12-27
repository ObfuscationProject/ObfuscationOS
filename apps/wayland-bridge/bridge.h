#ifndef OK_WAYLAND_BRIDGE_H
#define OK_WAYLAND_BRIDGE_H

#include "picture.h"

struct bridge
{
    struct comp_server globals;
    struct wl_list peers;
    unsigned windows;
};

struct bridge_peer
{
    struct bridge* bridge;
    struct comp_server server;
    struct comp_session session;
    struct wl_client* client;
    struct wl_list link;
    int fd;
    unsigned windows;
    size_t bytes;
    int failed;
    struct comp_surface* pointer_root;
    uint32_t press, serial;
    int button;
    uint8_t buttons[96];
};

struct bridge_window
{
    struct picture picture;
    struct comp_surface* root;
    struct wl_list presenting;
    struct ok_window_set attributes;
};

static inline struct bridge_peer* peer_of(struct comp_server* server)
{
    struct bridge_peer* peer = wl_container_of(server, peer, server);
    return peer;
}

void bridge_input(struct bridge_peer* peer, struct comp_surface* root, const struct ok_window_event* event);
void bridge_forget(struct comp_surface* surface);
int bridge_init(struct bridge* bridge, const char* xkb_root);
void bridge_finish(struct bridge* bridge);
struct bridge_peer* bridge_add(struct bridge* bridge, int socket, int fd);
int bridge_dispatch(struct bridge* bridge, int timeout);
void bridge_event(struct bridge_peer* peer, const struct ok_window_event* event);
void bridge_fail(struct bridge_peer* peer);
int bridge_paint(struct bridge_peer* peer, uint32_t now);

#endif
