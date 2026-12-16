/*
 * wlprobe: the compositor's test client (libwayland-client, static musl).
 *
 *   wlprobe [--size WxH] [--keep-running]
 *
 * It binds wl_compositor, wl_shm, xdg_wm_base and wl_seat, creates an
 * xdg_toplevel, waits for its configure and draws pattern A into a wl_shm
 * buffer (a memfd). After the first frame callback it waits for KEY_A on its
 * wl_keyboard and redraws pattern B, then for BTN_LEFT on its wl_pointer and
 * redraws pattern C, and once that frame was presented exits 0 on KEY_ESC
 * (never with --keep-running), so a harness can inspect pattern C first. Each pattern is four solid quadrants inside a 4-pixel white
 * border; tests/compositor and scripts/test_compositor.py hold the same
 * colours and recompute the digests.
 *
 * Markers:
 *   OK_WL_CLIENT connected compositor=V shm=V xdg_wm_base=V seat=V
 *   OK_WL_CLIENT configured serial=S
 *   OK_WL_CLIENT frame=N pattern=A|B|C size=WxH digest=0x...
 *   OK_WL_CLIENT keyboard=enter | keymap format=F size=Z
 *   OK_WL_CLIENT key=C state=0|1
 *   OK_WL_CLIENT pointer=enter x=X y=Y | pointer=motion x=X y=Y
 *   OK_WL_CLIENT button=C state=0|1 x=X y=Y
 *   OK_WL_CLIENT exit=0
 *   OK_WL_CLIENT fail=STEP errno=E
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "protocol.h"
#include "xdg-shell-client-protocol.h"

#define KEY_ESC 1u
#define KEY_A 30u
#define BTN_LEFT 0x110u

static const uint32_t patterns[3][4] = {
    {0x00ff0000u, 0x0000ff00u, 0x000000ffu, 0x00ffff00u}, /* A */
    {0x0000ffffu, 0x00ff00ffu, 0x00808080u, 0x00ff8000u}, /* B */
    {0x00800000u, 0x00008000u, 0x00000080u, 0x00808000u}, /* C */
};

struct buffer {
    struct wl_buffer *buffer;
    uint32_t *pixels;
    int busy;
};

struct probe {
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct wl_seat *seat;
    struct wl_keyboard *keyboard;
    struct wl_pointer *pointer;
    uint32_t versions[4];
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    int configured;
    int width, height;
    struct buffer buffers[2];
    int pattern;     /* the pattern drawn last */
    int frame;       /* frames presented */
    int frame_due;   /* a frame callback is outstanding */
    int stage;       /* 0: first frame, 1: wait KEY_A, 2: wait BTN_LEFT, 3: frame C, 4: wait KEY_ESC, 5: exit */
    int keep_running;
    int motions;
    int failed;
    wl_fixed_t pointer_x, pointer_y;
};

static void say(const char *format, ...)
{
    char line[256];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length > 0 && write(1, line, (size_t)length < sizeof(line) ? (size_t)length : sizeof(line) - 1) < 0)
        return;
}

static int fail(struct probe *probe, const char *step)
{
    say("OK_WL_CLIENT fail=%s errno=%d\n", step, errno);
    probe->failed = 1;
    return 1;
}

static uint32_t pattern_pixel(int pattern, int x, int y, int width, int height)
{
    if (x < 4 || y < 4 || x + 4 >= width || y + 4 >= height)
        return 0x00ffffffu;
    int quadrant = (y < height / 2 ? 0 : 2) + (x < width / 2 ? 0 : 1);
    return patterns[pattern][quadrant];
}

/* wl_buffer */

static void buffer_release(void *data, struct wl_buffer *wl_buffer)
{
    (void)wl_buffer;
    ((struct buffer *)data)->busy = 0;
}

static const struct wl_buffer_listener buffer_listener = {.release = buffer_release};

