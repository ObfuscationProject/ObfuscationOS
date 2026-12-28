/*
 * wlime: the pinyin input method, one per session
 * (docs/plans/DESKTOP_CONTRACT.md, "Input method").
 *
 *   wlime [--dict PATH] [--font-dir DIR] [--learned PATH|-] [--trace]
 *
 * A Wayland client: zwp_input_method_v2 with its keyboard grab and candidate
 * popup, and zwp_virtual_keyboard_v1 for the keys the engine (engine.h) does
 * not use. The user's words are read at the start and replaced durably two
 * seconds after a change and at the end. The panel's indicator (OKPANEL1)
 * shows the state and may switch it.
 *
 * Exit status: 0 on SIGTERM or when the compositor went away, 3 when the
 * session has an input method already, 1 on another failure.
 *
 * Markers never hold what was typed, except with --trace (tests):
 *   OK_IME ready syllables=S characters=C bytes=B learned=N
 *   OK_IME learned=damaged errno=E (set aside) | saved entries=N result=E
 *   OK_IME mode=chinese|english
 *   OK_IME exit=N | fail=STEP errno=E
 * and with --trace, which the hosted reference renderer replays
 * (tests/desktop/reference.c):
 *   OK_IME ev=N key=CODE mods=M pressed=P | reset | toggle | choose=INDEX | turn=STEP
 *   OK_IME frame=F events=N size=WxH candidates=C selected=S digest=0x...
 */
#define _GNU_SOURCE
#include "engine.h"
#include "gui.h"
#include "input-method-unstable-v2-client-protocol.h"
#include "panel.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#define DICTIONARY "/usr/share/okgui/pinyin.dat"
#define DICTIONARY_LIMIT (4u << 20)
#define SAVE_MS 2000
#define PANEL_RETRY_MS 2000
#define EXIT_TAKEN 3

struct ime
{
    struct wl_display* display;
    struct wl_registry* registry;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct wl_seat* seat;
    struct wl_pointer* pointer;
    struct zwp_input_method_manager_v2* manager;
    struct zwp_input_method_v2* method;
    struct zwp_input_method_keyboard_grab_v2* grab;
    struct zwp_virtual_keyboard_manager_v1* keyboard_manager;
    struct zwp_virtual_keyboard_v1* keyboard;
    struct wl_surface* surface;
    struct zwp_input_popup_surface_v2* popup;
    struct gui_shm pools[2]; /* Release listeners point into the pool. */
    int pool;
    struct wl_callback* frame;
    uint64_t draw_retry;
    int pool_width, pool_height, shown, redraw;
    int pointer_x, pointer_y;
    /* zwp_input_method_v2: the state events announce, applied at done */
    int activated, next_active, active;
    uint32_t next_purpose, purpose, serial;
    int unavailable;
    uint8_t passed[96]; /* keys whose press the application got */
    uint32_t mods;
    gui_repeat repeat;
    struct gui_pace pace;
    ime_dict dict;
    ime_learn learn;
    ime_engine engine;
    ime_panel panel;
    int preedit_shown;
    char learned_path[512]; /* "": in memory only */
    uint64_t save_at;       /* 0: nothing to save */
    char panel_path[108], panel_line[96];
    size_t panel_used;
    int panel_fd, panel_label; /* the mode the panel knows, -1: none */
    uint64_t panel_retry;
    int trace;
    unsigned events, frames;
};

static int stop_pipe[2] = {-1, -1};

static int fail(const char* step)
{
    gui_message("OK_IME fail=%s errno=%d\n", step, errno);
    return 1;
}

/* ---- the user's words ------------------------------------------------------------------ */

