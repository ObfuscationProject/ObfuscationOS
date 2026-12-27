/* Real libwayland on both ends. The kernel and socket credentials are modeled. */
#define _GNU_SOURCE
#include "bridge.h"
#include "pattern.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

static unsigned wrong_uid, outside;

/* The sandbox permits socket pairs but refuses SO_PEERCRED. */
int __wrap_wl_os_socket_peercred(int fd, uid_t* uid, gid_t* gid, pid_t* pid)
{
    *uid = getuid() + wrong_uid;
    *gid = getgid();
    *pid = getpid();
    return 0;
}

#if OK_WINDOW_INPUT_METHOD_VERSION == 1
#define FIELD_ID UINT64_C(0x100000042)
static int engine[2], starts, updates, ends, edits, acks;

int __wrap_ti_socket(int listen)
{
    assert(!listen && !socketpair(AF_UNIX, SOCK_NONBLOCK | SOCK_STREAM, 0, engine));
    return engine[0];
}

int __wrap_ti_peer(int fd, pid_t* pid)
{
    assert(fd == engine[0]);
    *pid = 912;
    return 1;
}

static void preedit(void* data, struct zwp_text_input_v3* input, const char* text, int begin, int end)
{
    assert(!strcmp(text, "ni") && begin == 2 && end == 2);
}

static void inserted(void* data, struct zwp_text_input_v3* input, const char* text)
{
    assert(!strcmp(text, "one"));
    ++edits;
}

static void text_done(void* data, struct zwp_text_input_v3* input, uint32_t serial)
{
}
#endif

static unsigned item_id, item_length;
static char item[OK_WINDOW_MAX_CLIPBOARD];
static struct wl_data_device_manager* manager;
static struct bridge bridge;
static struct bridge_peer* peer;
static struct ok_window_create created;
static struct ok_window_action action;
static struct ok_window_set attributes;
static struct ok_window_present present;
static unsigned pressure, reclaimed, refuse_popup;
static unsigned windows, buffers, presents, destroyed, cursor;
static uint32_t pixels[1024];

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list ap;
    va_start(ap, op);
    switch (op)
    {
#ifdef OK_WINDOW_IOC_GET_OUTPUT
        case OK_WINDOW_IOC_GET_OUTPUT:
        {
            struct ok_window_output* o = va_arg(ap, struct ok_window_output*);
            o->width = 832;
            o->height = 612;
            break;
        }
#endif
#if OK_WINDOW_INPUT_METHOD_VERSION == 1
        case OK_WINDOW_IOC_SET_TEXT_FIELD:
        {
            struct ok_window_text_field* field = va_arg(ap, struct ok_window_text_field*);
            assert(field->window == 1 && field->size == sizeof(*field));
            if (field->action == OK_WINDOW_FIELD_BEGIN)
            {
                assert(!field->field);
                ++starts;
                field->field = FIELD_ID;
            }
            else
            {
                assert(field->field == FIELD_ID);
                if (field->action == OK_WINDOW_FIELD_UPDATE)
                {
                    assert(field->caret.width == 2 && field->caret.height == 3);
                    ++updates;
                }
                else if (field->action == OK_WINDOW_FIELD_CHECK)
                {
                    assert(field->peer_pid == 912);
                }
                else
                {
                    assert(field->action == OK_WINDOW_FIELD_END);
                    ++ends;
                }
            }
            break;
        }
        case OK_WINDOW_IOC_RETURN_KEY:
        {
            struct ok_window_return_key* key = va_arg(ap, struct ok_window_return_key*);
            assert(key->action == OK_WINDOW_KEY_DISPATCHED && key->field == FIELD_ID && key->serial == 441);
            ++acks;
            break;
        }
#endif
        case OK_WINDOW_IOC_GET_CLIPBOARD:
        {
            struct ok_window_clipboard* get = va_arg(ap, struct ok_window_clipboard*);
            assert(!get->serial && !get->item && get->size == sizeof(*get));
            get->item = item_id;
            strcpy(get->type, "text/plain");
            if (get->length)
            {
                assert(get->length >= item_length);
                memcpy((void*)(uintptr_t)get->data, item, item_length);
            }
            get->length = item_length;
            break;
        }
        case OK_WINDOW_IOC_SET_CLIPBOARD:
        {
            struct ok_window_clipboard* set = va_arg(ap, struct ok_window_clipboard*);
            assert(set->serial == 85 && set->length <= sizeof(item) && !strcmp(set->type, "text/plain"));
            item_length = set->length;
            if (item_length)
            {
                memcpy(item, (void*)(uintptr_t)set->data, item_length);
            }
            set->item = ++item_id;
            break;
        }
        case OK_WINDOW_IOC_CREATE_WINDOW:
        {
            struct ok_window_create* c = va_arg(ap, struct ok_window_create*);
            assert(c->size == sizeof(*c));
            if (windows - destroyed + outside >= OK_WINDOW_MAX_DESKTOP_WINDOWS)
            {
                va_end(ap);
                errno = ENOSPC;
                return -1;
            }
            c->window = ++windows;
            created = *c;
            break;
        }
        case OK_WINDOW_IOC_DESTROY_WINDOW:
            assert(va_arg(ap, unsigned long) <= windows);
            ++destroyed;
            break;
        case OK_WINDOW_IOC_CREATE_BUFFER:
        {
            struct ok_window_buffer* b = va_arg(ap, struct ok_window_buffer*);
            assert(b->width * b->height <= 1024);
            if (pressure && !reclaimed)
            {
                va_end(ap);
                errno = ENOSPC;
                return -1;
            }
            b->buffer = ++buffers;
            b->pitch = b->width * 4;
            b->length = 4096;
            b->offset = buffers * 4096;
            assert(!ftruncate(fd, b->offset + 4096));
            break;
        }
        case OK_WINDOW_IOC_DESTROY_BUFFER:
            ++reclaimed;
            break;
        case OK_WINDOW_IOC_SET_WINDOW:
        {
            struct ok_window_set* s = va_arg(ap, struct ok_window_set*);
            if (s->fields & OK_WINDOW_SET_CURSOR)
            {
                cursor = s->cursor;
            }
            else
            {
                attributes = *s;
            }
            break;
        }
        case OK_WINDOW_IOC_ACT:
            action = *va_arg(ap, struct ok_window_action*);
            break;
        case OK_WINDOW_IOC_PRESENT:
            present = *va_arg(ap, struct ok_window_present*);
            if (refuse_popup && present.window != 1)
            {
                va_end(ap);
                errno = refuse_popup == 2 ? EAGAIN : ENXIO;
                return -1;
            }
            assert(pread(fd, pixels, 4096, present.buffer * 4096) == 4096);
            ++presents;
            break;
        default:
            assert(0);
    }
    va_end(ap);
    return 0;
}

static struct wl_display* display;
static struct wl_compositor* compositor;
static struct wl_subcompositor* subs;
static struct wl_shm* shm;
static struct xdg_wm_base* wm;
static struct zxdg_decoration_manager_v1* decorations;
static struct wl_seat* seat;
static struct zwp_text_input_manager_v3* text;
static struct wl_surface* root;
static struct xdg_toplevel* top;
static struct xdg_surface* xdg;
static unsigned config, frames, released, closed, dismissed;

#ifdef OK_WINDOW_IOC_GET_OUTPUT
static int modes;
static struct wl_output* output;

static void mode(void* data, struct wl_output* out, uint32_t flags, int width, int height, int refresh)
{
    assert(width == 832 && height == 612);
    ++modes;
}

static void geometry(
    void* data,
    struct wl_output* out,
    int x,
    int y,
    int w,
    int h,
    int sub,
    const char* make,
    const char* model,
    int transform
)
{
}

static void scale(void* data, struct wl_output* out, int factor)
{
}

