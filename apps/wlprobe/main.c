/*
 * wlprobe: the compositor's test client (libwayland-client and libxkbcommon,
 * static musl).
 *
 *   wlprobe [--size WxH] [--keep-running]
 *
 * It binds wl_compositor, wl_subcompositor, wl_shm, xdg_wm_base, wl_seat and
 * zxdg_decoration_manager_v1, maps an xdg_toplevel with server-side
 * decorations and draws pattern A. After the first frame KEY_A redraws
 * pattern B and BTN_LEFT pattern C. Once C was presented:
 *   KEY_D  redraws only the rectangle 16,16,40x24 (solid 0x123456) and damages
 *          just that rectangle;
 *   KEY_P  opens a popup (positioner: size 96x48, anchor rectangle 40,40,20x20,
 *          anchor and gravity bottom-right, offset 4,2) drawn with pattern E,
 *          and closes it the second time;
 *   KEY_S  adds a synchronized 48x32 subsurface at 200,16 drawn with pattern
 *          F (committed, then applied by a parent commit), and removes it the
 *          second time;
 *   KEY_ESC exits 0 (never with --keep-running).
 * Any time: the keymap is compiled with libxkbcommon and every key reports
 * its keysym under the compositor's modifiers; a held key repeats from
 * wl_keyboard.repeat_info on a timerfd (the count is reported at release);
 * on pointer entry the cursor becomes a 16x16 pattern-D surface (hot spot
 * 4,4); a configure with a size (an interactive resize) redraws the current
 * pattern at that size. Patterns: apps/wlprobe/pattern.h.
 *
 * Markers:
 *   OK_WL_CLIENT connected compositor=V shm=V xdg_wm_base=V seat=V subcompositor=V decoration=V
 *   OK_WL_CLIENT configured serial=S width=W height=H resizing=0|1
 *   OK_WL_CLIENT decoration=server_side|client_side
 *   OK_WL_CLIENT frame=N pattern=A..C size=WxH digest=0x...
 *   OK_WL_CLIENT keymap=xkb_v1 size=Z digest=0x... sym_a=0x... layout=L
 *   OK_WL_CLIENT key=C state=0|1 sym=0x... | repeat key=C count=N rate=R delay=D
 *   OK_WL_CLIENT pointer=enter x=X y=Y | pointer=motion x=X y=Y | cursor=set size=16x16 hotspot=4,4 digest=0x...
 *   OK_WL_CLIENT button=C state=0|1 x=X y=Y
 *   OK_WL_CLIENT damage=16,16,40x24 digest=0x...
 *   OK_WL_CLIENT popup=configured x=X y=Y width=W height=H | popup=committed digest=0x... | popup=destroyed|done
 *   OK_WL_CLIENT subsurface=committed x=200 y=16 size=48x32 digest=0x... | subsurface=destroyed
 *   OK_WL_CLIENT exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "pattern.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#define KEY_ESC 1u
#define KEY_A 30u
#define KEY_D 32u
#define KEY_P 25u
#define KEY_S 31u
#define BTN_LEFT 0x110u
#define DAMAGE_COLOUR 0x00123456u

struct buffer
{
    struct wl_buffer* buffer;
    uint32_t* pixels;
    int width, height;
    int busy;
};

/* A pool of `count` buffers of one size (sealed, as the first increment). */
struct pool
{
    struct buffer buffers[2];
    void* data;
    size_t size;
};