static void learned_open(struct ime* ime, const char* option)
{
    const char* home = getenv("HOME");
    if (option && strcmp(option, "-"))
    {
        snprintf(ime->learned_path, sizeof(ime->learned_path), "%s", option);
    }
    else if (!option && home && home[0] == '/' && strlen(home) < 400)
    {
        snprintf(ime->learned_path, sizeof(ime->learned_path), "%s/.config/okgui/pinyin-learned", home);
    }
    if (!ime->learned_path[0])
    {
        return;
    }
    char* data;
    size_t size;
    int error = gui_read_file(ime->learned_path, IME_LEARNED_FILE, &data, &size);
    if (error == ENOENT)
    {
        return;
    }
    if (!error)
    {
        error = ime_learn_parse(&ime->learn, &ime->dict, data, size) ? EINVAL : 0;
        free(data);
    }
    if (error)
    {
        char aside[sizeof(ime->learned_path) + 4];
        snprintf(aside, sizeof(aside), "%s.bad", ime->learned_path);
        int moved = rename(ime->learned_path, aside) ? errno : gui_sync_parent(aside);
        gui_message("OK_IME learned=damaged errno=%d aside=%d\n", error, moved);
        if (moved)
        {
            ime->learned_path[0] = 0; /* never written over */
        }
    }
}

static void learned_save(struct ime* ime)
{
    ime->save_at = 0;
    if (!ime->learn.changed || !ime->learned_path[0])
    {
        return;
    }
    size_t size;
    char* data = ime_learn_format(&ime->learn, &ime->dict, &size);
    int error = data ? gui_durable_write(ime->learned_path, data, size) : ENOMEM;
    if (error == ENOENT)
    { /* a new user: $HOME/.config/okgui */
        char directory[sizeof(ime->learned_path)];
        snprintf(directory, sizeof(directory), "%s", ime->learned_path);
        char* last = strrchr(directory, '/');
        *last = 0;
        char* parent = strrchr(directory, '/');
        if (parent && parent != directory)
        {
            *parent = 0;
            if (mkdir(directory, 0755) == 0)
            {
                gui_sync_parent(directory);
            }
            *parent = '/';
        }
        if (mkdir(directory, 0755) == 0)
        {
            gui_sync_parent(directory);
        }
        error = gui_durable_write(ime->learned_path, data, size);
    }
    free(data);
    if (error || gui_reporting())
    {
        gui_message("OK_IME saved entries=%d result=%d\n", ime->learn.count, error);
    }
}

/* ---- the panel's indicator: OKPANEL1 ------------------------------------------------------ */

static void panel_drop(struct ime* ime)
{
    if (ime->panel_fd >= 0)
    {
        close(ime->panel_fd);
    }
    ime->panel_fd = -1;
    ime->panel_label = -1;
    ime->panel_used = 0;
    ime->panel_retry = gui_now_ms() + PANEL_RETRY_MS;
}

/* Connects when it is time and tells the mode when the panel does not know it. */
static void panel_sync(struct ime* ime)
{
    static const char* const labels[] = {"OKPANEL1 IM label=e88bb1\n", "OKPANEL1 IM label=e4b8ad\n"}; /* 英, 中 */
    if (ime->panel_fd < 0)
    {
        if (!ime->panel_path[0] || gui_now_ms() < ime->panel_retry)
        {
            return;
        }
        struct sockaddr_un address = {.sun_family = AF_UNIX};
        memcpy(address.sun_path, ime->panel_path, sizeof(address.sun_path));
        ime->panel_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (ime->panel_fd < 0 || connect(ime->panel_fd, (struct sockaddr*)&address, sizeof(address)) != 0)
        {
            panel_drop(ime);
            return;
        }
    }
    if (ime->panel_label == ime->engine.chinese)
    {
        return;
    }
    const char* line = labels[ime->engine.chinese];
    if (send(ime->panel_fd, line, strlen(line), MSG_NOSIGNAL) != (ssize_t)strlen(line))
    {
        panel_drop(ime);
    }
    else
    {
        ime->panel_label = ime->engine.chinese;
    }
}

/* ---- the candidate window ------------------------------------------------------------------ */

static void drop_frame(struct ime* ime)
{
    if (ime->frame)
    {
        wl_callback_destroy(ime->frame);
        ime->frame = NULL;
    }
}

static void presented(void* data, struct wl_callback* frame, uint32_t time)
{
    (void)time;
    struct ime* ime = data;
    if (frame == ime->frame)
    {
        drop_frame(ime);
    }
}