static void output_done(void* data, struct wl_output* out)
{
}
#endif
static void global(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
#define BIND(var, kind)                                                                                                \
    if (!strcmp(interface, kind##_interface.name))                                                                     \
    {                                                                                                                  \
        var = wl_registry_bind(registry, name, &kind##_interface, version);                                            \
    }
    BIND(compositor, wl_compositor)
    BIND(subs, wl_subcompositor)
    BIND(shm, wl_shm)
    BIND(wm, xdg_wm_base)
    BIND(decorations, zxdg_decoration_manager_v1)
    BIND(seat, wl_seat)
#ifdef OK_WINDOW_IOC_GET_OUTPUT
    if (!strcmp(interface, wl_output_interface.name))
    {
        static const struct wl_output_listener events =
            {.geometry = geometry, .mode = mode, .done = output_done, .scale = scale};
        output = wl_registry_bind(registry, name, &wl_output_interface, version);
        wl_output_add_listener(output, &events, NULL);
    }
#endif
    BIND(manager, wl_data_device_manager)
    BIND(text, zwp_text_input_manager_v3)
#undef BIND
    assert(strcmp(interface, "ok_shell_v1") && strcmp(interface, "zwp_virtual_keyboard_manager_v1"));
}

static void exchange(void)
{
    for (int i = 0; i < 3; ++i)
    {
        assert(wl_display_flush(display) >= 0);
        bridge_dispatch(&bridge, 0);
        struct pollfd p = {.fd = wl_display_get_fd(display), .events = POLLIN};
        if (poll(&p, 1, 0) > 0)
        {
            assert(wl_display_dispatch(display) >= 0);
        }
    }
}

static void event(unsigned type, unsigned window, unsigned serial, int a, int b, int c, int d)
{
    bridge_event(
        peer,
        &(struct ok_window_event){
            .size = sizeof(struct ok_window_event),
            .type = type,
            .window = window,
            .serial = serial,
            .values = {a, b, c, d},
            .milliseconds = 123
        }
    );
}

static void configure(void* data, struct xdg_surface* surface, uint32_t serial)
{
    config = serial;
}

static void close_top(void* data, struct xdg_toplevel* object)
{
    ++closed;
}

static void done(void* data, struct wl_callback* object, uint32_t ms)
{
    assert(ms == 123);
    ++frames;
    wl_callback_destroy(object);
}

static void release(void* data, struct wl_buffer* buffer)
{
    ++released;
}

static void popup_done(void* data, struct xdg_popup* object)
{
    ++dismissed;
}

static int offered_width, offered_height;

static void size_top(void* data, struct xdg_toplevel* object, int width, int height, struct wl_array* states)
{
    offered_width = width;
    offered_height = height;
}

static void size_popup(void* data, struct xdg_popup* object, int x, int y, int width, int height)
{
#ifdef OK_WINDOW_CREATE_GRABBED
    assert(x == 3 && y == 4);
#else
    assert(x == 2 && y == 5);
#endif
    assert(width == 7 && height == 6);
}
static const struct xdg_surface_listener xdg_listener = {.configure = configure};
static const struct xdg_toplevel_listener top_listener = {.configure = size_top, .close = close_top};
static const struct wl_callback_listener frame_listener = {.done = done};
static const struct wl_buffer_listener buffer_listener = {.release = release};
static const struct xdg_popup_listener popup_listener = {.configure = size_popup, .popup_done = popup_done};

static void frame(struct wl_surface* surface)
{
    assert(!wl_callback_add_listener(wl_surface_frame(surface), &frame_listener, NULL));
}

static void popup_test(struct wl_buffer* buffer)
{
    struct wl_surface* surface = wl_compositor_create_surface(compositor);
    struct xdg_surface* child = xdg_wm_base_get_xdg_surface(wm, surface);
    xdg_surface_add_listener(child, &xdg_listener, NULL);
    struct xdg_positioner* position = xdg_wm_base_create_positioner(wm);
    xdg_positioner_set_size(position, 8, 8);
    xdg_positioner_set_anchor_rect(position, 4, 6, 4, 6);
    struct xdg_popup* popup = xdg_surface_get_popup(child, xdg, position);
    xdg_popup_add_listener(popup, &popup_listener, NULL);
    unsigned initial = config;
    wl_surface_commit(surface);
    exchange();
    assert(created.kind == OK_WINDOW_KIND_POPUP && created.parent == 1 && created.x == 2 && created.y == 5);
    assert(config == initial && present.window == 1);
    event(OK_WINDOW_EVENT_CONFIGURE, created.window, 7, 7, 6, 3, 4);
    exchange();
    assert(config != initial);
    initial = config;
    xdg_surface_ack_configure(child, config);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_commit(surface);
    exchange();
    assert(present.window == created.window && present.serial == 7);
    event(OK_WINDOW_EVENT_CONFIGURE, created.window, 8, 7, 6, 3, 4);
    exchange();
    assert(config == initial);
    refuse_popup = 1;
    event(OK_WINDOW_EVENT_FRAME, created.window, 0, 0, 0, 0, 0);
    frame(surface);
    wl_surface_commit(surface);
    exchange();
    assert(dismissed == 1 && !peer->failed);
    refuse_popup = 0;
    event(OK_WINDOW_EVENT_DISMISSED, created.window, 0, 0, 0, 0, 0);
    exchange();
    assert(dismissed == 1 && destroyed == 1);
    wl_surface_commit(surface);
    exchange();
    assert(windows == 2);
    xdg_popup_destroy(popup);
    xdg_surface_destroy(child);
    wl_surface_destroy(surface);
    surface = wl_compositor_create_surface(compositor);
    child = xdg_wm_base_get_xdg_surface(wm, surface);
    xdg_surface_add_listener(child, &xdg_listener, NULL);
    popup = xdg_surface_get_popup(child, xdg, position);
    xdg_popup_add_listener(popup, &popup_listener, NULL);
    wl_surface_commit(surface);
    exchange();
    event(OK_WINDOW_EVENT_CONFIGURE, created.window, 9, 7, 6, 3, 4);
    exchange();
    unsigned stale = config;
    event(OK_WINDOW_EVENT_DISMISSED, created.window, 0, 0, 0, 0, 0);
    xdg_surface_ack_configure(child, stale);
    wl_surface_commit(surface);
    exchange();
    assert(dismissed == 2 && bridge.windows == 1);
    xdg_popup_destroy(popup);
    xdg_surface_destroy(child);
    wl_surface_destroy(surface);
    surface = wl_compositor_create_surface(compositor);
    child = xdg_wm_base_get_xdg_surface(wm, surface);
    xdg_surface_add_listener(child, &xdg_listener, NULL);
    popup = xdg_surface_get_popup(child, xdg, position);
    xdg_popup_add_listener(popup, &popup_listener, NULL);
    xdg_popup_grab(popup, seat, 0);
    wl_surface_commit(surface);
    exchange();
    assert(dismissed == 3 && windows == 3 && !peer->grab);
    xdg_popup_destroy(popup);
    xdg_surface_destroy(child);
    xdg_positioner_destroy(position);
    wl_surface_destroy(surface);
    exchange();
}

static void commit(struct wl_surface* surface, struct wl_buffer* buffer, int x, int y)
{
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, x, y, 1, 1);
    wl_surface_commit(surface);
}

static void decoration_mode(void* data, struct zxdg_toplevel_decoration_v1* object, uint32_t mode)
{
#ifdef OK_WINDOW_CREATE_UNDECORATED
    assert(mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
#else
    assert(mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
#endif
}

static void surfaces(struct wl_buffer* buffer, uint32_t* memory)
{
    static const struct zxdg_toplevel_decoration_v1_listener listener = {.configure = decoration_mode};
    struct zxdg_toplevel_decoration_v1* decoration =
        zxdg_decoration_manager_v1_get_toplevel_decoration(decorations, top);
    zxdg_toplevel_decoration_v1_add_listener(decoration, &listener, NULL);
    zxdg_toplevel_decoration_v1_set_mode(decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    xdg_toplevel_set_title(top, "one");
    xdg_toplevel_set_app_id(top, "app");
    xdg_toplevel_set_min_size(top, 4, 3);
    xdg_surface_set_window_geometry(xdg, 1, 2, 6, 5);
    wl_surface_commit(root);
    exchange();
    assert(config && !windows);
    xdg_surface_ack_configure(xdg, config);
    frame(root);
    commit(root, buffer, 0, 0);
    exchange();
#ifdef OK_WINDOW_CREATE_UNDECORATED
    assert(created.flags == OK_WINDOW_CREATE_UNDECORATED);
#endif
    assert(windows == 1 && created.width == 6 && created.height == 5 && presents == 1 && !present.serial);
    assert(
        !strcmp(attributes.title, "one") && !strcmp(attributes.application, "app") && attributes.minimum_height == 3
    );
    assert(released == 1 && !frames && pixels[0] == 0xff000011);
    unsigned old = present.buffer;
    event(OK_WINDOW_EVENT_CONFIGURE, 1, 25, 16, 12, 0, 0);
    exchange();
    unsigned first = config;
    event(OK_WINDOW_EVENT_CONFIGURE, 1, 26, 17, 11, 0, 0);
    exchange();
    assert(first != config);
    xdg_surface_ack_configure(xdg, first);
    memory[17] = 535;
    memory[18] = 999;
    frame(root);
    commit(root, buffer, 1, 2);
    exchange();
    assert(released == 2 && presents == 1 && !frames);
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
    exchange();
    assert(
        frames == 1 && presents == 2 && present.serial == 25 && pixels[0] == (0xff000000 | 535)
        && pixels[1] == 0xff000012
    );
    assert(present.damage_count == 1 && present.damage[0].x == 0 && present.damage[0].width == 1);
    event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0, old, 0, 0, 0);
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
    xdg_surface_ack_configure(xdg, config);
    frame(root);
    wl_surface_commit(root);
    exchange();
    assert(frames == 2 && present.serial == 26);
    event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0, 2, 0, 0, 0);
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
    exchange();
    assert(frames == 3);
    unsigned before = presents;
    unsigned prior = config;
    xdg_toplevel_unset_maximized(top);
    exchange();
    assert(config != prior);
    xdg_surface_ack_configure(xdg, config);
    xdg_toplevel_set_min_size(top, 5, 4);
    xdg_toplevel_set_max_size(top, 10000, 30);
    exchange();
    assert(attributes.minimum_width == 4);
    wl_surface_commit(root);
    exchange();
    assert(attributes.minimum_width == 5 && attributes.maximum_height == 30 && !attributes.maximum_width);
    xdg_toplevel_set_title(top, "two");
    exchange();
    assert(!strcmp(attributes.title, "two") && presents == before);
    zxdg_toplevel_decoration_v1_destroy(decoration);
    zxdg_decoration_manager_v1_destroy(decorations);
    exchange();
    assert(presents == before);
}

static void child_frame(unsigned* previous)
{
    assert(present.window == 1 && present.buffer != *previous);
    event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0, *previous, 0, 0, 0);
    *previous = present.buffer;
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
}

static void child_order(struct wl_shm_pool* pool, uint32_t* memory)
{
    struct wl_buffer* first = wl_shm_pool_create_buffer(pool, 512, 1, 1, 4, WL_SHM_FORMAT_XRGB8888);
    struct wl_buffer* second = wl_shm_pool_create_buffer(pool, 516, 1, 1, 4, WL_SHM_FORMAT_XRGB8888);
    struct wl_surface* a = wl_compositor_create_surface(compositor);
    struct wl_surface* b = wl_compositor_create_surface(compositor);
    struct wl_subsurface* one = wl_subcompositor_get_subsurface(subs, a, root);
    struct wl_subsurface* two = wl_subcompositor_get_subsurface(subs, b, root);
    wl_subsurface_set_position(one, 1, 2);
    wl_subsurface_set_position(two, 1, 2);
    unsigned last = present.buffer;
    memory[128] = 1;
    memory[129] = 2;
    commit(a, first, 0, 0);
    commit(b, second, 0, 0);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000002);
    struct comp_surface* tree = wl_container_of(peer->session.stack.next, tree, stack_link);
    struct comp_surface* hit = comp_tree_at(tree, 1, 2);
    assert(hit && hit != tree);
    struct wl_region* region = wl_compositor_create_region(compositor);
    wl_region_add(region, 0, 0, 5, 5);
    wl_region_subtract(region, -1, -1, 2, 2);
    wl_surface_set_input_region(b, region);
    wl_region_add(region, 0, 0, 1, 1);
    wl_region_destroy(region);
    wl_surface_commit(b);
    exchange();
    assert(comp_tree_at(tree, 1, 2) == hit);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(comp_tree_at(tree, 1, 2) != hit);
    unsigned before = presents;
    wl_subsurface_place_above(one, b);
    exchange();
    assert(presents == before);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000001);
    memory[128] = 3;
    memory[129] = 4;
    commit(a, first, 0, 0);
    commit(b, second, 0, 0);
    wl_subsurface_set_desync(two);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000001);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000003);
    wl_subsurface_place_below(one, root);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000004);
    wl_subsurface_place_above(one, root);
    wl_subsurface_destroy(two);
    wl_surface_destroy(b);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000003);
    struct wl_surface* g = wl_compositor_create_surface(compositor);
    struct wl_subsurface* grand = wl_subcompositor_get_subsurface(subs, g, a);
    memory[129] = 9;
    frame(g);
    commit(g, second, 0, 0);
    unsigned shown = frames;
    wl_surface_commit(root);
    exchange();
    assert(present.buffer == last && frames == shown);
    wl_surface_commit(a);
    exchange();
    memory[129] = 10;
    wl_subsurface_set_position(grand, 1, 0);
    commit(g, second, 0, 0);
    wl_surface_commit(root);
    exchange();
    child_frame(&last);
    assert(pixels[0] == 0xff000009);
    wl_surface_commit(a);
    wl_surface_commit(root);
    exchange();
    assert(frames == shown + 1);
    child_frame(&last);
    assert(pixels[0] == 0xff000003 && pixels[1] == 0xff00000a);
    wl_subsurface_destroy(grand);
    wl_surface_destroy(g);
    wl_subsurface_destroy(one);
    wl_surface_destroy(a);
    wl_buffer_destroy(first);
    wl_buffer_destroy(second);
    exchange();
    child_frame(&last);
}

