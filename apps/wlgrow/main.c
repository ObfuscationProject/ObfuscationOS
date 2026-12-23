/*
 * wlgrow: a test client with an ordinary wl_shm pool (libwayland-client,
 * static musl): the memfd is created without MFD_ALLOW_SEALING, never sealed,
 * and grows with ftruncate and wl_shm_pool.resize as the client needs more
 * buffers -- what toolkits do, and what the compositor must follow with
 * mremap of its pool mapping.
 *
 *   wlgrow [--size WxH]
 *
 * It maps an xdg_toplevel and draws pattern D into a pool that holds one
 * buffer. On each KEY_SPACE it grows the pool by one buffer (the third time
 * to a size that is no multiple of the page), creates a buffer in the new
 * part and draws the next pattern (E, then F) into it; after F, KEY_ESC exits.
 * Patterns: apps/wlprobe/pattern.h.
 *
 * Markers:
 *   OK_WL_GROW connected
 *   OK_WL_GROW pool=created size=S sealed=no
 *   OK_WL_GROW pool=grown size=S
 *   OK_WL_GROW frame=N pattern=D|E|F size=WxH offset=O digest=0x...
 *   OK_WL_GROW exit=0
 *   OK_WL_GROW fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "pattern.h"
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#define KEY_ESC 1u
#define KEY_SPACE 57u

struct grow
{
    struct wl_display* display;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct xdg_wm_base* wm_base;
    struct wl_seat* seat;
    struct wl_keyboard* keyboard;
    struct wl_surface* surface;
    struct xdg_surface* xdg_surface;
    struct xdg_toplevel* toplevel;
    struct wl_shm_pool* pool;
    struct wl_buffer* buffers[3];
    int fd;
    void* mapping;
    size_t mapped, buffer_bytes;
    int width, height;
    int configured, frame, frame_due, buffers_used, done, failed;
};

static void say(const char* format, ...)
{
    char line[256];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length > 0 && write(1, line, (size_t)length < sizeof(line) ? (size_t)length : sizeof(line) - 1) < 0)
    {
        return;
    }
}

static int fail(struct grow* grow, const char* step)
{
    say("OK_WL_GROW fail=%s errno=%d\n", step, errno);
    grow->failed = 1;
    return 1;
}

static void frame_done(void* data, struct wl_callback* callback, uint32_t time);
static const struct wl_callback_listener frame_listener = {.done = frame_done};

/* The pool grows to `size` bytes: ftruncate, a fresh client mapping, then
 * wl_shm_pool.resize, which makes the compositor remap its view. */
static int grow_pool(struct grow* grow, size_t size)
{
    if (ftruncate(grow->fd, (off_t)size) != 0)
    {
        return fail(grow, "ftruncate");
    }
    if (grow->mapping && munmap(grow->mapping, grow->mapped) != 0)
    {
        return fail(grow, "munmap");
    }
    grow->mapping = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, grow->fd, 0);
    if (grow->mapping == MAP_FAILED)
    {
        grow->mapping = NULL;
        return fail(grow, "mmap");
    }
    grow->mapped = size;
    if (!grow->pool)
    {
        grow->pool = wl_shm_create_pool(grow->shm, grow->fd, (int32_t)size);
        say("OK_WL_GROW pool=created size=%zu sealed=no\n", size);
    }
    else
    {
        wl_shm_pool_resize(grow->pool, (int32_t)size);
        say("OK_WL_GROW pool=grown size=%zu\n", size);
    }
    return 0;
}

static int draw_next(struct grow* grow)
{
    const int index = grow->buffers_used;
    const size_t offset = grow->buffer_bytes * (size_t)index;
    pattern_draw((uint32_t*)((char*)grow->mapping + offset), PATTERN_D + index, grow->width, grow->height);
    grow->buffers[index] = wl_shm_pool_create_buffer(
        grow->pool,
        (int32_t)offset,
        grow->width,
        grow->height,
        grow->width * 4,
        WL_SHM_FORMAT_XRGB8888
    );
    ++grow->buffers_used;
    wl_surface_attach(grow->surface, grow->buffers[index], 0, 0);
    wl_surface_damage_buffer(grow->surface, 0, 0, grow->width, grow->height);
    struct wl_callback* callback = wl_surface_frame(grow->surface);
    wl_callback_add_listener(callback, &frame_listener, grow);
    grow->frame_due = 1;
    wl_surface_commit(grow->surface);
    return 0;
}