static const struct wl_callback_listener frame_listener = {.done = presented};

static void hide(struct ime* ime)
{
    drop_frame(ime);
    if (ime->shown)
    {
        wl_surface_attach(ime->surface, NULL, 0, 0);
        wl_surface_commit(ime->surface);
        ime->shown = 0;
    }
}

static void draw(struct ime* ime)
{
    ime->redraw = 0;
    ime->draw_retry = 0;
    if (!ime->active || !ime_engine_candidates(&ime->engine))
    {
        hide(ime);
        return;
    }
    int width, height;
    ime_panel_size(&ime->panel, &ime->engine, &width, &height);
    if (width != ime->pool_width || height != ime->pool_height)
    {
        int next = 1 - ime->pool;
        if (gui_shm_create(&ime->pools[next], ime->shm, width, height, 2, WL_SHM_FORMAT_XRGB8888))
        {
            hide(ime);
            ime->draw_retry = gui_now_ms() + 1000;
            return;
        }
        gui_shm_destroy(&ime->pools[ime->pool]);
        ime->pool = next;
        ime->pool_width = width;
        ime->pool_height = height;
    }
    struct gui_shm_buffer* buffer = gui_shm_idle(&ime->pools[ime->pool]);
    if (!buffer)
    {
        ime->redraw = 1; /* after the release */
        return;
    }
    gui_canvas canvas;
    gui_canvas_init(&canvas, buffer->pixels, width, height, width);
    ime_panel_draw(&ime->panel, &ime->engine, &canvas);
    buffer->busy = 1;
    if (ime->trace)
    {
        gui_report(
            "OK_IME frame=%u events=%u size=%dx%d candidates=%d selected=%d digest=0x%08x\n",
            ++ime->frames,
            ime->events,
            width,
            height,
            ime_engine_candidates(&ime->engine),
            ime->engine.selected,
            gui_canvas_digest(&canvas)
        );
    }
    /* The callback itself identifies this submission. */
    drop_frame(ime);
    ime->frame = wl_surface_frame(ime->surface);
    if (!ime->frame || wl_callback_add_listener(ime->frame, &frame_listener, ime) < 0)
    {
        buffer->busy = 0;
        hide(ime);
        ime->draw_retry = gui_now_ms() + 1000;
        return;
    }
    wl_surface_attach(ime->surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(ime->surface, 0, 0, width, height);
    wl_surface_commit(ime->surface);
    ime->shown = 1;
}

/* ---- the engine's results ------------------------------------------------------------------- */

/* Sends a commit and the preedit as one edit, then the window and the rest. */
static void publish(struct ime* ime, const char* commit)
{
    char preedit[IME_TEXT + 2 * IME_INPUT + 1];
    size_t length = ime_engine_preedit(&ime->engine, preedit, sizeof(preedit));
    if (ime->active && (*commit || length || ime->preedit_shown))
    {
        if (*commit)
        {
            zwp_input_method_v2_commit_string(ime->method, commit);
        }
        zwp_input_method_v2_set_preedit_string(ime->method, preedit, (int32_t)length, (int32_t)length);
        zwp_input_method_v2_commit(ime->method, ime->serial);
        ime->preedit_shown = length != 0;
    }
    if (ime->learn.changed && !ime->save_at)
    {
        ime->save_at = gui_now_ms() + SAVE_MS;
    }
    ime->redraw = 1;
}

static void mode_changed(struct ime* ime)
{
    gui_report("OK_IME mode=%s\n", ime->engine.chinese ? "chinese" : "english");
    panel_sync(ime);
}

static void toggle(struct ime* ime)
{
    char commit[IME_COMMIT] = "";
    if (ime->trace)
    {
        gui_report("OK_IME ev=%u toggle\n", ++ime->events);
    }
    ime_engine_toggle(&ime->engine, commit);
    publish(ime, commit);
    mode_changed(ime);
}

/* Fields of numbers and addresses take the keys as they are. */
static int plain_field(uint32_t purpose)
{
    switch (purpose)
    {
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DIGITS:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NUMBER:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PHONE:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_URL:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_EMAIL:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DATE:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_TIME:
        case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DATETIME:
            return 1;
        default:
            return 0;
    }
}

static int engine_key(struct ime* ime, const gui_key* key)
{
    char commit[IME_COMMIT];
    const int chinese = ime->engine.chinese;
    if (ime->trace)
    {
        gui_report("OK_IME ev=%u key=%u mods=%u pressed=%d\n", ++ime->events, key->code, key->mods, key->pressed);
    }
    const int taken = ime_engine_key(&ime->engine, key, commit);
    if (taken || *commit || ime->preedit_shown)
    {
        publish(ime, commit);
    }
    if (ime->engine.chinese != chinese)
    {
        mode_changed(ime);
    }
    return taken;
}

/* ---- the keyboard grab ------------------------------------------------------------------------ */

static void grab_keymap(
    void* data,
    struct zwp_input_method_keyboard_grab_v2* grab,
    uint32_t format,
    int32_t fd,
    uint32_t size
)
{
    (void)grab;
    struct ime* ime = data;
    if (ime->keyboard) /* the application's keys come back in the seat's own keymap */
    {
        zwp_virtual_keyboard_v1_keymap(ime->keyboard, format, fd, size);
    }
    close(fd);
}

static void grab_key(
    void* data,
    struct zwp_input_method_keyboard_grab_v2* grab,
    uint32_t serial,
    uint32_t time,
    uint32_t code,
    uint32_t state
)
{
    (void)grab, (void)serial;
    struct ime* ime = data;
    if (code >= 8 * sizeof(ime->passed))
    {
        return;
    }
    const uint8_t bit = (uint8_t)(1u << (code % 8));
    const int pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    gui_key key;
    gui_key_translate(code, ime->mods, pressed, &key);
    const int taken = ime->active && !plain_field(ime->purpose) && engine_key(ime, &key);
    if (taken)
    {
        gui_repeat_key(&ime->repeat, &key, gui_now_ms());
    }
    else if (pressed)
    {
        gui_repeat_stop(&ime->repeat);
    }
    else
    {
        gui_repeat_key(&ime->repeat, &key, gui_now_ms());
    }
    if (pressed ? !taken : ime->passed[code / 8] & bit)
    {
        zwp_virtual_keyboard_v1_key(ime->keyboard, time, code, state);
    }
    ime->passed[code / 8] = (uint8_t)(pressed && !taken ? ime->passed[code / 8] | bit : ime->passed[code / 8] & ~bit);
}

static void grab_modifiers(
    void* data,
    struct zwp_input_method_keyboard_grab_v2* grab,
    uint32_t serial,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group
)
{
    (void)grab, (void)serial;
    struct ime* ime = data;
    ime->mods = (depressed | latched | locked) & (GUI_MOD_SHIFT | GUI_MOD_CAPS | GUI_MOD_CTRL | GUI_MOD_ALT);
    zwp_virtual_keyboard_v1_modifiers(ime->keyboard, depressed, latched, locked, group);
}

static void grab_repeat_info(void* data, struct zwp_input_method_keyboard_grab_v2* grab, int32_t rate, int32_t delay)
{
    (void)grab;
    gui_repeat_configure(&((struct ime*)data)->repeat, rate, delay);
}

static const struct zwp_input_method_keyboard_grab_v2_listener grab_listener =
    {.keymap = grab_keymap, .key = grab_key, .modifiers = grab_modifiers, .repeat_info = grab_repeat_info};

/* ---- the input method --------------------------------------------------------------------------- */

static void method_activate(void* data, struct zwp_input_method_v2* method)
{
    (void)method;
    struct ime* ime = data;
    ime->next_active = ime->activated = 1;
    ime->next_purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL;
}

static void method_deactivate(void* data, struct zwp_input_method_v2* method)
{
    (void)method;
    ((struct ime*)data)->next_active = 0;
}

static void method_surrounding_text(
    void* data,
    struct zwp_input_method_v2* method,
    const char* text,
    uint32_t cursor,
    uint32_t anchor
)
{
    (void)data, (void)method, (void)text, (void)cursor, (void)anchor; /* the ranking does not look back */
}

static void method_text_change_cause(void* data, struct zwp_input_method_v2* method, uint32_t cause)
{
    (void)data, (void)method, (void)cause;
}

static void method_content_type(void* data, struct zwp_input_method_v2* method, uint32_t hint, uint32_t purpose)
{
    (void)method, (void)hint;
    ((struct ime*)data)->next_purpose = purpose;
}

static void method_done(void* data, struct zwp_input_method_v2* method)
{
    (void)method;
    struct ime* ime = data;
    ++ime->serial;
    if (ime->activated || ime->active != ime->next_active)
    {
        /* Another field, or none: what was composed belongs to the last one. */
        if (ime->trace)
        {
            gui_report("OK_IME ev=%u reset\n", ++ime->events);
        }
        ime_engine_reset(&ime->engine);
        gui_repeat_stop(&ime->repeat);
        ime->preedit_shown = 0;
        ime->redraw = 1;
    }
    /* Every key of the last field was given back: the next ones may go on. */
    if (ime->active && !ime->next_active)
    {
        zwp_input_method_v2_commit(ime->method, ime->serial);
    }
    ime->activated = 0;
    ime->active = ime->next_active;
    ime->purpose = ime->next_purpose;
}

static void method_unavailable(void* data, struct zwp_input_method_v2* method)
{
    (void)method;
    ((struct ime*)data)->unavailable = 1;
}

static const struct zwp_input_method_v2_listener method_listener = {
    .activate = method_activate,
    .deactivate = method_deactivate,
    .surrounding_text = method_surrounding_text,
    .text_change_cause = method_text_change_cause,
    .content_type = method_content_type,
    .done = method_done,
    .unavailable = method_unavailable
};

static void popup_rectangle(
    void* data,
    struct zwp_input_popup_surface_v2* popup,
    int32_t x,
    int32_t y,
    int32_t width,
    int32_t height
)
{
    (void)data, (void)popup, (void)x, (void)y, (void)width, (void)height;
}

static const struct zwp_input_popup_surface_v2_listener popup_listener = {.text_input_rectangle = popup_rectangle};

/* ---- the pointer in the candidate window ----------------------------------------------------------- */

static void turn(struct ime* ime, int step)
{
    gui_key key = {.sym = step > 0 ? GUI_KEY_PAGE_DOWN : GUI_KEY_PAGE_UP, .pressed = 1};
    char commit[IME_COMMIT];
    if (!ime_engine_composing(&ime->engine))
    {
        return;
    }
    if (ime->trace)
    {
        gui_report("OK_IME ev=%u turn=%d\n", ++ime->events, step);
    }
    ime_engine_key(&ime->engine, &key, commit);
    ime->redraw = 1;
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
    (void)pointer, (void)serial, (void)surface;
    struct ime* ime = data;
    ime->pointer_x = wl_fixed_to_int(x);
    ime->pointer_y = wl_fixed_to_int(y);
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
    (void)data, (void)pointer, (void)serial, (void)surface;
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer, (void)time;
    struct ime* ime = data;
    ime->pointer_x = wl_fixed_to_int(x);
    ime->pointer_y = wl_fixed_to_int(y);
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
    struct ime* ime = data;
    if (button != 0x110u || state != WL_POINTER_BUTTON_STATE_PRESSED || !ime->shown || !ime->active || ime->redraw
        || ime->frame)
    {
        return;
    }
    int hit = ime_panel_hit(&ime->panel, &ime->engine, ime->pool_width, ime->pointer_x, ime->pointer_y);
    if (hit == IME_HIT_BACK || hit == IME_HIT_NEXT)
    {
        turn(ime, hit == IME_HIT_NEXT ? 1 : -1);
    }
    else if (hit >= 0)
    {
        char commit[IME_COMMIT] = "";
        if (ime->trace)
        {
            gui_report("OK_IME ev=%u choose=%d\n", ++ime->events, hit);
        }
        ime_engine_choose(&ime->engine, hit, commit);
        publish(ime, commit);
    }
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)pointer, (void)time;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL && value)
    {
        turn(data, value > 0 ? 1 : -1);
    }
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis
};