static void random_commits(struct wl_shm_pool* pool, struct wl_buffer* buffer, uint32_t* memory)
{
    struct wl_buffer* small = wl_shm_pool_create_buffer(pool, 256, 3, 3, 12, WL_SHM_FORMAT_XRGB8888);
    struct wl_surface* child = wl_compositor_create_surface(compositor);
    struct wl_subsurface* sub = wl_subcompositor_get_subsurface(subs, child, root);
    uint32_t base[64], tile[9];
    for (unsigned i = 0; i < 64; ++i)
    {
        base[i] = i;
    }
    base[17] = 535;
    memcpy(tile, memory + 64, sizeof(tile));
    unsigned seed = 9743;
    unsigned last = present.buffer;
    int dx = 2, dy = 2;
    for (int i = 0; i < 1000; ++i)
    {
        seed = seed * 1664525 + 1013904223;
        if (!i || seed % 4 == 0)
        {
            dx = (int)(seed >> 8) % 8 - 1;
            dy = (int)(seed >> 16) % 7;
            wl_subsurface_set_position(sub, dx, dy);
        }
        unsigned at = seed % 9;
        if (i)
        {
            memset(memory + 64, 0xcc, sizeof(tile));
        }
        tile[at] = memory[64 + at] = seed & 0xffffff;
        commit(child, small, at % 3, at / 3);
        unsigned before = presents;
        exchange();
        assert(presents == before);
        at = (seed >> 16) % 64;
        memset(memory, 0xaa, sizeof(base));
        base[at] = memory[at] = (seed >> 8);
        commit(root, buffer, at % 8, at / 8);
        exchange();
        if (presents != before)
        {
            assert(presents == before + 1 && present.window == 1 && present.buffer != last);
            event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0, last, 0, 0, 0);
            last = present.buffer;
            event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
        }
        for (int y = 2; y < 7; ++y)
        {
            for (int x = 1; x < 7; ++x)
            {
                uint32_t want =
                    x >= dx && x < dx + 3 && y >= dy && y < dy + 3 ? tile[(y - dy) * 3 + x - dx] : base[y * 8 + x];
                assert(pixels[(y - 2) * 6 + x - 1] == (0xff000000 | want));
            }
        }
    }
    wl_subsurface_destroy(sub);
    wl_surface_destroy(child);
    wl_buffer_destroy(small);
    exchange();
}

static unsigned enters, leaves, keys, masks, buttons, enter_serial, button_serial, axes, keymaps, repeats;