struct probe
{
    struct wl_display* display;
    struct wl_compositor* compositor;
    struct wl_subcompositor* subcompositor;
    struct wl_shm* shm;
    struct xdg_wm_base* wm_base;
    struct wl_seat* seat;
    struct zxdg_decoration_manager_v1* decoration_manager;
    struct wl_keyboard* keyboard;
    struct wl_pointer* pointer;
    uint32_t versions[6];
    struct wl_surface* surface;
    struct xdg_surface* xdg_surface;
    struct xdg_toplevel* toplevel;
    struct zxdg_toplevel_decoration_v1* decoration;
    int configured;
    int width, height; /* current buffer size */
    int pending_width, pending_height;
    struct pool main;
    uint32_t* content; /* what the window shows (for partial redraws) */
    int pattern;
    int frame;
    int frame_due;
    int stage; /* 0: first frame, 1: wait KEY_A, 2: wait BTN_LEFT, 3: frame C, 4: features, 5: exit */
    int keep_running;
    int motions;
    int failed;
    /* XKB */
    struct xkb_context* xkb_context;
    struct xkb_keymap* xkb_keymap;
    struct xkb_state* xkb_state;
    /* Key repeat */
    int repeat_fd;
    int32_t repeat_rate, repeat_delay;
    uint32_t repeat_key;
    uint64_t repeat_count;
    /* Cursor */
    struct wl_surface* cursor_surface;
    struct pool cursor;
    int cursor_ready;
    /* Popup */
    struct wl_surface* popup_surface;
    struct xdg_surface* popup_xdg;
    struct xdg_popup* popup;
    struct pool popup_pool;
    int popup_configured;
    /* Subsurface */
    struct wl_surface* sub_surface;
    struct wl_subsurface* subsurface;
    struct pool sub_pool;
};

static void say(const char* format, ...)
{
    char line[320];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length > 0 && write(1, line, (size_t)length < sizeof(line) ? (size_t)length : sizeof(line) - 1) < 0)
    {
        return;
    }
}

static int fail(struct probe* probe, const char* step)
{
    say("OK_WL_CLIENT fail=%s errno=%d\n", step, errno);
    probe->failed = 1;
    return 1;
}

static uint32_t bytes_digest(const unsigned char* data, size_t size)
{
    uint32_t hash = FRAME_DIGEST_INIT;
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= data[i];
        hash *= 0x01000193u;
    }
    return hash;
}

/* Buffers */

static void buffer_release(void* data, struct wl_buffer* wl_buffer)
{
    (void)wl_buffer;
    ((struct buffer*)data)->busy = 0;
}

static const struct wl_buffer_listener buffer_listener = {.release = buffer_release};

static void pool_destroy(struct pool* pool)
{
    for (int index = 0; index < 2; ++index)
    {
        if (pool->buffers[index].buffer)
        {
            wl_buffer_destroy(pool->buffers[index].buffer);
        }
    }
    if (pool->data)
    {
        munmap(pool->data, pool->size);
    }
    memset(pool, 0, sizeof(*pool));
}

static int pool_create(struct probe* probe, struct pool* pool, int width, int height, uint32_t format)
{
    size_t stride = (size_t)width * 4, size = stride * (size_t)height;
    size_t pool_size = (size * 2 + 4095u) & ~(size_t)4095u;
    int fd = memfd_create("wlprobe-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
    {
        return fail(probe, "memfd");
    }
    if (ftruncate(fd, (off_t)pool_size) != 0)
    {
        return fail(probe, "ftruncate");
    }
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) != 0)
    {
        return fail(probe, "seal");
    }
    uint32_t* data = mmap(NULL, pool_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED)
    {
        return fail(probe, "mmap");
    }
    struct wl_shm_pool* shm_pool = wl_shm_create_pool(probe->shm, fd, (int32_t)pool_size);
    pool->data = data;
    pool->size = pool_size;
    for (int index = 0; index < 2; ++index)
    {
        struct buffer* buffer = &pool->buffers[index];
        buffer->pixels = data + (size / 4) * (size_t)index;
        buffer->width = width;
        buffer->height = height;
        buffer->busy = 0;
        buffer->buffer = wl_shm_pool_create_buffer(
            shm_pool,
            (int32_t)(size * (size_t)index),
            width,
            height,
            (int32_t)stride,
            format
        );
        wl_buffer_add_listener(buffer->buffer, &buffer_listener, buffer);
    }
    wl_shm_pool_destroy(shm_pool);
    close(fd);
    return 0;
}

static struct buffer* pool_free_buffer(struct pool* pool)
{
    return !pool->buffers[0].busy ? &pool->buffers[0] : !pool->buffers[1].busy ? &pool->buffers[1] : NULL;
}

/* Frames */

static void frame_done(void* data, struct wl_callback* callback, uint32_t time);
static const struct wl_callback_listener frame_listener = {.done = frame_done};