static int create_buffers(struct probe *probe)
{
    size_t stride = (size_t)probe->width * 4, size = stride * (size_t)probe->height;
    /* The ObfuscationKernel sizes a memfd once, in whole pages, and maps it
     * only after F_SEAL_SHRINK and F_SEAL_GROW (docs/COMPOSITOR.md). */
    size_t pool_size = (size * 2 + 4095u) & ~(size_t)4095u;
    int fd = memfd_create("wlprobe-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return fail(probe, "memfd");
    if (ftruncate(fd, (off_t)pool_size) != 0)
        return fail(probe, "ftruncate");
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) != 0)
        return fail(probe, "seal");
    uint32_t *data = mmap(NULL, pool_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED)
        return fail(probe, "mmap");
    struct wl_shm_pool *pool = wl_shm_create_pool(probe->shm, fd, (int32_t)pool_size);
    for (int index = 0; index < 2; ++index) {
        struct buffer *buffer = &probe->buffers[index];
        buffer->pixels = data + (size / 4) * (size_t)index;
        buffer->buffer = wl_shm_pool_create_buffer(pool, (int32_t)(size * (size_t)index), probe->width, probe->height,
                                                   (int32_t)stride, WL_SHM_FORMAT_XRGB8888);
        wl_buffer_add_listener(buffer->buffer, &buffer_listener, buffer);
    }
    wl_shm_pool_destroy(pool);
    close(fd);
    return 0;
}

/* Frames */

static void frame_done(void *data, struct wl_callback *callback, uint32_t time);
static const struct wl_callback_listener frame_listener = {.done = frame_done};

static int draw(struct probe *probe, int pattern)
{
    struct buffer *buffer = !probe->buffers[0].busy ? &probe->buffers[0]
                            : !probe->buffers[1].busy ? &probe->buffers[1] : NULL;
    if (!buffer) {
        errno = EBUSY;
        return fail(probe, "no-free-buffer");
    }
    for (int y = 0; y < probe->height; ++y)
        for (int x = 0; x < probe->width; ++x)
            buffer->pixels[(size_t)y * (size_t)probe->width + (size_t)x] =
                pattern_pixel(pattern, x, y, probe->width, probe->height);
    probe->pattern = pattern;
    buffer->busy = 1;
    wl_surface_attach(probe->surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(probe->surface, 0, 0, probe->width, probe->height);
    struct wl_callback *callback = wl_surface_frame(probe->surface);
    wl_callback_add_listener(callback, &frame_listener, probe);
    probe->frame_due = 1;
    wl_surface_commit(probe->surface);
    return 0;
}

static void frame_done(void *data, struct wl_callback *callback, uint32_t time)
{
    (void)time;
    struct probe *probe = data;
    wl_callback_destroy(callback);
    probe->frame_due = 0;
    ++probe->frame;
    /* The digest of what was drawn, recomputed from the pattern definition so
     * it does not depend on which buffer is still mapped. */
    uint32_t hash = OKSB_DIGEST_INIT;
    for (int y = 0; y < probe->height; ++y)
        for (int x = 0; x < probe->width; ++x)
            hash = oksb_digest_pixel(hash, pattern_pixel(probe->pattern, x, y, probe->width, probe->height));
    say("OK_WL_CLIENT frame=%d pattern=%c size=%dx%d digest=0x%08x\n", probe->frame, 'A' + probe->pattern,
        probe->width, probe->height, hash);
    if (probe->stage == 0)
        probe->stage = 1;
    else if (probe->stage == 3)
        probe->stage = 4;
}

/* xdg-shell */

static void wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = wm_base_ping};

static void xdg_surface_configure(void *data, struct xdg_surface *xdg_surface, uint32_t serial)
{
    struct probe *probe = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    if (!probe->configured)
        say("OK_WL_CLIENT configured serial=%u\n", serial);
    probe->configured = 1;
}

static const struct xdg_surface_listener xdg_surface_listener = {.configure = xdg_surface_configure};

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width, int32_t height,
                               struct wl_array *states)
{
    (void)data, (void)toplevel, (void)width, (void)height, (void)states;
}

static void toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
    (void)toplevel;
    ((struct probe *)data)->stage = 5;
}

static void toplevel_configure_bounds(void *data, struct xdg_toplevel *toplevel, int32_t width, int32_t height)
{
    (void)data, (void)toplevel, (void)width, (void)height;
}

static void toplevel_wm_capabilities(void *data, struct xdg_toplevel *toplevel, struct wl_array *capabilities)
{
    (void)data, (void)toplevel, (void)capabilities;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
    .configure_bounds = toplevel_configure_bounds,
    .wm_capabilities = toplevel_wm_capabilities,
};