static void keymap(void* data, struct wl_keyboard* keyboard, unsigned format, int fd, unsigned size)
{
    assert(format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1);
    char* map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    assert(map != MAP_FAILED);
    struct xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    struct xkb_keymap* layout =
        xkb_keymap_new_from_string(context, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    assert(layout);
    ++keymaps;
    xkb_keymap_unref(layout);
    xkb_context_unref(context);
    munmap(map, size);
    close(fd);
}

static void key(void* data, struct wl_keyboard* keyboard, unsigned serial, unsigned time, unsigned code, unsigned state)
{
    assert(code == 30 && state == 1 && time == 123 && masks);
    ++keys;
}

static void masks_changed(
    void* data,
    struct wl_keyboard* keyboard,
    unsigned serial,
    unsigned down,
    unsigned latched,
    unsigned locked,
    unsigned group
)
{
    masks = down;
}

static void repeat(void* data, struct wl_keyboard* keyboard, int rate, int delay)
{
    assert(rate == 25 && delay == 400);
    ++repeats;
}

static struct wl_surface* pointer_child;

static void enter(
    void* data,
    struct wl_pointer* pointer,
    unsigned serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y
)
{
    if (pointer_child)
    {
        assert(surface == pointer_child && !x && !y);
    }
    else
    {
        assert(surface == root && wl_fixed_to_int(x) == 3 && wl_fixed_to_int(y) == 4);
    }
    enter_serial = serial;
}

static void pointer_button(
    void* data,
    struct wl_pointer* pointer,
    unsigned serial,
    unsigned time,
    unsigned code,
    unsigned state
)
{
    assert(code == 272);
    button_serial = serial;
    ++buttons;
}

static void axis(void* data, struct wl_pointer* pointer, unsigned time, unsigned which, wl_fixed_t value)
{
    assert(wl_fixed_to_int(value) == (which == WL_POINTER_AXIS_VERTICAL_SCROLL ? -20 : 10));
    ++axes;
}

static void text_enter(void* data, struct zwp_text_input_v3* input, struct wl_surface* surface)
{
    assert(surface == root);
    ++enters;
}

static void text_leave(void* data, struct zwp_text_input_v3* input, struct wl_surface* surface)
{
    assert(surface == root);
    ++leaves;
}

static void key_enter(void* data, struct wl_keyboard* k, unsigned s, struct wl_surface* surface, struct wl_array* held)
{
    if (data)
    {
        assert(held->size == sizeof(uint32_t) && *(uint32_t*)held->data == 30);
    }
    else
    {
        assert(!held->size);
    }
}

static void key_leave(void* data, struct wl_keyboard* k, unsigned s, struct wl_surface* surface)
{
}

static void pointer_leave(void* data, struct wl_pointer* p, unsigned s, struct wl_surface* surface)
{
}

static void motion(void* data, struct wl_pointer* p, unsigned time, wl_fixed_t x, wl_fixed_t y)
{
}

static void pointer_frame(void* data, struct wl_pointer* p)
{
}

static struct wl_data_offer* offer;
static int writer = -1;
static unsigned cancelled, offers;

static void type_offered(void* data, struct wl_data_offer* item, const char* type)
{
    assert(!strcmp(type, "text/plain"));
    ++offers;
}

static void data_offer(void* data, struct wl_data_device* device, struct wl_data_offer* item)
{
    static const struct wl_data_offer_listener listener = {.offer = type_offered};
    wl_data_offer_add_listener(item, &listener, NULL);
}

static void selection(void* data, struct wl_data_device* device, struct wl_data_offer* item)
{
    if (offer)
    {
        wl_data_offer_destroy(offer);
    }
    offer = item;
}

static void send_item(void* data, struct wl_data_source* source, const char* type, int fd)
{
    assert(!strcmp(type, "text/plain") && writer < 0);
    writer = fd;
}

static void cancelled_item(void* data, struct wl_data_source* source)
{
    ++cancelled;
}

static struct wl_data_source* select_item(struct wl_data_device* device, unsigned serial)
{
    static const struct wl_data_source_listener listener = {.send = send_item, .cancelled = cancelled_item};
    struct wl_data_source* source = wl_data_device_manager_create_data_source(manager);
    wl_data_source_add_listener(source, &listener, NULL);
    wl_data_source_offer(source, "invalid type");
    wl_data_source_offer(source, "text/plain");
    wl_data_device_set_selection(device, source, serial);
    exchange();
    return source;
}

static int receive(void)
{
    int fds[2];
    assert(offer && !pipe2(fds, O_CLOEXEC | O_NONBLOCK));
    wl_data_offer_receive(offer, "text/plain", fds[1]);
    close(fds[1]);
    exchange();
    return fds[0];
}

static void clipboard_test(void)
{
    static const struct wl_data_device_listener listener = {.data_offer = data_offer, .selection = selection};
    struct wl_data_device* device = wl_data_device_manager_get_data_device(manager, seat);
    wl_data_device_add_listener(device, &listener, NULL);
    exchange();
    event(OK_WINDOW_EVENT_BUTTON, 1, 85, 272, 1, 2, 2);
    exchange();
    struct wl_data_source* source = select_item(device, button_serial - 1);
    assert(writer == -1 && cancelled == 1);
    wl_data_source_destroy(source);
    source = select_item(device, button_serial);
    assert(writer >= 0 && !offer && peer->bytes > OK_WINDOW_MAX_CLIPBOARD);
    assert(write(writer, "hello", 5) == 5);
    close(writer);
    writer = -1;
    exchange();
    assert(offer && offers == 1 && item_length == 5 && !memcmp(item, "hello", 5));
    wl_data_source_destroy(source);
    exchange();
    char bytes[12];
    int reader = receive();
    assert(read(reader, bytes, 12) == 5 && !memcmp(bytes, "hello", 5));
    close(reader);
    memcpy(item, "native", 6);
    item_length = 6;
    ++item_id;
    reader = receive();
    assert(!read(reader, bytes, 12));
    close(reader);
    event(OK_WINDOW_EVENT_CLIPBOARD, 0, 0, 0, 0, 0, 0);
    exchange();
    reader = receive();
    assert(read(reader, bytes, 12) == 6 && !memcmp(bytes, "native", 6));
    close(reader);
    source = select_item(device, button_serial);
    assert(writer >= 0);
    uint32_t start = peer->clipboard.read.started;
    assert(clipboard_timeout(peer, start + 4999) == 1 && clipboard_timeout(peer, start + 5000) == -1);
    exchange();
    assert(cancelled == 2 && item_length == 6);
    wl_data_source_destroy(source);
    close(writer);
    writer = -1;
    source = select_item(device, button_serial);
    assert(writer >= 0);
    char block[4096] = {0};
    for (unsigned i = 0; i < OK_WINDOW_MAX_CLIPBOARD / sizeof(block); ++i)
    {
        assert(write(writer, block, sizeof(block)) == sizeof(block));
        exchange();
    }
    assert(write(writer, "!", 1) == 1);
    close(writer);
    writer = -1;
    exchange();
    assert(cancelled == 3 && item_length == 6);
    wl_data_source_destroy(source);
    source = select_item(device, button_serial);
    assert(write(writer, "late", 4) == 4);
    exchange();
    peer->clipboard.read.started = comp_now_ms() - 5000;
    close(writer);
    writer = -1;
    exchange();
    assert(cancelled == 4 && item_length == 6);
    wl_data_source_destroy(source);
    event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0, 0, 0);
    exchange();
    reader = receive();
    assert(!read(reader, bytes, 12));
    close(reader);
    wl_data_offer_destroy(offer);
    offer = NULL;
    wl_data_device_release(device);
    wl_data_device_manager_destroy(manager);
    exchange();
}