static void request_frame(struct probe* probe)
{
    struct wl_callback* callback = wl_surface_frame(probe->surface);
    wl_callback_add_listener(callback, &frame_listener, probe);
    probe->frame_due = 1;
}

/* A full redraw of `pattern` at the current size. */
static int draw(struct probe* probe, int pattern)
{
    if (probe->width != probe->pending_width || probe->height != probe->pending_height || !probe->main.data)
    {
        pool_destroy(&probe->main);
        probe->width = probe->pending_width;
        probe->height = probe->pending_height;
        if (pool_create(probe, &probe->main, probe->width, probe->height, WL_SHM_FORMAT_XRGB8888))
        {
            return 1;
        }
        free(probe->content);
        probe->content = calloc((size_t)probe->width * (size_t)probe->height, 4);
        if (!probe->content)
        {
            return fail(probe, "content");
        }
    }
    struct buffer* buffer = pool_free_buffer(&probe->main);
    if (!buffer)
    {
        return fail(probe, "no-free-buffer");
    }
    pattern_draw(probe->content, pattern, probe->width, probe->height);
    memcpy(buffer->pixels, probe->content, (size_t)probe->width * (size_t)probe->height * 4);
    buffer->busy = 1;
    probe->pattern = pattern;
    wl_surface_attach(probe->surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(probe->surface, 0, 0, probe->width, probe->height);
    request_frame(probe);
    wl_surface_commit(probe->surface);
    return 0;
}

static void frame_done(void* data, struct wl_callback* callback, uint32_t time)
{
    (void)time;
    struct probe* probe = data;
    wl_callback_destroy(callback);
    probe->frame_due = 0;
    ++probe->frame;
    const uint32_t hash = pattern_digest(probe->pattern, probe->width, probe->height);
    say("OK_WL_CLIENT frame=%d pattern=%c size=%dx%d digest=0x%08x\n",
        probe->frame,
        'A' + probe->pattern,
        probe->width,
        probe->height,
        hash);
    if (probe->stage == 0)
    {
        probe->stage = 1;
    }
    else if (probe->stage == 3)
    {
        probe->stage = 4;
    }
}

/* KEY_D: only a rectangle changes, and only it is damaged. */
static void partial_redraw(struct probe* probe)
{
    struct buffer* buffer = pool_free_buffer(&probe->main);
    if (!buffer)
    {
        fail(probe, "no-free-buffer");
        return;
    }
    const int x = 16, y = 16, w = 40, h = 24;
    for (int row = 0; row < h; ++row)
    {
        for (int column = 0; column < w; ++column)
        {
            probe->content[(size_t)(y + row) * (size_t)probe->width + (size_t)(x + column)] = DAMAGE_COLOUR;
        }
    }
    memcpy(buffer->pixels, probe->content, (size_t)probe->width * (size_t)probe->height * 4);
    buffer->busy = 1;
    wl_surface_attach(probe->surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(probe->surface, x, y, w, h);
    wl_surface_commit(probe->surface);
    say("OK_WL_CLIENT damage=%d,%d,%dx%d digest=0x%08x\n",
        x,
        y,
        w,
        h,
        frame_digest_rect(probe->content, (uint32_t)probe->width, x, y, w, h));
}

/* Popup (KEY_P) */

static void popup_xdg_configure(void* data, struct xdg_surface* xdg_surface, uint32_t serial)
{
    struct probe* probe = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    if (probe->popup_configured++)
    {
        return;
    }
    struct buffer* buffer = &probe->popup_pool.buffers[0];
    pattern_draw(buffer->pixels, PATTERN_E, buffer->width, buffer->height);
    wl_surface_attach(probe->popup_surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(probe->popup_surface, 0, 0, buffer->width, buffer->height);
    wl_surface_commit(probe->popup_surface);
    say("OK_WL_CLIENT popup=committed size=%dx%d digest=0x%08x\n",
        buffer->width,
        buffer->height,
        pattern_digest(PATTERN_E, buffer->width, buffer->height));
}

static const struct xdg_surface_listener popup_xdg_listener = {.configure = popup_xdg_configure};

static void popup_configure(void* data, struct xdg_popup* popup, int32_t x, int32_t y, int32_t width, int32_t height)
{
    (void)data, (void)popup;
    say("OK_WL_CLIENT popup=configured x=%d y=%d width=%d height=%d\n", x, y, width, height);
}

static void popup_close(struct probe* probe, const char* why)
{
    if (!probe->popup)
    {
        return;
    }
    xdg_popup_destroy(probe->popup);
    xdg_surface_destroy(probe->popup_xdg);
    wl_surface_destroy(probe->popup_surface);
    pool_destroy(&probe->popup_pool);
    probe->popup = NULL;
    probe->popup_xdg = NULL;
    probe->popup_surface = NULL;
    say("OK_WL_CLIENT popup=%s\n", why);
}

static void popup_done(void* data, struct xdg_popup* popup)
{
    (void)popup;
    popup_close(data, "done");
}

static void popup_repositioned(void* data, struct xdg_popup* popup, uint32_t token)
{
    (void)data, (void)popup, (void)token;
}

static const struct xdg_popup_listener popup_listener =
    {.configure = popup_configure, .popup_done = popup_done, .repositioned = popup_repositioned};

static void popup_toggle(struct probe* probe)
{
    if (probe->popup)
    {
        popup_close(probe, "destroyed");
        return;
    }
    if (pool_create(probe, &probe->popup_pool, 96, 48, WL_SHM_FORMAT_XRGB8888))
    {
        return;
    }
    probe->popup_configured = 0;
    probe->popup_surface = wl_compositor_create_surface(probe->compositor);
    probe->popup_xdg = xdg_wm_base_get_xdg_surface(probe->wm_base, probe->popup_surface);
    xdg_surface_add_listener(probe->popup_xdg, &popup_xdg_listener, probe);
    struct xdg_positioner* positioner = xdg_wm_base_create_positioner(probe->wm_base);
    xdg_positioner_set_size(positioner, 96, 48);
    xdg_positioner_set_anchor_rect(positioner, 40, 40, 20, 20);
    xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT);
    xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    xdg_positioner_set_offset(positioner, 4, 2);
    probe->popup = xdg_surface_get_popup(probe->popup_xdg, probe->xdg_surface, positioner);
    xdg_popup_add_listener(probe->popup, &popup_listener, probe);
    xdg_positioner_destroy(positioner);
    wl_surface_commit(probe->popup_surface);
}

/* Subsurface (KEY_S) */

static void subsurface_toggle(struct probe* probe)
{
    if (probe->subsurface)
    {
        wl_subsurface_destroy(probe->subsurface);
        wl_surface_destroy(probe->sub_surface);
        pool_destroy(&probe->sub_pool);
        probe->subsurface = NULL;
        probe->sub_surface = NULL;
        wl_surface_commit(probe->surface);
        say("OK_WL_CLIENT subsurface=destroyed\n");
        return;
    }
    if (pool_create(probe, &probe->sub_pool, 48, 32, WL_SHM_FORMAT_XRGB8888))
    {
        return;
    }
    probe->sub_surface = wl_compositor_create_surface(probe->compositor);
    probe->subsurface = wl_subcompositor_get_subsurface(probe->subcompositor, probe->sub_surface, probe->surface);
    wl_subsurface_set_position(probe->subsurface, 200, 16);
    struct buffer* buffer = &probe->sub_pool.buffers[0];
    pattern_draw(buffer->pixels, PATTERN_F, 48, 32);
    wl_surface_attach(probe->sub_surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(probe->sub_surface, 0, 0, 48, 32);
    wl_surface_commit(probe->sub_surface); /* cached: synchronized */
    wl_surface_commit(probe->surface);     /* applies the child state and position */
    say("OK_WL_CLIENT subsurface=committed x=200 y=16 size=48x32 digest=0x%08x\n", pattern_digest(PATTERN_F, 48, 32));
}

/* Keyboard */

static void keyboard_keymap(void* data, struct wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    (void)keyboard;
    struct probe* probe = data;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1)
    {
        say("OK_WL_CLIENT keymap format=%u size=%u\n", format, size);
        close(fd);
        return;
    }
    char* map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED)
    {
        fail(probe, "keymap-mmap");
        return;
    }
    uint32_t digest = bytes_digest((const unsigned char*)map, size);
    xkb_keymap_unref(probe->xkb_keymap);
    xkb_state_unref(probe->xkb_state);
    probe->xkb_keymap = xkb_keymap_new_from_buffer(
        probe->xkb_context,
        map,
        strnlen(map, size),
        XKB_KEYMAP_FORMAT_TEXT_V1,
        XKB_KEYMAP_COMPILE_NO_FLAGS
    );
    munmap(map, size);
    if (!probe->xkb_keymap)
    {
        fail(probe, "keymap-compile");
        return;
    }
    probe->xkb_state = xkb_state_new(probe->xkb_keymap);
    say("OK_WL_CLIENT keymap=xkb_v1 size=%u digest=0x%08x sym_a=0x%x layout=%s\n",
        size,
        digest,
        (unsigned)xkb_state_key_get_one_sym(probe->xkb_state, KEY_A + 8),
        xkb_keymap_layout_get_name(probe->xkb_keymap, 0));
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
    say("OK_WL_CLIENT keyboard=enter\n");
}

static void keyboard_leave(void* data, struct wl_keyboard* keyboard, uint32_t serial, struct wl_surface* surface)
{
    (void)keyboard, (void)serial, (void)surface;
    struct probe* probe = data;
    probe->repeat_key = 0;
    struct itimerspec off = {0};
    timerfd_settime(probe->repeat_fd, 0, &off, NULL);
}

static void repeat_arm(struct probe* probe, uint32_t key)
{
    probe->repeat_key = key;
    probe->repeat_count = 0;
    if (probe->repeat_rate <= 0)
    {
        return;
    }
    long interval = 1000000000L / probe->repeat_rate;
    struct itimerspec spec = {
        .it_interval = {interval / 1000000000L, interval % 1000000000L},
        .it_value = {probe->repeat_delay / 1000, (long)(probe->repeat_delay % 1000) * 1000000L},
    };
    if (timerfd_settime(probe->repeat_fd, 0, &spec, NULL) != 0)
    {
        fail(probe, "repeat-timer");
    }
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
    struct probe* probe = data;
    xkb_keysym_t sym = probe->xkb_state ? xkb_state_key_get_one_sym(probe->xkb_state, key + 8) : 0;
    say("OK_WL_CLIENT key=%u state=%u sym=0x%x\n", key, state, (unsigned)sym);
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED)
    {
        if (key == probe->repeat_key)
        {
            struct itimerspec off = {0};
            timerfd_settime(probe->repeat_fd, 0, &off, NULL);
            say("OK_WL_CLIENT repeat key=%u count=%llu rate=%d delay=%d\n",
                key,
                (unsigned long long)probe->repeat_count,
                probe->repeat_rate,
                probe->repeat_delay);
            probe->repeat_key = 0;
        }
        return;
    }
    if (probe->xkb_keymap && xkb_keymap_key_repeats(probe->xkb_keymap, key + 8))
    {
        repeat_arm(probe, key);
    }
    if (probe->stage == 1 && key == KEY_A)
    {
        probe->stage = 2;
        draw(probe, PATTERN_B);
    }
    else if (probe->stage >= 4)
    {
        if (key == KEY_D)
        {
            partial_redraw(probe);
        }
        else if (key == KEY_P)
        {
            popup_toggle(probe);
        }
        else if (key == KEY_S)
        {
            subsurface_toggle(probe);
        }
        else if (key == KEY_ESC && !probe->keep_running)
        {
            probe->stage = 5;
        }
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
    (void)keyboard, (void)serial;
    struct probe* probe = data;
    if (probe->xkb_state)
    {
        xkb_state_update_mask(probe->xkb_state, depressed, latched, locked, 0, 0, group);
    }
}

static void keyboard_repeat_info(void* data, struct wl_keyboard* keyboard, int32_t rate, int32_t delay)
{
    (void)keyboard;
    struct probe* probe = data;
    probe->repeat_rate = rate;
    probe->repeat_delay = delay;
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

static void set_cursor(struct probe* probe, uint32_t serial)
{
    if (!probe->cursor_ready)
    {
        if (pool_create(probe, &probe->cursor, 16, 16, WL_SHM_FORMAT_ARGB8888))
        {
            return;
        }
        probe->cursor_surface = wl_compositor_create_surface(probe->compositor);
        uint32_t* pixels = probe->cursor.buffers[0].pixels;
        pattern_draw(pixels, PATTERN_D, 16, 16);
        for (int i = 0; i < 16 * 16; ++i)
        {
            pixels[i] |= 0xff000000u; /* opaque */
        }
        probe->cursor_ready = 1;
    }
    wl_pointer_set_cursor(probe->pointer, serial, probe->cursor_surface, 4, 4);
    wl_surface_attach(probe->cursor_surface, probe->cursor.buffers[0].buffer, 0, 0);
    wl_surface_damage_buffer(probe->cursor_surface, 0, 0, 16, 16);
    wl_surface_commit(probe->cursor_surface);
    say("OK_WL_CLIENT cursor=set size=16x16 hotspot=4,4 digest=0x%08x\n", pattern_digest(PATTERN_D, 16, 16));
}

static void pointer_enter(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y
)
{
    (void)pointer;
    struct probe* probe = data;
    say("OK_WL_CLIENT pointer=enter x=%d y=%d\n", wl_fixed_to_int(x), wl_fixed_to_int(y));
    if (surface == probe->surface)
    {
        set_cursor(probe, serial);
    }
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
    (void)data, (void)pointer, (void)serial, (void)surface;
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer, (void)time;
    struct probe* probe = data;
    if (probe->motions++ < 64)
    {
        say("OK_WL_CLIENT pointer=motion x=%d y=%d\n", wl_fixed_to_int(x), wl_fixed_to_int(y));
    }
}

static void pointer_button(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    uint32_t time,
    uint32_t button,
    uint32_t state
)
{
    (void)pointer, (void)serial, (void)time;
    struct probe* probe = data;
    say("OK_WL_CLIENT button=%u state=%u\n", button, state);
    if (probe->stage == 2 && button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_PRESSED)
    {
        probe->stage = 3;
        draw(probe, PATTERN_C);
    }
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)data, (void)pointer, (void)time;
    say("OK_WL_CLIENT axis=%u value=%d\n", axis, wl_fixed_to_int(value));
}

static void pointer_frame(void* data, struct wl_pointer* pointer)
{
    (void)data, (void)pointer;
}

static void pointer_axis_source(void* data, struct wl_pointer* pointer, uint32_t source)
{
    (void)data, (void)pointer, (void)source;
}

static void pointer_axis_stop(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis)
{
    (void)data, (void)pointer, (void)time, (void)axis;
}

static void pointer_axis_discrete(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t discrete)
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

/* Seat, shell, registry */

static void seat_capabilities(void* data, struct wl_seat* seat, uint32_t capabilities)
{
    struct probe* probe = data;
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !probe->keyboard)
    {
        probe->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(probe->keyboard, &keyboard_listener, probe);
    }
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !probe->pointer)
    {
        probe->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(probe->pointer, &pointer_listener, probe);
    }
}