static void seat_capabilities(void* data, struct wl_seat* seat, uint32_t capabilities)
{
    struct ime* ime = data;
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !ime->pointer)
    {
        ime->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(ime->pointer, &pointer_listener, ime);
    }
}

static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities};

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version
)
{
    (void)version;
    struct ime* ime = data;
    if (!strcmp(interface, wl_compositor_interface.name))
    {
        ime->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    }
    else if (!strcmp(interface, wl_shm_interface.name))
    {
        ime->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, wl_seat_interface.name))
    {
        ime->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
        wl_seat_add_listener(ime->seat, &seat_listener, ime);
    }
    else if (!strcmp(interface, zwp_input_method_manager_v2_interface.name))
    {
        ime->manager = wl_registry_bind(registry, name, &zwp_input_method_manager_v2_interface, 1);
    }
    else if (!strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name))
    {
        ime->keyboard_manager = wl_registry_bind(registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    }
}

static void registry_remove(void* data, struct wl_registry* registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove
};

/* 0, EXIT_TAKEN or 1. */
static int connect_session(struct ime* ime)
{
    ime->display = wl_display_connect(NULL);
    if (!ime->display)
    {
        return fail("connect");
    }
    ime->registry = wl_display_get_registry(ime->display);
    wl_registry_add_listener(ime->registry, &registry_listener, ime);
    if (wl_display_roundtrip(ime->display) < 0)
    {
        return fail("registry");
    }
    if (!ime->compositor || !ime->shm || !ime->seat || !ime->manager || !ime->keyboard_manager)
    {
        errno = ENOENT;
        return fail("globals");
    }
    ime->method = zwp_input_method_manager_v2_get_input_method(ime->manager, ime->seat);
    zwp_input_method_v2_add_listener(ime->method, &method_listener, ime);
    if (wl_display_roundtrip(ime->display) < 0)
    {
        return fail("input-method");
    }
    if (ime->unavailable)
    {
        errno = EBUSY;
        fail("input-method");
        return EXIT_TAKEN;
    }
    ime->keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(ime->keyboard_manager, ime->seat);
    ime->grab = zwp_input_method_v2_grab_keyboard(ime->method);
    zwp_input_method_keyboard_grab_v2_add_listener(ime->grab, &grab_listener, ime);
    ime->surface = wl_compositor_create_surface(ime->compositor);
    ime->popup = zwp_input_method_v2_get_input_popup_surface(ime->method, ime->surface);
    zwp_input_popup_surface_v2_add_listener(ime->popup, &popup_listener, ime);
    return wl_display_flush(ime->display) < 0 ? fail("input-method") : 0;
}