static void input_test(struct wl_buffer* buffer)
{
    static const struct wl_keyboard_listener keyboard_listener = {
        .keymap = keymap,
        .enter = key_enter,
        .leave = key_leave,
        .key = key,
        .modifiers = masks_changed,
        .repeat_info = repeat
    };
    static const struct wl_pointer_listener pointer_listener = {
        .enter = enter,
        .leave = pointer_leave,
        .motion = motion,
        .axis = axis,
        .frame = pointer_frame,
        .button = pointer_button
    };
    static const struct zwp_text_input_v3_listener text_listener = {
        .enter = text_enter,
        .leave = text_leave,
#if OK_WINDOW_INPUT_METHOD_VERSION == 1
        .preedit_string = preedit,
        .commit_string = inserted,
        .done = text_done
#endif
    };
    struct wl_keyboard* keyboard = wl_seat_get_keyboard(seat);
    struct wl_pointer* pointer = wl_seat_get_pointer(seat);
    struct zwp_text_input_v3* input = zwp_text_input_manager_v3_get_text_input(text, seat);
    wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
    wl_pointer_add_listener(pointer, &pointer_listener, NULL);
    zwp_text_input_v3_add_listener(input, &text_listener, NULL);
    exchange();
    event(OK_WINDOW_EVENT_FOCUS, 1, 0, 1, 0, 0, 0);
    event(OK_WINDOW_EVENT_POINTER, 1, 0, 2, 2, 1, 0);
    exchange();
    assert(keymaps == 1 && repeats == 1 && enters == 1 && enter_serial);
    wl_pointer_set_cursor(pointer, enter_serial - 1, NULL, 0, 0);
    exchange();
    assert(cursor == OK_WINDOW_CURSOR_ARROW);
    wl_pointer_set_cursor(pointer, enter_serial, NULL, 0, 0);
    zwp_text_input_v3_enable(input);
    zwp_text_input_v3_commit(input);
    exchange();
    assert(cursor == OK_WINDOW_CURSOR_HIDDEN);
#if OK_WINDOW_INPUT_METHOD_VERSION == 1
    struct bridge_edit proposal = {.commit = "one", .preedit = "ni"};
    struct bridge_tag* tag = &proposal.tag;
    assert(starts == 1);
    assert(peer->field.id == FIELD_ID);
    assert(read(engine[1], tag, sizeof(*tag)) == sizeof(*tag));
    assert(tag->field == FIELD_ID && tag->window == 1 && !tag->serial && tag->version == 2);
    zwp_text_input_v3_set_cursor_rectangle(input, 4, 5, 2, 3);
    zwp_text_input_v3_commit(input);
    exchange();
    assert(updates == 1);
    tag->sequence = 1;
    tag->serial = 441;
    tag->size = sizeof(proposal);
    assert(write(engine[1], &proposal, sizeof(proposal)) == sizeof(proposal));
    exchange();
    assert(!edits && read(engine[1], tag, sizeof(*tag)) == sizeof(*tag) && tag->serial == 441);
    gui_native_wire decision = {
        .size = sizeof(decision),
        .type = OK_WINDOW_EVENT_KEY_CONSUMED,
        .window = 1,
        .serial = 441,
        .field = FIELD_ID,
        .values = {0, 0, OK_WINDOW_KEY_CONSUME}
    };
    bridge_text_event(peer, &decision);
    exchange();
    assert(edits == 1 && acks == 1);
    zwp_text_input_v3_set_content_type(input, 0, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD);
    zwp_text_input_v3_commit(input);
    exchange();
    bridge_text_event(peer, &decision);
    exchange();
    assert(ends == 1 && !peer->field.id && edits == 1 && acks == 1);
    close(engine[1]);
#endif
    struct wl_surface* bitmap = wl_compositor_create_surface(compositor);
    wl_pointer_set_cursor(pointer, enter_serial, bitmap, 1, 1);
    commit(bitmap, buffer, 0, 0);
    exchange();
    assert(cursor == OK_WINDOW_CURSOR_ARROW);
    wl_pointer_set_cursor(pointer, enter_serial, NULL, 0, 0);
    frame(bitmap);
    wl_surface_commit(bitmap);
    exchange();
    struct comp_surface* cursor_surface;
    int pending = 0;
    wl_list_for_each(cursor_surface, &peer->server.surfaces, link) if (cursor_surface->role == COMP_ROLE_CURSOR)
        pending = !wl_list_empty(&cursor_surface->frames);
    assert(pending);
    wl_surface_destroy(bitmap);
    bridge_event(
        peer,
        &(struct ok_window_event){
            .type = OK_WINDOW_EVENT_KEY,
            .window = 1,
            .serial = 71,
            .values = {30, 1},
            .modifiers = OK_WINDOW_MODIFIER_SHIFT,
            .milliseconds = 123
        }
    );
    event(OK_WINDOW_EVENT_WHEEL, 1, 0, 2, 1, 2, 2);
    event(OK_WINDOW_EVENT_BUTTON, 1, 72, 272, 1, 2, 2);
    exchange();
    assert(keys == 1 && !masks && buttons == 1 && axes == 2);
    struct wl_keyboard* second = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(second, &keyboard_listener, second);
    exchange();
    assert(keymaps == 2);
    wl_keyboard_release(second);
    wl_keyboard_release(keyboard);
    exchange();
    assert(wl_list_empty(&peer->server.seat.keyboards));
    event(OK_WINDOW_EVENT_KEY, 1, 71, 30, 0, 0, 0);
    keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
    exchange();
    assert(keymaps == 3);
    xdg_toplevel_move(top, seat, button_serial + 1);
    exchange();
    assert(!action.action);
    xdg_toplevel_resize(top, seat, button_serial, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT);
    exchange();
    assert(
        action.serial == 72 && action.edges == (OK_WINDOW_EDGE_LEFT | OK_WINDOW_EDGE_BOTTOM)
        && cursor == OK_WINDOW_CURSOR_ARROW
    );
    event(OK_WINDOW_EVENT_SYNC_LOST, 1, 0, 0, 0, 0, 0);
    event(OK_WINDOW_EVENT_KEY, 1, 71, 30, 0, 0, 0);
    event(OK_WINDOW_EVENT_BUTTON, 1, 72, 272, 0, 2, 2);
    exchange();
    assert(keys == 1 && buttons == 1 && enters == 2 && leaves == 1 && !masks);
    clipboard_test();
    event(OK_WINDOW_EVENT_SYNC_LOST, 0, 0, 0, 0, 0, 0);
    pointer_child = wl_compositor_create_surface(compositor);
    struct wl_subsurface* sub = wl_subcompositor_get_subsurface(subs, pointer_child, root);
    wl_subsurface_set_position(sub, 3, 4);
    commit(pointer_child, buffer, 0, 0);
    wl_surface_commit(root);
    exchange();
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
    exchange();
    unsigned before = buttons;
    event(OK_WINDOW_EVENT_BUTTON, 1, 86, 272, 1, 2, 2);
    exchange();
    assert(buttons == before + 1);
    struct comp_surface* shown = wl_container_of(peer->session.stack.next, shown, stack_link);
    shown->xdg->native.window->picture.native.waiting = 1;
    wl_subsurface_destroy(sub);
    wl_surface_destroy(pointer_child);
    pointer_child = NULL;
    exchange();
    event(OK_WINDOW_EVENT_BUTTON, 1, 86, 272, 0, 2, 2);
    exchange();
    assert(buttons == before + 1 && !peer->server.seat.buttons_down);
    event(OK_WINDOW_EVENT_BUTTON, 1, 89, 272, 1, 2, 2);
    event(OK_WINDOW_EVENT_BUTTON, 1, 89, 272, 0, 2, 2);
    exchange();
    assert(buttons == before + 1 && !peer->server.seat.pointer_focus);
    event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0, shown->xdg->native.window->picture.native.busy[0], 0, 0, 0);
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
    exchange();
    event(OK_WINDOW_EVENT_BUTTON, 1, 87, 272, 1, 2, 2);
    event(OK_WINDOW_EVENT_BUTTON, 1, 86, 273, 0, -1, 2);
    assert(peer->server.seat.buttons_down == 1 && peer->press == 87);
    event(OK_WINDOW_EVENT_POINTER, 1, 0, -5, 2, 0, 0);
    assert(peer->server.seat.button_grab && wl_fixed_to_int(peer->server.seat.pointer_x) == -4);
    event(OK_WINDOW_EVENT_BUTTON, 1, 87, 272, 0, -1, 2);
    exchange();
    assert(buttons == before + 3 && !peer->server.seat.buttons_down && !peer->pointer_root && !peer->press);