/* Keyboard */

static void keyboard_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    (void)data, (void)keyboard;
    say("OK_WL_CLIENT keymap format=%u size=%u\n", format, size);
    close(fd);
}

static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *surface,
                           struct wl_array *keys)
{
    (void)data, (void)keyboard, (void)serial, (void)surface, (void)keys;
    say("OK_WL_CLIENT keyboard=enter\n");
}

static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *surface)
{
    (void)data, (void)keyboard, (void)serial, (void)surface;
    say("OK_WL_CLIENT keyboard=leave\n");
}

static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time, uint32_t key,
                         uint32_t state)
{
    (void)keyboard, (void)serial, (void)time;
    struct probe *probe = data;
    say("OK_WL_CLIENT key=%u state=%u\n", key, state);
    if (probe->stage == 1 && key == KEY_A && state == WL_KEYBOARD_KEY_STATE_PRESSED && !probe->frame_due) {
        probe->stage = 2;
        draw(probe, 1);
    } else if (probe->stage == 4 && key == KEY_ESC && state == WL_KEYBOARD_KEY_STATE_PRESSED && !probe->keep_running) {
        probe->stage = 5;
    }
}

static void keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t depressed,
                               uint32_t latched, uint32_t locked, uint32_t group)
{
    (void)data, (void)keyboard, (void)serial, (void)depressed, (void)latched, (void)locked, (void)group;
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay)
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

/* Pointer */

static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface,
                          wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer, (void)serial, (void)surface;
    struct probe *probe = data;
    probe->pointer_x = x;
    probe->pointer_y = y;
    say("OK_WL_CLIENT pointer=enter x=%d y=%d\n", wl_fixed_to_int(x), wl_fixed_to_int(y));
}

static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface)
{
    (void)data, (void)pointer, (void)serial, (void)surface;
    say("OK_WL_CLIENT pointer=leave\n");
}

static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer, (void)time;
    struct probe *probe = data;
    probe->pointer_x = x;
    probe->pointer_y = y;
    if (++probe->motions <= 16)
        say("OK_WL_CLIENT pointer=motion x=%d y=%d\n", wl_fixed_to_int(x), wl_fixed_to_int(y));
}

static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial, uint32_t time, uint32_t button,
                           uint32_t state)
{
    (void)pointer, (void)serial, (void)time;
    struct probe *probe = data;
    say("OK_WL_CLIENT button=%u state=%u x=%d y=%d\n", button, state, wl_fixed_to_int(probe->pointer_x),
        wl_fixed_to_int(probe->pointer_y));
    if (probe->stage == 2 && button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_PRESSED && !probe->frame_due) {
        probe->stage = 3;
        draw(probe, 2);
    }
}

static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)data, (void)pointer, (void)time;
    say("OK_WL_CLIENT axis=%u value=%d\n", axis, wl_fixed_to_int(value));
}

static void pointer_frame(void *data, struct wl_pointer *pointer)
{
    (void)data, (void)pointer;
}

static void pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t source)
{
    (void)data, (void)pointer, (void)source;
}

static void pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis)
{
    (void)data, (void)pointer, (void)time, (void)axis;
}

static void pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t discrete)
{
    (void)data, (void)pointer, (void)axis, (void)discrete;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

/* Seat and registry */

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t capabilities)
{
    struct probe *probe = data;
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !probe->keyboard) {
        probe->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(probe->keyboard, &keyboard_listener, probe);
    }
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !probe->pointer) {
        probe->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(probe->pointer, &pointer_listener, probe);
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name)
{
    (void)data, (void)seat, (void)name;
}

static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities, .name = seat_name};

static uint32_t at_most(uint32_t offered, uint32_t wanted)
{
    return offered < wanted ? offered : wanted;
}