static void seat_name(void* data, struct wl_seat* seat, const char* name)
{
    (void)data, (void)seat, (void)name;
}

static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities, .name = seat_name};

static void wm_base_ping(void* data, struct xdg_wm_base* wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = wm_base_ping};

static int resizing_state;

static void xdg_surface_configure(void* data, struct xdg_surface* xdg_surface, uint32_t serial)
{
    struct probe* probe = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    say("OK_WL_CLIENT configured serial=%u width=%d height=%d resizing=%d\n",
        serial,
        probe->pending_width,
        probe->pending_height,
        resizing_state);
    int first = !probe->configured;
    probe->configured = 1;
    /* A new size: redraw the current pattern at it (the first draw is main's). */
    if (!first && (probe->pending_width != probe->width || probe->pending_height != probe->height))
    {
        draw(probe, probe->pattern);
    }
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
    (void)toplevel;
    struct probe* probe = data;
    resizing_state = 0;
    uint32_t* state;
    wl_array_for_each(state, states)
    {
        if (*state == XDG_TOPLEVEL_STATE_RESIZING)
        {
            resizing_state = 1;
        }
    }
    if (width > 0 && height > 0)
    {
        probe->pending_width = width;
        probe->pending_height = height;
    }
}

static void toplevel_close(void* data, struct xdg_toplevel* toplevel)
{
    (void)toplevel;
    struct probe* probe = data;
    probe->stage = 5;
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

static void decoration_configure(void* data, struct zxdg_toplevel_decoration_v1* decoration, uint32_t mode)
{
    (void)data, (void)decoration;
    static uint32_t reported = 0xffffffffu;
    if (mode != reported)
    {
        say("OK_WL_CLIENT decoration=%s\n",
            mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE ? "server_side" : "client_side");
    }
    reported = mode;
}

static const struct zxdg_toplevel_decoration_v1_listener decoration_listener = {.configure = decoration_configure};

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version
)
{
    struct probe* probe = data;
    if (!strcmp(interface, wl_compositor_interface.name))
    {
        probe->versions[0] = version < 4 ? version : 4;
        probe->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, probe->versions[0]);
    }
    else if (!strcmp(interface, wl_shm_interface.name))
    {
        probe->versions[1] = 1;
        probe->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, xdg_wm_base_interface.name))
    {
        probe->versions[2] = 1;
        probe->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(probe->wm_base, &wm_base_listener, probe);
    }
    else if (!strcmp(interface, wl_seat_interface.name))
    {
        probe->versions[3] = version < 5 ? version : 5;
        probe->seat = wl_registry_bind(registry, name, &wl_seat_interface, probe->versions[3]);
        wl_seat_add_listener(probe->seat, &seat_listener, probe);
    }
    else if (!strcmp(interface, wl_subcompositor_interface.name))
    {
        probe->versions[4] = 1;
        probe->subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
    }
    else if (!strcmp(interface, zxdg_decoration_manager_v1_interface.name))
    {
        probe->versions[5] = 1;
        probe->decoration_manager = wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1);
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