#ifdef OK_WINDOW_RELEASE_CANCELLED
    event(OK_WINDOW_EVENT_BUTTON, 1, 88, 272, 1, 2, 2);
    bridge_event(
        peer,
        &(struct ok_window_event){
            .size = sizeof(struct ok_window_event),
            .type = OK_WINDOW_EVENT_BUTTON,
            .window = 1,
            .serial = 88,
            .values = {272, 0, 2, 2},
            .flags = OK_WINDOW_RELEASE_CANCELLED
        }
    );
    exchange();
    assert(buttons == before + 4 && !peer->server.seat.buttons_down && !peer->pointer_root && !peer->press);
#endif
    wl_pointer_release(pointer);
    wl_keyboard_release(keyboard);
    zwp_text_input_v3_destroy(input);
    exchange();
    event(OK_WINDOW_EVENT_FOCUS, 1, 0, 1, 0, 0, 0);
    event(OK_WINDOW_EVENT_KEY, 1, 87, 30, 1, 0, 0);
    assert(!peer->press);
    event(OK_WINDOW_EVENT_BUTTON, 1, 88, 272, 1, 2, 2);
    assert(!peer->press && !peer->server.seat.buttons_down);
    event(OK_WINDOW_EVENT_FOCUS, 1, 0, 0, 0, 0, 0);
    exchange();
}

static int socket_peer(void)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    peer = bridge_add(&bridge, pair[0], memfd_create("windows", MFD_CLOEXEC));
    return pair[1];
}

static void drop_globals(struct wl_registry* registry)
{
    wl_proxy_destroy((struct wl_proxy*)decorations);
    wl_proxy_destroy((struct wl_proxy*)manager);
    wl_proxy_destroy((struct wl_proxy*)text);
    wl_proxy_destroy((struct wl_proxy*)seat);
    wl_proxy_destroy((struct wl_proxy*)wm);
    wl_proxy_destroy((struct wl_proxy*)compositor);
    wl_proxy_destroy((struct wl_proxy*)subs);
    wl_proxy_destroy((struct wl_proxy*)shm);
    wl_proxy_destroy((struct wl_proxy*)registry);
}

static void refuse_resize(int width, int height, size_t pressure)
{
    struct comp_surface* s = wl_container_of(peer->session.stack.next, s, stack_link);
    struct bridge_window* w = s->xdg->native.window;
    pixman_image_t* image = s->image;
    int old_width = w->picture.native.displayed_width, old_height = w->picture.native.displayed_height;
    unsigned releases = released, prior = config;
    size_t bytes = peer->bytes;
    assert(bridge_reserve(peer, pressure));
    event(OK_WINDOW_EVENT_CONFIGURE, 1, 29, width, height, 0, 0);
    exchange();
    assert(config != prior && offered_width == old_width && offered_height == old_height);
    xdg_surface_ack_configure(xdg, config);
    int file = memfd_create("resize", MFD_CLOEXEC);
    int size = width * height * 4;
    assert(file >= 0 && !ftruncate(file, size));
    struct wl_shm_pool* pool = wl_shm_create_pool(shm, file, size);
    close(file);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(buffer, &buffer_listener, NULL);
    xdg_surface_set_window_geometry(xdg, 0, 0, width, height);
    wl_surface_set_input_region(root, NULL);
    commit(root, buffer, 0, 0);
    exchange();
    assert(released == releases + 1 && s->image == image && s->width == 8 && s->height == 8);
    assert(!s->input_pending && !s->xdg->native.pending.width && s->xdg->native.geometry.x == 1);
    assert(w->picture.native.displayed_width == old_width && w->picture.native.displayed_height == old_height);
    assert(!peer->failed && peer->bytes == bytes + pressure);
    bridge_refund(peer, pressure);
    wl_buffer_destroy(buffer);
    wl_shm_pool_destroy(pool);
}

static void merge_work(void)
{
    struct comp_surface surface = {.server = &peer->server, .width = 8, .height = 8};
    surface.image = pixman_image_create_bits(PIXMAN_a8r8g8b8, 8, 8, NULL, 0);
    surface.cached_image = pixman_image_create_bits(PIXMAN_a8r8g8b8, 8, 8, NULL, 0);
    pixman_region32_init_rect(&surface.cached_damage, 1, 1, 2, 3);
    pixman_region32_union_rect(&surface.cached_damage, &surface.cached_damage, 5, 2, 1, 1);
    size_t before = peer->copied;
    bridge_merge_cache(&surface);
    assert(peer->copied == before + 7 * 4 && surface.cached_image == surface.image);
    pixman_region32_fini(&surface.cached_damage);
    pixman_image_unref(surface.image);
}

static void region_storage(void)
{
    size_t base = peer->bytes, total = bridge.bytes;
    struct wl_surface* parent = wl_compositor_create_surface(compositor);
    struct wl_surface* leaf = wl_compositor_create_surface(compositor);
    struct wl_subsurface* outer = wl_subcompositor_get_subsurface(subs, parent, root);
    struct wl_subsurface* inner = wl_subcompositor_get_subsurface(subs, leaf, parent);
    struct wl_region* region = wl_compositor_create_region(compositor);
    exchange();
    assert(peer->bytes == base + sizeof(pixman_region32_t));
    for (int i = 0; i < 100; ++i)
    {
        wl_region_add(region, i * 2, 0, 1, 1);
    }
    exchange();
    size_t region_bytes = peer->bytes - base;
    assert(region_bytes >= sizeof(pixman_region32_t) + 100 * sizeof(pixman_box32_t));
    for (int i = 0; i < 80; ++i)
    {
        wl_surface_set_input_region(leaf, region);
        wl_surface_commit(leaf);
    }
    exchange();
    size_t first = peer->bytes;
    assert(first > base + region_bytes + 100 * sizeof(pixman_box32_t));
    wl_surface_commit(parent);
    wl_surface_set_input_region(leaf, region);
    wl_surface_commit(leaf);
    exchange();
    assert(peer->bytes > first + 100 * sizeof(pixman_box32_t));
    assert(bridge.bytes - total == peer->bytes - base);
    wl_surface_commit(root);
    exchange();
    assert(peer->bytes == first + 100 * sizeof(pixman_box32_t) + sizeof(pixman_region32_data_t));
    wl_subsurface_destroy(inner);
    wl_surface_destroy(leaf);
    wl_surface_destroy(parent);
    wl_subsurface_destroy(outer);
    wl_region_destroy(region);
    exchange();
    assert(peer->bytes == base && bridge.bytes == total);
}

static void rejected_requests(int flood)
{
    int fd = socket_peer();
    assert(peer);
    display = wl_display_connect_to_fd(fd);
    static const struct wl_registry_listener listener = {.global = global};
    struct wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listener, NULL);
    exchange();
    root = wl_compositor_create_surface(compositor);
    xdg = xdg_wm_base_get_xdg_surface(wm, root);
    xdg_surface_add_listener(xdg, &xdg_listener, NULL);
    top = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(top, &top_listener, NULL);
    wl_surface_commit(root);
    exchange();
    struct bridge_peer a = {.bridge = &bridge}, b = {.bridge = &bridge};
    if (flood == 2)
    {
        assert(bridge_reserve(&a, 8u << 20) && bridge_reserve(&b, (4u << 20) - 64));
        struct wl_region* region = wl_compositor_create_region(compositor);
        for (int i = 0; i < 32; ++i)
        {
            wl_region_add(region, 2 * i, 1, 1, 1);
        }
        wl_region_destroy(region);
    }
    else if (flood)
    {
        for (int i = 0; i < 1024; ++i)
        {
            wl_callback_destroy(wl_surface_frame(root));
        }
    }
    else
    {
        xdg_surface_ack_configure(xdg, config);
        xdg_surface_ack_configure(xdg, config);
    }
    assert(wl_display_flush(display) >= 0);
    for (int i = 0; i < 8; ++i)
    {
        bridge_dispatch(&bridge, 0);
    }
    assert(wl_list_empty(&bridge.peers));
    assert(bridge.bytes == a.bytes + b.bytes);
    bridge_refund(&a, a.bytes);
    bridge_refund(&b, b.bytes);
    wl_proxy_destroy((struct wl_proxy*)top);
    wl_proxy_destroy((struct wl_proxy*)xdg);
    wl_proxy_destroy((struct wl_proxy*)root);
    drop_globals(registry);
    wl_display_disconnect(display);
}