static void registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface,
                            uint32_t version)
{
    struct probe *probe = data;
    if (!strcmp(interface, wl_compositor_interface.name)) {
        probe->versions[0] = at_most(version, 4);
        probe->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, probe->versions[0]);
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        probe->versions[1] = at_most(version, 1);
        probe->shm = wl_registry_bind(registry, name, &wl_shm_interface, probe->versions[1]);
    } else if (!strcmp(interface, xdg_wm_base_interface.name)) {
        probe->versions[2] = at_most(version, 1);
        probe->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, probe->versions[2]);
        xdg_wm_base_add_listener(probe->wm_base, &wm_base_listener, probe);
    } else if (!strcmp(interface, wl_seat_interface.name)) {
        probe->versions[3] = at_most(version, 5);
        probe->seat = wl_registry_bind(registry, name, &wl_seat_interface, probe->versions[3]);
        wl_seat_add_listener(probe->seat, &seat_listener, probe);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static int dispatch_until(struct probe *probe, int *flag, int value)
{
    while (*flag < value && !probe->failed) {
        if (wl_display_dispatch(probe->display) < 0)
            return fail(probe, "dispatch");
    }
    return probe->failed;
}

int main(int argc, char **argv)
{
    static struct probe probe;
    probe.width = 320;
    probe.height = 240;
    for (int index = 1; index < argc; ++index) {
        if (!strcmp(argv[index], "--size") && index + 1 < argc) {
            if (sscanf(argv[++index], "%dx%d", &probe.width, &probe.height) != 2 || probe.width < 16 ||
                probe.height < 16 || probe.width > 4096 || probe.height > 4096) {
                fprintf(stderr, "wlprobe: bad --size\n");
                return 2;
            }
        } else if (!strcmp(argv[index], "--keep-running")) {
            probe.keep_running = 1;
        } else {
            fprintf(stderr, "usage: wlprobe [--size WxH] [--keep-running]\n");
            return 2;
        }
    }
    probe.display = wl_display_connect(NULL);
    if (!probe.display)
        return fail(&probe, "connect");
    struct wl_registry *registry = wl_display_get_registry(probe.display);
    wl_registry_add_listener(registry, &registry_listener, &probe);
    if (wl_display_roundtrip(probe.display) < 0)
        return fail(&probe, "roundtrip");
    if (!probe.compositor || !probe.shm || !probe.wm_base || !probe.seat) {
        errno = ENOENT;
        return fail(&probe, "globals");
    }
    say("OK_WL_CLIENT connected compositor=%u shm=%u xdg_wm_base=%u seat=%u\n", probe.versions[0], probe.versions[1],
        probe.versions[2], probe.versions[3]);
    probe.surface = wl_compositor_create_surface(probe.compositor);
    probe.xdg_surface = xdg_wm_base_get_xdg_surface(probe.wm_base, probe.surface);
    xdg_surface_add_listener(probe.xdg_surface, &xdg_surface_listener, &probe);
    probe.toplevel = xdg_surface_get_toplevel(probe.xdg_surface);
    xdg_toplevel_add_listener(probe.toplevel, &toplevel_listener, &probe);
    xdg_toplevel_set_title(probe.toplevel, "wlprobe");
    xdg_toplevel_set_app_id(probe.toplevel, "org.obfuscationos.wlprobe");
    wl_surface_commit(probe.surface);
    if (dispatch_until(&probe, &probe.configured, 1))
        return 1;
    if (create_buffers(&probe) || draw(&probe, 0))
        return 1;
    /* Stages advance from the frame and input listeners; 5 ends. */
    if (dispatch_until(&probe, &probe.stage, 5))
        return 1;
    xdg_toplevel_destroy(probe.toplevel);
    xdg_surface_destroy(probe.xdg_surface);
    wl_surface_destroy(probe.surface);
    for (int index = 0; index < 2; ++index)
        wl_buffer_destroy(probe.buffers[index].buffer);
    /* release requests exist from wl_seat version 5 (wl_keyboard and
     * wl_pointer from 3); older objects are only destroyed locally. */
    int release = probe.versions[3] >= 5;
    if (probe.keyboard)
        release ? wl_keyboard_release(probe.keyboard) : wl_keyboard_destroy(probe.keyboard);
    if (probe.pointer)
        release ? wl_pointer_release(probe.pointer) : wl_pointer_destroy(probe.pointer);
    release ? wl_seat_release(probe.seat) : wl_seat_destroy(probe.seat);
    xdg_wm_base_destroy(probe.wm_base);
    wl_shm_destroy(probe.shm);
    wl_compositor_destroy(probe.compositor);
    wl_registry_destroy(registry);
    wl_display_roundtrip(probe.display);
    wl_display_disconnect(probe.display);
    say("OK_WL_CLIENT exit=0\n");
    return 0;
}