/* The event loop: the display and the repeat timerfd. */
static int run_once(struct probe* probe)
{
    while (wl_display_prepare_read(probe->display) != 0)
    {
        if (wl_display_dispatch_pending(probe->display) < 0)
        {
            return fail(probe, "dispatch");
        }
    }
    if (wl_display_flush(probe->display) < 0 && errno != EAGAIN)
    {
        wl_display_cancel_read(probe->display);
        return fail(probe, "flush");
    }
    struct pollfd fds[2] = {{wl_display_get_fd(probe->display), POLLIN, 0}, {probe->repeat_fd, POLLIN, 0}};
    if (poll(fds, 2, -1) < 0)
    {
        wl_display_cancel_read(probe->display);
        return errno == EINTR ? 0 : fail(probe, "poll");
    }
    if (fds[0].revents & (POLLIN | POLLERR | POLLHUP))
    {
        if (wl_display_read_events(probe->display) < 0)
        {
            return fail(probe, "read-events");
        }
    }
    else
    {
        wl_display_cancel_read(probe->display);
    }
    if (fds[1].revents & POLLIN)
    {
        uint64_t expirations = 0;
        if (read(probe->repeat_fd, &expirations, sizeof(expirations)) == (ssize_t)sizeof(expirations)
            && probe->repeat_key)
        {
            probe->repeat_count += expirations;
        }
    }
    if (wl_display_dispatch_pending(probe->display) < 0)
    {
        return fail(probe, "dispatch");
    }
    return 0;
}