/* Keep the connection alive without reading any more replies. */
static struct wl_display* fill(unsigned count, int refused)
{
    int fd = socket_peer();
    assert(peer);
    display = wl_display_connect_to_fd(fd);
    static const struct wl_registry_listener listener = {.global = global};
    struct wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listener, NULL);
    exchange();
    int file = memfd_create("pixel", MFD_CLOEXEC);
    assert(file >= 0 && !ftruncate(file, 4096));
    struct wl_shm_pool* pool = wl_shm_create_pool(shm, file, 4096);
    close(file);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_XRGB8888);
    for (unsigned i = 0; i < count; ++i)
    {
        root = wl_compositor_create_surface(compositor);
        xdg = xdg_wm_base_get_xdg_surface(wm, root);
        xdg_surface_add_listener(xdg, &xdg_listener, NULL);
        top = xdg_surface_get_toplevel(xdg);
        xdg_toplevel_add_listener(top, &top_listener, NULL);
        wl_surface_commit(root);
        exchange();
        xdg_surface_ack_configure(xdg, config);
        commit(root, buffer, 0, 0);
        assert(wl_display_flush(display) >= 0);
        bridge_dispatch(&bridge, 0);
        if (i + 1 < count || !refused)
        {
            assert(peer->windows == i + 1);
        }
        wl_proxy_destroy((struct wl_proxy*)top);
        wl_proxy_destroy((struct wl_proxy*)xdg);
        wl_proxy_destroy((struct wl_proxy*)root);
    }
    wl_proxy_destroy((struct wl_proxy*)buffer);
    wl_proxy_destroy((struct wl_proxy*)pool);
    drop_globals(registry);
    return display;
}

static void expect_limit_error(struct wl_display* client)
{
    while (!wl_display_get_error(client))
    {
        struct pollfd p = {.fd = wl_display_get_fd(client), .events = POLLIN};
        assert(poll(&p, 1, 1000) > 0);
        wl_display_dispatch(client);
    }
    assert(wl_display_get_error(client) == EPROTO);
    assert(wl_display_get_protocol_error(client, NULL, NULL) == WL_DISPLAY_ERROR_IMPLEMENTATION);
    wl_display_disconnect(client);
}

static void admission(void)
{
    assert(!bridge_number(NULL) && !bridge_number("") && !bridge_number("-1") && !bridge_number("10a"));
    assert(bridge_number("4294967295") == UINT32_MAX && !bridge_number("4294967296"));
    wrong_uid = 1;
    int fd = socket_peer();
    assert(!peer);
    close(fd);
    wrong_uid = 0;
    rejected_requests(0);
    rejected_requests(1);
    rejected_requests(2);
    expect_limit_error(fill(65, 1));
    assert(!bridge.windows && wl_list_empty(&bridge.peers));
    struct wl_display* a = fill(64, 0);
    struct comp_surface* idle = wl_container_of(peer->session.stack.next, idle, stack_link);
    struct picture* picture = &idle->xdg->native.window->picture;
    event(OK_WINDOW_EVENT_FRAME, picture->native.window, 0, 0, 0, 0, 0);
    unsigned old = picture->native.busy[0];
    picture_damage(picture, (gui_rect){0, 0, 1, 1});
    bridge_dispatch(&bridge, 0);
    event(OK_WINDOW_EVENT_BUFFER_RELEASED, picture->native.window, 0, old, 0, 0, 0);
    assert(bridge_picture_room(&bridge, NULL, (gui_rect){0, 0, 800, 600}));
    assert(!bridge_picture_room(&bridge, NULL, (gui_rect){0, 0, 1024, 1024}));
    assert(!bridge_picture_room(&bridge, NULL, (gui_rect){0, 0, 1024, 990}));
    pressure = 1;
    reclaimed = 0;
    struct wl_display* b = fill(64, 0);
    assert(reclaimed == 1 && !picture->slots[0].image && !picture->native.age[0].valid && picture->native.busy[1]);
    pressure = 0;
    assert(bridge.windows == 128);
    expect_limit_error(fill(1, 1));
    assert(bridge.windows == 128 && wl_list_length(&bridge.peers) == 2);
    wl_display_disconnect(a);
    bridge_dispatch(&bridge, 0);
    assert(bridge.windows == 64);
    outside = 192;
    wl_display_disconnect(fill(1, 1));
    assert(bridge.windows == 64 && wl_list_length(&bridge.peers) == 1);
    outside = 0;
    wl_display_disconnect(b);
    bridge_dispatch(&bridge, 0);
    assert(!bridge.windows && destroyed == windows);
    display = fill(1, 0);
    for (int i = 0; i < 65; ++i)
    {
        event(OK_WINDOW_EVENT_CONFIGURE, windows, i + 1, 1, 1, 0, 0);
    }
    bridge_dispatch(&bridge, 0);
    expect_limit_error(display);
    assert(!bridge.windows && destroyed == windows);
}

static void foreign_client(const char* path)
{
    struct wl_display* stalled = fill(1, 0);
    int fd = socket_peer();
    assert(peer);
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid)
    {
        char value[24];
        snprintf(value, sizeof(value), "%d", fd);
        assert(!fcntl(fd, F_SETFD, 0) && !setenv("WAYLAND_SOCKET", value, 1));
        execl(path, path, "--size", "16x16", (char*)NULL);
        _exit(1);
    }
    close(fd);
    unsigned before = presents, steps = 0, last = 0;
    for (int i = 0; i < 200 && wl_list_length(&bridge.peers) > 1; ++i)
    {
        bridge_dispatch(&bridge, 25);
        if (presents != before)
        {
            assert(presents == before + 1 && steps < 3);
            ++before;
            for (int y = 0; y < 16; ++y)
            {
                for (int x = 0; x < 16; ++x)
                {
                    assert(pixels[y * 16 + x] == (0xff000000 | pattern_pixel(PATTERN_D + steps, x, y, 16, 16)));
                }
            }
            if (!steps)
            {
                event(OK_WINDOW_EVENT_FOCUS, windows, 0, 1, 0, 0, 0);
            }
            if (last)
            {
                event(OK_WINDOW_EVENT_BUFFER_RELEASED, windows, 0, last, 0, 0, 0);
            }
            last = present.buffer;
            event(OK_WINDOW_EVENT_FRAME, windows, 0, 0, 0, 0, 0);
            int code = steps == 2 ? 1 : 57;
            ++steps;
            event(OK_WINDOW_EVENT_KEY, windows, steps, code, 1, 0, 0);
            event(OK_WINDOW_EVENT_KEY, windows, steps, code, 0, 0, 0);
            wl_display_flush_clients(bridge.globals.display);
        }
    }
    assert(steps == 3 && wl_list_length(&bridge.peers) == 1);
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    wl_display_disconnect(stalled);
    bridge_dispatch(&bridge, 0);
    assert(!bridge.windows);
}

static void end_desktop(void)
{
    display = fill(2, 0);
    int fds[2];
    assert(!pipe2(fds, O_CLOEXEC | O_NONBLOCK));
    gui_native_wire end = {.size = sizeof(end), .type = OK_WINDOW_EVENT_DESKTOP_ENDED};
    assert(write(fds[1], &end, sizeof(end)) == sizeof(end));
    bridge_read(fds[0], WL_EVENT_READABLE, peer);
    assert(bridge.globals.quit);
    close(fds[0]);
    close(fds[1]);
    bridge_finish(&bridge);
    wl_display_disconnect(display);
    assert(!bridge.windows && windows == destroyed);
}