/* ---- the loop ------------------------------------------------------------------------------------------ */

static void on_stop(int number)
{
    (void)number;
    int saved = errno;
    (void)!write(stop_pipe[1], "", 1);
    errno = saved;
}

static void panel_read(struct ime* ime)
{
    ssize_t got = recv(ime->panel_fd, ime->panel_line + ime->panel_used, sizeof(ime->panel_line) - ime->panel_used, 0);
    if (got < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    if (got <= 0)
    {
        panel_drop(ime);
        return;
    }
    ime->panel_used += (size_t)got;
    char* end;
    while ((end = memchr(ime->panel_line, '\n', ime->panel_used)))
    {
        *end = 0;
        if (!strcmp(ime->panel_line, "OKPANEL1 TOGGLE"))
        {
            toggle(ime);
        }
        ime->panel_used -= (size_t)(end + 1 - ime->panel_line);
        memmove(ime->panel_line, end + 1, ime->panel_used);
    }
    if (ime->panel_used == sizeof(ime->panel_line))
    {
        panel_drop(ime);
    }
}

/* The nearest of a deadline (0: none) and the wait so far. */
static int sooner(int timeout, uint64_t deadline, uint64_t now)
{
    if (!deadline)
    {
        return timeout;
    }
    int left = deadline <= now ? 0 : deadline - now > 60000 ? 60000 : (int)(deadline - now);
    return timeout < 0 || left < timeout ? left : timeout;
}

/* Until SIGTERM (0) or the end of the connection (0, or 1 on a protocol error). */
static int run(struct ime* ime)
{
    for (;;)
    {
        while (wl_display_prepare_read(ime->display) != 0)
        {
            if (wl_display_dispatch_pending(ime->display) < 0)
            {
                break;
            }
        }
        if (ime->redraw || (ime->draw_retry && gui_now_ms() >= ime->draw_retry))
        {
            draw(ime);
        }
        panel_sync(ime);
        struct pollfd fds[3] = {
            {.fd = wl_display_get_fd(ime->display), .events = POLLIN},
            {.fd = stop_pipe[0], .events = POLLIN},
            {.fd = ime->panel_fd, .events = POLLIN}
        };
        gui_pace_ask(&ime->pace, ime->display, &ime->repeat);
        if (wl_display_flush(ime->display) < 0)
        {
            if (errno != EAGAIN)
            {
                wl_display_cancel_read(ime->display);
                break;
            }
            fds[0].events |= POLLOUT;
        }
        const uint64_t now = gui_now_ms();
        int timeout = gui_pace_timeout(&ime->pace, &ime->repeat);
        timeout = sooner(timeout, ime->save_at, now);
        timeout = sooner(timeout, ime->draw_retry, now);
        if (ime->panel_fd < 0 && ime->panel_path[0])
        {
            timeout = sooner(timeout, ime->panel_retry, now);
        }
        int ready = poll(fds, 3, timeout);
        if (ready > 0 && (fds[0].revents & (POLLIN | POLLERR | POLLHUP)))
        {
            if (wl_display_read_events(ime->display) < 0)
            {
                break;
            }
        }
        else
        {
            wl_display_cancel_read(ime->display);
        }
        if (ready < 0 && errno != EINTR)
        {
            return fail("poll");
        }
        if (wl_display_dispatch_pending(ime->display) < 0)
        {
            break;
        }
        if (ready > 0 && fds[1].revents)
        {
            return 0;
        }
        if (ready > 0 && fds[2].revents && fds[2].fd == ime->panel_fd)
        {
            panel_read(ime);
        }
        gui_key repeated;
        if (gui_pace_answered(&ime->pace) && gui_repeat_fire(&ime->repeat, ime->mods, gui_now_ms(), &repeated))
        {
            /* Only what is composed repeats: a held Backspace stops at its start. */
            if (!ime->active || !ime_engine_composing(&ime->engine) || !engine_key(ime, &repeated))
            {
                gui_repeat_stop(&ime->repeat);
            }
        }
        if (ime->save_at && gui_now_ms() >= ime->save_at)
        {
            learned_save(ime);
        }
    }
    if (wl_display_get_error(ime->display) == EPROTO)
    {
        errno = EPROTO;
        return fail("dispatch");
    }
    return 0; /* the compositor ended the session */
}

static void disconnect(struct ime* ime)
{
    drop_frame(ime);
    gui_shm_destroy(&ime->pools[ime->pool]);
    gui_pace_drop(&ime->pace);
    if (ime->popup)
    {
        zwp_input_popup_surface_v2_destroy(ime->popup);
    }
    if (ime->surface)
    {
        wl_surface_destroy(ime->surface);
    }
    if (ime->grab)
    {
        zwp_input_method_keyboard_grab_v2_release(ime->grab);
    }
    if (ime->keyboard)
    {
        zwp_virtual_keyboard_v1_destroy(ime->keyboard);
    }
    if (ime->method)
    {
        zwp_input_method_v2_destroy(ime->method);
    }
    if (ime->keyboard_manager)
    {
        zwp_virtual_keyboard_manager_v1_destroy(ime->keyboard_manager);
    }
    if (ime->manager)
    {
        zwp_input_method_manager_v2_destroy(ime->manager);
    }
    if (ime->pointer)
    {
        wl_pointer_destroy(ime->pointer);
    }
    if (ime->seat)
    {
        wl_seat_destroy(ime->seat);
    }
    if (ime->shm)
    {
        wl_shm_destroy(ime->shm);
    }
    if (ime->compositor)
    {
        wl_compositor_destroy(ime->compositor);
    }
    if (ime->registry)
    {
        wl_registry_destroy(ime->registry);
    }
    if (ime->display)
    {
        wl_display_flush(ime->display);
        wl_display_disconnect(ime->display);
    }
}

int main(int argc, char** argv)
{
    static struct ime ime;
    const char *dictionary = DICTIONARY, *font_dir = NULL, *learned = NULL;
    ime.panel_fd = ime.panel_label = -1;
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--dict") && index + 1 < argc)
        {
            dictionary = argv[++index];
        }
        else if (!strcmp(argv[index], "--font-dir") && index + 1 < argc)
        {
            font_dir = argv[++index];
        }
        else if (!strcmp(argv[index], "--learned") && index + 1 < argc)
        {
            learned = argv[++index];
        }
        else if (!strcmp(argv[index], "--trace"))
        {
            ime.trace = gui_reporting();
        }
        else
        {
            fprintf(stderr, "usage: wlime [--dict PATH] [--font-dir DIR] [--learned PATH|-] [--trace]\n");
            return 2;
        }
    }
    umask(077); /* what a user writes is nobody else's */
    signal(SIGPIPE, SIG_IGN);
    if (pipe2(stop_pipe, O_CLOEXEC | O_NONBLOCK))
    {
        return fail("pipe");
    }
    struct sigaction stop = {.sa_handler = on_stop};
    sigaction(SIGTERM, &stop, NULL);
    sigaction(SIGINT, &stop, NULL);
    char* data;
    size_t size;
    errno = gui_read_file(dictionary, DICTIONARY_LIMIT, &data, &size);
    if (errno)
    {
        return fail("dictionary");
    }
    if (ime_dict_open(&ime.dict, data, size))
    {
        errno = EINVAL;
        return fail("dictionary");
    }
    if (ime_learn_init(&ime.learn) || ime_engine_init(&ime.engine, &ime.dict, &ime.learn))
    {
        return fail("memory");
    }
    learned_open(&ime, learned);
    gui_font_data* fonts = gui_font_data_load(font_dir);
    if (fonts)
    {
        ime.panel.fonts = gui_font_data_open(fonts, GUI_FACE_UI, IME_FONT);
        ime.panel.small = gui_font_data_open(fonts, GUI_FACE_UI, OK_THEME_FONT_STATUS);
    }
    if (!ime.panel.fonts || !ime.panel.small)
    {
        return fail("fonts");
    }
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime
        && snprintf(ime.panel_path, sizeof(ime.panel_path), "%s/panel.sock", runtime) >= (int)sizeof(ime.panel_path))
    {
        ime.panel_path[0] = 0;
    }
    int status = connect_session(&ime);
    if (!status)
    {
        gui_report(
            "OK_IME ready syllables=%u characters=%u bytes=%lu learned=%d\n",
            (unsigned)ime.dict.syllables,
            (unsigned)ime.dict.characters,
            (unsigned long)size,
            ime.learn.count
        );
        status = run(&ime);
        learned_save(&ime);
    }
    disconnect(&ime);
    if (ime.panel_fd >= 0)
    {
        close(ime.panel_fd);
    }
    gui_fontset_close(ime.panel.fonts);
    gui_fontset_close(ime.panel.small);
    gui_font_data_free(fonts);
    ime_engine_free(&ime.engine);
    ime_learn_free(&ime.learn);
    free(data);
    if (status || gui_reporting())
    {
        gui_message("OK_IME exit=%d\n", status);
    }
    return status;
}
