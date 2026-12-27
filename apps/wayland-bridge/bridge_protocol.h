/* The shared handlers call these only in the native server. */
#ifndef OK_BRIDGE_PROTOCOL_H
#define OK_BRIDGE_PROTOCOL_H

struct comp_selection;
void comp_selection_native(struct comp_selection* selection, const char* type);
void bridge_select(struct wl_client* client, uint32_t serial, struct wl_resource* source, char** types, int count);
void bridge_receive(struct wl_client* client, const char* type, int fd);
void bridge_clipboard_focus(struct wl_client* client, int focused);

struct comp_surface;
struct comp_subsurface;
struct comp_positioner;
struct comp_xdg_surface;

struct bridge_box
{
    int32_t x, y, width, height;
};

struct bridge_role
{
    struct bridge_window* window;
    struct bridge_box pending, geometry;
    uint32_t offered, acknowledged;

    struct
    {
        uint32_t wayland, native;
    } sent[64];

    int min_width, min_height, max_width, max_height;
    unsigned count, retired; /* prefix belonging to earlier mappings */
    int requested_maximum;
    uint32_t grab_serial;
    int dismissed;
};

void bridge_grab(struct comp_xdg_surface* xdg, struct wl_resource* seat, uint32_t serial);
void bridge_popup_open(struct comp_surface* surface);
void bridge_configure(struct comp_xdg_surface* xdg);
int bridge_ack(struct comp_xdg_surface* xdg, uint32_t serial);
int bridge_positioner_valid(struct comp_xdg_surface* parent, struct comp_positioner* p);
void bridge_restack(struct comp_subsurface* sub, struct comp_subsurface* other, int above);
void bridge_apply_order(struct comp_surface* surface);
void bridge_commit(struct comp_surface* surface);
void bridge_forget(struct comp_surface* surface);
void bridge_damage(struct comp_surface* surface, int x, int y, int width, int height);
int bridge_storage(struct wl_resource* resource, size_t old, size_t size);
int bridge_refuse_resize(struct comp_surface* surface, struct wl_shm_buffer* shm);
int bridge_allow_copy(struct comp_surface* surface, struct wl_shm_buffer* shm);
pixman_image_t* bridge_image(struct comp_surface* surface, pixman_format_code_t code, int width, int height);
int bridge_clip_damage(struct comp_surface* surface, int* x, int* y, int* width, int* height);
int bridge_budget(struct comp_surface* surface, pixman_region32_t* damage);
void bridge_merge_cache(struct comp_surface* surface);
#endif