int main(int argc, char** argv)
{
    assert(argc == 3 && !bridge_init(&bridge, argv[1]));
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    peer = bridge_add(&bridge, pair[0], memfd_create("windows", MFD_CLOEXEC));
    assert(peer);
    display = wl_display_connect_to_fd(pair[1]);
    static const struct wl_registry_listener registry_listener = {.global = global};
    struct wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    exchange();
    assert(compositor && wm && subs && seat && shm && text);
#ifdef OK_WINDOW_IOC_GET_OUTPUT
    assert(output && !modes);
    int channel[2];
    assert(!pipe(channel));
    gui_native_wire changed = {.size = sizeof(changed), .type = OK_WINDOW_EVENT_OUTPUT_CHANGED};
    assert(write(channel[1], &changed, sizeof(changed)) == sizeof(changed));
    bridge_monitor(channel[0], WL_EVENT_READABLE, &bridge);
    exchange();
    assert(!bridge.globals.quit && modes == 1);
    wl_output_release(output);
    close(channel[0]);
    close(channel[1]);
#endif
    int fd = memfd_create("shm", MFD_CLOEXEC);
    assert(fd >= 0 && !ftruncate(fd, 4096));
    uint32_t* memory = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert(memory != MAP_FAILED);
    for (unsigned i = 0; i < 1024; ++i)
    {
        memory[i] = i;
    }
    struct wl_shm_pool* pool = wl_shm_create_pool(shm, fd, 4096);
    close(fd);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, 8, 8, 32, WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(buffer, &buffer_listener, NULL);
    root = wl_compositor_create_surface(compositor);
    xdg = xdg_wm_base_get_xdg_surface(wm, root);
    xdg_surface_add_listener(xdg, &xdg_listener, NULL);
    top = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(top, &top_listener, NULL);
    surfaces(buffer, memory);
    refuse_resize(32, 32, (8u << 20) - peer->bytes - 1024);
    refuse_resize(1600, 900, 0);
    merge_work();
    region_storage();
    child_order(pool, memory);
    random_commits(pool, buffer, memory);
    input_test(buffer);
    popup_test(buffer);
    struct comp_surface* accepted = wl_container_of(peer->session.stack.next, accepted, stack_link);
    struct bridge_window* window = accepted->xdg->native.window;
    window->picture.native.waiting = 1;
    xdg_surface_set_window_geometry(xdg, 2, 1, 6, 5);
    wl_surface_commit(root);
    exchange();
    event(OK_WINDOW_EVENT_POINTER, 1, 0, 2, 2, 1, 0);
    assert(wl_fixed_to_int(peer->server.seat.pointer_x) == 3 && window->picture.x == 2);
    event(OK_WINDOW_EVENT_FRAME, 1, 0, 0, 0, 0, 0);
    event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0, window->picture.native.busy[0], 0, 0, 0);
    exchange();
    assert(wl_fixed_to_int(peer->server.seat.pointer_x) == 4);
    xdg_surface_set_window_geometry(xdg, 0, 0, 12, 10);
    wl_surface_commit(root);
    exchange();
    struct comp_surface* mapped = wl_container_of(peer->session.stack.next, mapped, stack_link);
    assert(mapped->xdg->native.geometry.width == 8);
    struct wl_buffer* wider = wl_shm_pool_create_buffer(pool, 0, 12, 10, 48, WL_SHM_FORMAT_XRGB8888);
    commit(root, wider, 0, 0);
    exchange();
    assert(mapped->xdg->native.window->picture.native.width == 8);
    wl_buffer_destroy(wider);
    xdg_toplevel_set_minimized(top);
    exchange();
#ifdef OK_WINDOW_ROLE_SHELL
    assert(mapped->xdg->minimized && (attributes.state & OK_WINDOW_STATE_MINIMIZED));
#else
    assert(!mapped->xdg->minimized && !(attributes.state & OK_WINDOW_STATE_MINIMIZED));
#endif
    event(OK_WINDOW_EVENT_CONFIGURE, 1, 31, 8, 8, OK_WINDOW_STATE_MINIMIZED, 0);
    exchange();
#ifndef OK_WINDOW_ROLE_SHELL
    assert(!mapped->xdg->minimized && !(attributes.state & OK_WINDOW_STATE_MINIMIZED));
#endif
    event(OK_WINDOW_EVENT_CONFIGURE, 1, 32, 8, 8, 0, 0);
    exchange();
    event(OK_WINDOW_EVENT_CLOSE, 1, 0, 0, 0, 0, 0);
    exchange();
    assert(closed == 1);
    event(OK_WINDOW_EVENT_FOCUS, 1, 0, 1, 0, 0, 0);
    exchange();
    struct xdg_positioner* pos = xdg_wm_base_create_positioner(wm);
    xdg_positioner_set_size(pos, 8, 8);
    xdg_positioner_set_anchor_rect(pos, 4, 6, 4, 6);
    struct wl_surface* child = wl_compositor_create_surface(compositor);
    struct xdg_surface* role = xdg_wm_base_get_xdg_surface(wm, child);
    xdg_surface_add_listener(role, &xdg_listener, NULL);
    struct xdg_popup* pending = xdg_surface_get_popup(role, xdg, pos);
    xdg_popup_add_listener(pending, &popup_listener, NULL);
#ifdef OK_WINDOW_CREATE_GRABBED
    peer->press = 919;
    peer->serial = 81;
    xdg_popup_grab(pending, seat, 81);
#endif
    wl_surface_commit(child);
    exchange();
    assert(bridge.windows == 2);
#ifdef OK_WINDOW_CREATE_GRABBED
    assert(created.flags == OK_WINDOW_CREATE_GRABBED && created.serial == 919);
    event(OK_WINDOW_EVENT_CONFIGURE, created.window, 17, 7, 6, 3, 4);
    exchange();
    xdg_surface_ack_configure(role, config);
    refuse_popup = 2;
    commit(child, buffer, 0, 0);
    exchange();
    assert(!peer->grab && peer->server.seat.keyboard_focus == mapped);
    struct comp_surface* popup = wl_container_of(peer->session.stack.prev, popup, stack_link);
    popup->xdg->native.window->picture.native.refused_at -= 1000;
    refuse_popup = 0;
    exchange();
    assert(peer->grab && peer->server.seat.keyboard_focus == peer->grab);
    event(OK_WINDOW_EVENT_DISMISSED, created.window, 920, 0, 0, 0, 0);
    event(OK_WINDOW_EVENT_KEY, 1, 919, 28, 1, 0, 0);
    assert(peer->server.seat.keyboard_focus == popup);
    event(OK_WINDOW_EVENT_BUTTON, 1, 920, 272, 1, 2, 2);
    assert(
        !peer->grab && peer->server.seat.keyboard_focus == mapped && !peer->press
        && !peer->server.seat.keys_sent[28 / 8]
    );
#endif
    event(OK_WINDOW_EVENT_CONFIGURE, 1, 313, 10, 10, 0, 0);
    exchange();
    unsigned crossing = config;
    wl_surface_attach(root, NULL, 0, 0);
    wl_surface_commit(root);
    exchange();
    wl_surface_commit(root);
    exchange();
    assert(config != crossing);
    xdg_surface_ack_configure(xdg, crossing);
    exchange();
    assert(!mapped->xdg->acked && !mapped->xdg->native.acknowledged);
    xdg_surface_ack_configure(xdg, config);
    exchange();
    assert(mapped->xdg->acked && !mapped->xdg->native.count);
    assert(dismissed == 4 && !peer->grab && !bridge.windows);
    xdg_popup_destroy(pending);
    xdg_surface_destroy(role);
    wl_surface_destroy(child);
    xdg_positioner_destroy(pos);
    xdg_toplevel_destroy(top);
    xdg_surface_destroy(xdg);
    wl_surface_destroy(root);
    wl_buffer_destroy(buffer);
    wl_shm_pool_destroy(pool);
    munmap(memory, 4096);
    wl_compositor_destroy(compositor);
    wl_subcompositor_destroy(subs);
    wl_shm_destroy(shm);
    wl_seat_release(seat);
    zwp_text_input_manager_v3_destroy(text);
    xdg_wm_base_destroy(wm);
    wl_registry_destroy(registry);
    exchange();
    assert(!bridge.windows && !peer->bytes && !bridge.bytes && destroyed == windows);
    struct bridge_peer other = {.bridge = &bridge};
    assert(bridge_reserve(&other, 8u << 20));
    struct comp_surface image = {.server = &peer->server};
    assert(!bridge_image(&image, PIXMAN_a8r8g8b8, 1024, 1025));
    assert(!peer->bytes && bridge.bytes == (8u << 20));
    bridge_refund(&other, 8u << 20);
    wl_display_disconnect(display);
    bridge_dispatch(&bridge, 0);
    admission();
    foreign_client(argv[2]);
    end_desktop();
    assert(wl_list_empty(&bridge.peers));
    puts("bridge: real Wayland requests passed");
}