int main(int argc, char** argv)
{
    static struct probe probe;
    probe.width = probe.pending_width = 320;
    probe.height = probe.pending_height = 240;
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--size") && index + 1 < argc
            && sscanf(argv[index + 1], "%dx%d", &probe.pending_width, &probe.pending_height) == 2
            && probe.pending_width >= 16 && probe.pending_height >= 16 && probe.pending_width <= 4096
            && probe.pending_height <= 4096)
        {
            ++index;
        }
        else if (!strcmp(argv[index], "--keep-running"))
        {
            probe.keep_running = 1;
        }
        else
        {
            fprintf(stderr, "usage: wlprobe [--size WxH] [--keep-running]\n");
            return 2;
        }
    }
    probe.width = probe.pending_width;
    probe.height = probe.pending_height;
    probe.repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (probe.repeat_fd < 0)
    {
        return fail(&probe, "timerfd");
    }
    probe.xkb_context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES | XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    if (!probe.xkb_context)
    {
        return fail(&probe, "xkb-context");
    }
    probe.display = wl_display_connect(NULL);
    if (!probe.display)
    {
        return fail(&probe, "connect");
    }
    struct wl_registry* registry = wl_display_get_registry(probe.display);
    wl_registry_add_listener(registry, &registry_listener, &probe);
    if (wl_display_roundtrip(probe.display) < 0)
    {
        return fail(&probe, "roundtrip");
    }
    if (!probe.compositor || !probe.shm || !probe.wm_base || !probe.seat || !probe.subcompositor)
    {
        errno = ENOENT;
        return fail(&probe, "globals");
    }
    say("OK_WL_CLIENT connected compositor=%u shm=%u xdg_wm_base=%u seat=%u subcompositor=%u decoration=%u\n",
        probe.versions[0],
        probe.versions[1],
        probe.versions[2],
        probe.versions[3],
        probe.versions[4],
        probe.versions[5]);
    probe.surface = wl_compositor_create_surface(probe.compositor);
    probe.xdg_surface = xdg_wm_base_get_xdg_surface(probe.wm_base, probe.surface);
    xdg_surface_add_listener(probe.xdg_surface, &xdg_surface_listener, &probe);
    probe.toplevel = xdg_surface_get_toplevel(probe.xdg_surface);
    xdg_toplevel_add_listener(probe.toplevel, &toplevel_listener, &probe);
    xdg_toplevel_set_title(probe.toplevel, "wlprobe");
    xdg_toplevel_set_app_id(probe.toplevel, "org.obfuscationos.wlprobe");
    if (probe.decoration_manager)
    {
        probe.decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(probe.decoration_manager, probe.toplevel);
        zxdg_toplevel_decoration_v1_add_listener(probe.decoration, &decoration_listener, &probe);
        zxdg_toplevel_decoration_v1_set_mode(probe.decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    wl_surface_commit(probe.surface);
    while (!probe.configured && !probe.failed)
    {
        if (run_once(&probe))
        {
            return 1;
        }
    }
    if (draw(&probe, PATTERN_A))
    {
        return 1;
    }
    while (probe.stage != 5 && !probe.failed)
    {
        if (run_once(&probe))
        {
            return 1;
        }
    }
    popup_close(&probe, "destroyed");
    if (probe.subsurface)
    {
        subsurface_toggle(&probe);
    }
    if (probe.decoration)
    {
        zxdg_toplevel_decoration_v1_destroy(probe.decoration);
    }
    xdg_toplevel_destroy(probe.toplevel);
    xdg_surface_destroy(probe.xdg_surface);
    wl_surface_destroy(probe.surface);
    pool_destroy(&probe.main);
    if (probe.cursor_surface)
    {
        wl_surface_destroy(probe.cursor_surface);
    }
    pool_destroy(&probe.cursor);
    if (probe.keyboard)
    {
        wl_keyboard_release(probe.keyboard);
    }
    if (probe.pointer)
    {
        wl_pointer_release(probe.pointer);
    }
    wl_seat_release(probe.seat);
    if (probe.decoration_manager)
    {
        zxdg_decoration_manager_v1_destroy(probe.decoration_manager);
    }
    wl_subcompositor_destroy(probe.subcompositor);
    xdg_wm_base_destroy(probe.wm_base);
    wl_shm_destroy(probe.shm);
    wl_compositor_destroy(probe.compositor);
    wl_registry_destroy(registry);
    wl_display_roundtrip(probe.display);
    wl_display_disconnect(probe.display);
    xkb_state_unref(probe.xkb_state);
    xkb_keymap_unref(probe.xkb_keymap);
    xkb_context_unref(probe.xkb_context);
    free(probe.content);
    close(probe.repeat_fd);
    say("OK_WL_CLIENT exit=0\n");
    return 0;
}