static void frame_done(void* data, struct wl_callback* callback, uint32_t time)
{
    (void)time;
    struct grow* grow = data;
    wl_callback_destroy(callback);
    grow->frame_due = 0;
    ++grow->frame;
    const int pattern = PATTERN_D + grow->buffers_used - 1;
    say("OK_WL_GROW frame=%d pattern=%c size=%dx%d offset=%zu digest=0x%08x\n",
        grow->frame,
        'A' + pattern,
        grow->width,
        grow->height,
        grow->buffer_bytes * (size_t)(grow->buffers_used - 1),
        pattern_digest(pattern, grow->width, grow->height));
}

static void keyboard_keymap(void* data, struct wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    (void)data, (void)keyboard, (void)format, (void)size;
    close(fd);
}

static void keyboard_enter(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    struct wl_surface* surface,
    struct wl_array* keys
)
{
    (void)data, (void)keyboard, (void)serial, (void)surface, (void)keys;
}

static void keyboard_leave(void* data, struct wl_keyboard* keyboard, uint32_t serial, struct wl_surface* surface)
{
    (void)data, (void)keyboard, (void)serial, (void)surface;
}

static void keyboard_key(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    uint32_t time,
    uint32_t key,
    uint32_t state
)
{
    (void)keyboard, (void)serial, (void)time;
    struct grow* grow = data;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || grow->frame_due || grow->frame != grow->buffers_used)
    {
        return;
    }
    say("OK_WL_GROW key=%u\n", key);
    if (key == KEY_SPACE && grow->buffers_used < 3)
    {
        /* The third pool size is no multiple of the page. */
        size_t size = grow->buffer_bytes * (size_t)(grow->buffers_used + 1) + (grow->buffers_used == 2 ? 1000 : 0);
        if (!grow_pool(grow, size))
        {
            draw_next(grow);
        }
    }
    else if (key == KEY_ESC && grow->buffers_used == 3)
    {
        grow->done = 1;
    }
}

static void keyboard_modifiers(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group
)
{
    (void)data, (void)keyboard, (void)serial, (void)depressed, (void)latched, (void)locked, (void)group;
}

static void keyboard_repeat_info(void* data, struct wl_keyboard* keyboard, int32_t rate, int32_t delay)
{
    (void)data, (void)keyboard, (void)rate, (void)delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

static void wm_base_ping(void* data, struct xdg_wm_base* wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}
static const struct xdg_wm_base_listener wm_base_listener = {.ping = wm_base_ping};

static void xdg_surface_configure(void* data, struct xdg_surface* xdg_surface, uint32_t serial)
{
    xdg_surface_ack_configure(xdg_surface, serial);
    ((struct grow*)data)->configured = 1;
}
static const struct xdg_surface_listener xdg_surface_listener = {.configure = xdg_surface_configure};

static void toplevel_configure(
    void* data,
    struct xdg_toplevel* toplevel,
    int32_t width,
    int32_t height,
    struct wl_array* states
)
{
    (void)data, (void)toplevel, (void)width, (void)height, (void)states;
}

static void toplevel_close(void* data, struct xdg_toplevel* toplevel)
{
    (void)toplevel;
    ((struct grow*)data)->done = 1;
}

static void toplevel_configure_bounds(void* data, struct xdg_toplevel* toplevel, int32_t width, int32_t height)
{
    (void)data, (void)toplevel, (void)width, (void)height;
}

static void toplevel_wm_capabilities(void* data, struct xdg_toplevel* toplevel, struct wl_array* capabilities)
{
    (void)data, (void)toplevel, (void)capabilities;
}
static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
    .configure_bounds = toplevel_configure_bounds,
    .wm_capabilities = toplevel_wm_capabilities,
};

static void seat_capabilities(void* data, struct wl_seat* seat, uint32_t capabilities)
{
    struct grow* grow = data;
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !grow->keyboard)
    {
        grow->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(grow->keyboard, &keyboard_listener, grow);
    }
}

static void seat_name(void* data, struct wl_seat* seat, const char* name)
{
    (void)data, (void)seat, (void)name;
}
static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities, .name = seat_name};

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version
)
{
    struct grow* grow = data;
    if (!strcmp(interface, wl_compositor_interface.name))
    {
        grow->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    }
    else if (!strcmp(interface, wl_shm_interface.name))
    {
        grow->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, xdg_wm_base_interface.name))
    {
        grow->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(grow->wm_base, &wm_base_listener, grow);
    }
    else if (!strcmp(interface, wl_seat_interface.name))
    {
        grow->seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(grow->seat, &seat_listener, grow);
    }
}

static void registry_global_remove(void* data, struct wl_registry* registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}
static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove
};

static int dispatch_until(struct grow* grow, int* flag)
{
    while (!*flag && !grow->failed)
    {
        if (wl_display_dispatch(grow->display) < 0)
        {
            return fail(grow, "dispatch");
        }
    }
    return grow->failed;
}

int main(int argc, char** argv)
{
    static struct grow grow;
    grow.width = 320;
    grow.height = 240;
    grow.fd = -1;
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--size") && index + 1 < argc
            && sscanf(argv[index + 1], "%dx%d", &grow.width, &grow.height) == 2 && grow.width >= 16 && grow.height >= 16
            && grow.width <= 4096 && grow.height <= 4096)
        {
            ++index;
        }
        else
        {
            fprintf(stderr, "usage: wlgrow [--size WxH]\n");
            return 2;
        }
    }
    grow.buffer_bytes = (size_t)grow.width * (size_t)grow.height * 4;
    grow.display = wl_display_connect(NULL);
    if (!grow.display)
    {
        return fail(&grow, "connect");
    }
    struct wl_registry* registry = wl_display_get_registry(grow.display);
    wl_registry_add_listener(registry, &registry_listener, &grow);
    if (wl_display_roundtrip(grow.display) < 0)
    {
        return fail(&grow, "roundtrip");
    }
    if (!grow.compositor || !grow.shm || !grow.wm_base || !grow.seat)
    {
        errno = ENOENT;
        return fail(&grow, "globals");
    }
    say("OK_WL_GROW connected\n");
    grow.surface = wl_compositor_create_surface(grow.compositor);
    grow.xdg_surface = xdg_wm_base_get_xdg_surface(grow.wm_base, grow.surface);
    xdg_surface_add_listener(grow.xdg_surface, &xdg_surface_listener, &grow);
    grow.toplevel = xdg_surface_get_toplevel(grow.xdg_surface);
    xdg_toplevel_add_listener(grow.toplevel, &toplevel_listener, &grow);
    xdg_toplevel_set_title(grow.toplevel, "wlgrow");
    xdg_toplevel_set_app_id(grow.toplevel, "org.obfuscationos.wlgrow");
    wl_surface_commit(grow.surface);
    if (dispatch_until(&grow, &grow.configured))
    {
        return 1;
    }
    /* An ordinary memfd: no MFD_ALLOW_SEALING, no seals. */
    grow.fd = memfd_create("wlgrow-pool", MFD_CLOEXEC);
    if (grow.fd < 0)
    {
        return fail(&grow, "memfd");
    }
    if (grow_pool(&grow, grow.buffer_bytes) || draw_next(&grow))
    {
        return 1;
    }
    if (dispatch_until(&grow, &grow.done))
    {
        return 1;
    }
    for (int index = 0; index < grow.buffers_used; ++index)
    {
        wl_buffer_destroy(grow.buffers[index]);
    }
    wl_shm_pool_destroy(grow.pool);
    xdg_toplevel_destroy(grow.toplevel);
    xdg_surface_destroy(grow.xdg_surface);
    wl_surface_destroy(grow.surface);
    if (grow.keyboard)
    {
        wl_keyboard_release(grow.keyboard);
    }
    wl_seat_release(grow.seat);
    xdg_wm_base_destroy(grow.wm_base);
    wl_shm_destroy(grow.shm);
    wl_compositor_destroy(grow.compositor);
    wl_registry_destroy(registry);
    wl_display_roundtrip(grow.display);
    wl_display_disconnect(grow.display);
    munmap(grow.mapping, grow.mapped);
    close(grow.fd);
    say("OK_WL_GROW exit=0\n");
    return 0;
}
