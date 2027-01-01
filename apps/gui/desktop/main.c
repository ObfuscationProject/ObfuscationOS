/*
 * wldesktop: the desktop shell
 * (docs/DESKTOP_SHELL.md): the wallpaper, the panel with the launcher, the
 * task list, the input-method slot, the network state, the clock and the
 * power menu. The native session service owns launched programs.
 *
 *   wldesktop [--sessiond PATH] [--font-dir DIR] [--entries DIR] [--net-state PATH]
 *             [--input-method PATH]
 *
 * It starts the input method's engine once, when the image has one.
 *
 * On Wayland SIGTERM ends the session in order: every program gets SIGTERM, two seconds,
 * then SIGKILL; exit status 0. A fault offers to reopen the launcher entry.
 *
 * Markers (tests/desktop/shell_reference.c redraws a frame from its STATE):
 *   OK_DESKTOP ready output=WxH entries=N skipped=N session=N
 *   OK_DESKTOP skip=FILE
 *   OK_DESKTOP frame=F surface=NAME size=WxH digest=0x... locale=L style=S STATE
 *   OK_DESKTOP open=menu|power|volume|confirm|notice|sheet / close=...
 *   OK_DESKTOP start=ID pid=P result=0|E / exit pid=P id=ID|- status=S
 *   OK_DESKTOP request=lock|logout|reboot|shutdown result=ok|CODE
 *   OK_DESKTOP exit=N programs=N | fail=STEP errno=E
 */
#define _GNU_SOURCE
#define OK_GUI_STARTUP_REPORTS
#include "../../../lib/audio/protocol.h"
#include "../../disks/client.h"
#include "../../lib/startup.h"
#include "../calendar.h"
#include "../clock/schedule.h"
#include "../local_clock.h"
#include "../media.h"
#include "../session/fault.h"
#include "client.h"
#include "desktop.h"
#include "notify.h"

#include <sys/statvfs.h>
#ifdef OK_GUI_NATIVE
#include "../screenshot/shortcut.h"
#include "../session/native.h"
#include "access.h"
#include "recent.h"
#include "shortcuts.h"
#include "workspace.h"
#else
#include "programs.h"
#endif
#include "filewatch.h"
#include "shell.h"

#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NOTICE_SECONDS 6
#define INPUT_METHOD "/bin/wlime"
#define INPUT_METHOD_ENTRY DK_MAX_ENTRIES /* its place in the program table: no launcher entry */
#define REFRESH_MS 5000
/* A choice made in Settings shows at once. */
#define SETTINGS_REFRESH_MS 1000
#define STOP_GRACE_MS 2000

enum
{
    SURFACE_BACKGROUND,
    SURFACE_PANEL,
    SURFACE_MENU,
    SURFACE_POWER,
    SURFACE_CONFIRM,
    SURFACE_NOTICE,
    SURFACE_VOLUME,
    SURFACE_INBOX,
    SURFACE_SHEET,
    SURFACES
};

static const char* const surface_names[SURFACES] =
    {"background", "panel", "menu", "power", "confirm", "notice", "volume", "inbox", "sheet"};

struct desktop;

struct surface
{
    struct desktop* desktop;
    gui_layer* layer;
    int kind, width, height;
    int shown; /* since it was opened */
    /* Of the frame on its way: what was drawn, not what holds when it shows. */
    gui_locale locale;
    gui_name_style style;
    char* state;
};

struct file_stamp
{
    long long size, seconds, nanoseconds, inode;
};

struct panel_picture
{
    struct dk_layout layout;
    uint32_t id[DK_MAX_TASKS], state[DK_MAX_TASKS];
    char pins[DK_PINS][32];
};

enum
{
    SYSTEM_SETTINGS,
    USER_SETTINGS,
    STORE,
    NETWORK,
    TIME_ZONE,
    WATCH_COUNT
};

struct desktop
{
    gui_shell* shell;
    dk_fonts fonts;
    dk_entry* entries;
    int store_loaded;
    int entry_count;
    const char* store_root;
    struct surface surfaces[SURFACES];
    int wallpaper;
    dk_panel panel;
    struct gui_clock clock;
    dk_sheet sheet;
    clock_schedule reminders;
    clock_request request;
    struct panel_picture drawn, visible;
    dk_menu menu;
    dk_powermenu power;
    dk_confirm confirm;
    dk_notice notice;
    dk_inbox inbox;
    struct sockaddr_un notify_address;
    int note_listener, note_fd, note_action, low, lookup;
    pid_t note_pid;
    char note_line[176], note_body[160];
    size_t note_used;
    uint64_t note_deadline, space_due;
    int listed, overflow, waiting, operation;
    uint64_t close_deadline;
    int leaving; /* sessiond granted a log out, restart or shut down */
    uint64_t notice_due, media_due;
    struct media_snapshot media;
    int media_seen;
    struct disk_client disk;
    struct disk_request mount;
    int sliding, volume_focus;
    int faults[DK_MAX_ENTRIES], fault_count;
    dk_net net;
    int probe_pending;
    const char *sessiond, *net_path;
    unsigned session;
    struct sc_call call, appearance;
    char reported[SS_LOOK_SIZE];
#ifdef OK_GUI_NATIVE
    int control, pending, entry, lock_queued;
    dk_spaces spaces;
    gui_shortcuts keys;
    struct gui_recent recent;
    char document[GUI_RECENT_PATH], key_path[108];
    int key_listener, key_fd, zone, hover_x, local_switch;
    unsigned access;
    uint32_t key_pid, hover, switch_origin;
    uint64_t hover_due, preview_due, key_due;
    struct native_fault event;
    size_t received;
#else
    pg_table programs;
#endif
    const char* input_method;
    int im_listen, im_fd, mixer;
    char im_path[108], im_line[96];
    size_t im_used;
    struct file_stamp settings[2];
    gui_file_watch watches[WATCH_COUNT];
    struct file_stamp net_stamp;
    uint64_t refresh_due, minute_due;
    int popup_was; /* the popup a press on the panel just dismissed */
};

static int signal_pipe[2] = {-1, -1};

static int fail(const char* step)
{
    gui_message("OK_DESKTOP fail=%s errno=%d\n", step, errno);
    return 1;
}

static void on_signal(int number)
{
    int saved = errno;
    char byte = (char)number;
    (void)!write(signal_pipe[1], &byte, 1);
    errno = saved;
}

/* ---- surfaces -------------------------------------------------------------------- */

static void schedule(struct desktop* d);

static void close_surface(struct desktop* d, int kind)
{
    struct surface* s = &d->surfaces[kind];
    if (!s->layer)
    {
        return;
    }
    gui_layer_close(s->layer);
    s->layer = NULL;
    if (kind == SURFACE_CONFIRM)
    {
        dk_confirm_close(&d->confirm);
    }
    gui_report("OK_DESKTOP close=%s\n", surface_names[kind]);
}

static void panel_changed(struct desktop* d)
{
    if (d->surfaces[SURFACE_PANEL].layer)
    {
        gui_layer_redraw(d->surfaces[SURFACE_PANEL].layer);
    }
}

/* Which panel button a popup belongs to. */
static void set_open(struct desktop* d, int hit)
{
    if (d->panel.open != hit)
    {
        d->panel.open = hit;
        panel_changed(d);
    }
}

static void close_popups(struct desktop* d)
{
    close_surface(d, SURFACE_SHEET);
#ifdef OK_GUI_NATIVE
    d->preview_due = d->hover_due = 0;
    d->switch_origin = d->hover = 0;
    d->zone = d->local_switch = 0;
    d->keys.super_down = 0;
#endif
    close_surface(d, SURFACE_MENU);
    close_surface(d, SURFACE_POWER);
    close_surface(d, SURFACE_CONFIRM);
    close_surface(d, SURFACE_VOLUME);
    close_surface(d, SURFACE_INBOX);
    d->sliding = d->volume_focus = 0;
    set_open(d, DK_HIT_NONE);
}

static int sound_granted(void)
{
    struct stat st;
    return getenv(AUDIO_CHANNEL) && !stat(AUDIO_GRANT, &st);
}

static void stop_mixer_watch(struct desktop* d)
{
    gui_shell_unwatch(d->shell, d->mixer);
    close(d->mixer);
    d->mixer = -1;
}

static void sound(struct desktop* d, enum audio_action action, int value)
{
    struct audio_state state = {0};
    int available = sound_granted();
    if (available && action == AUDIO_GET && d->mixer < 0 && (d->mixer = audio_watch(&state)) >= 0)
    {
        if (gui_shell_watch(d->shell, d->mixer, POLLIN))
        {
            close(d->mixer);
            d->mixer = -1;
        }
    }
    else if (available)
    {
        available = !audio_control(action, NULL, value, &state);
    }
    if (!available && d->mixer >= 0)
    {
        stop_mixer_watch(d);
    }
    if (d->mixer < 0 && getenv(AUDIO_CHANNEL) && d->refresh_due == UINT64_MAX)
    {
        d->refresh_due = gui_now_ms() + REFRESH_MS;
        schedule(d);
    }
    if (available != d->panel.sound || state.master.volume != d->panel.volume || state.master.muted != d->panel.muted)
    {
        d->panel.sound = available;
        d->panel.volume = state.master.volume;
        d->panel.muted = state.master.muted;
        panel_changed(d);
        if (d->surfaces[SURFACE_VOLUME].layer)
        {
            if (!available)
            {
                close_popups(d);
            }
            else
            {
                gui_layer_redraw(d->surfaces[SURFACE_VOLUME].layer);
            }
        }
    }
}

static void describe(struct surface* s, char* out, size_t capacity)
{
    struct desktop* d = s->desktop;
    switch (s->kind)
    {
        case SURFACE_SHEET:
            dk_sheet_describe(&d->sheet, out, capacity);
            break;
        case SURFACE_BACKGROUND:
            snprintf(out, capacity, "wallpaper=%d", d->wallpaper);
            break;
        case SURFACE_INBOX:
        {
            dk_inbox* box = &d->inbox;
            size_t used =
                (size_t)snprintf(out, capacity, "quiet=%d selected=%d count=%d", box->quiet, box->selected, box->count);
            for (int i = 0; i < box->count && used < capacity; i++)
            {
                dk_item* item = &box->items[i];
                char title[192], body[320];
                gui_hex(title, item->notice.title, strlen(item->notice.title));
                gui_hex(body, item->notice.body, strlen(item->notice.body));
                used += (size_t)
                    snprintf(out + used, capacity - used, " %d %s %s", !!item->reopen[0], title, body[0] ? body : "-");
            }
            break;
        }
        case SURFACE_VOLUME:
#ifdef OK_GUI_NATIVE
            snprintf(out, capacity, "volume=%d muted=%d focus=%d", d->panel.volume, d->panel.muted, d->volume_focus);
#else
            snprintf(out, capacity, "volume=%d muted=%d", d->panel.volume, d->panel.muted);
#endif
            break;
        case SURFACE_PANEL:
            dk_panel_describe(&d->panel, out, capacity);
            break;
        case SURFACE_MENU:
            snprintf(out, capacity, "selected=%d", d->menu.selected);
            break;
        case SURFACE_POWER:
            snprintf(out, capacity, "selected=%d", d->power.selected);
            break;
        case SURFACE_CONFIRM:
        {
            int pressed = d->confirm.ui.widgets[0].pressed ? 0 : d->confirm.ui.widgets[1].pressed ? 1 : -1;
            snprintf(
                out,
                capacity,
                "what=%d windows=%d focus=%d pressed=%d",
                (int)d->confirm.what,
                d->confirm.windows,
                d->confirm.ui.focus,
                pressed
            );
            break;
        }
        default:
        {
            char title[2 * sizeof(d->notice.title)], body[2 * sizeof(d->notice.body)];
            gui_hex(title, d->notice.title, strlen(d->notice.title));
            gui_hex(body, d->notice.body, strlen(d->notice.body));
            snprintf(
                out,
                capacity,
                "title=%s body=%s fault=%d pressed=%d%s",
                title,
                body[0] ? body : "-",
                d->notice.fault,
                d->notice.pressed,
                d->notice.review ? " media=1" : ""
            );
            break;
        }
    }
}

static void draw(void* user, gui_canvas* canvas)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    s->width = canvas->width;
    s->height = canvas->height;
#ifdef OK_GUI_NATIVE
    canvas->contrast = (d->access & GUI_CONTRAST) != 0;
#endif
    switch (s->kind)
    {
        case SURFACE_SHEET:
            dk_sheet_draw(&d->sheet, &d->fonts, canvas);
            break;
        case SURFACE_BACKGROUND:
            gui_wallpaper_draw(canvas, d->wallpaper, d->fonts.data);
            break;
        case SURFACE_INBOX:
            dk_inbox_draw(&d->inbox, &d->fonts, canvas);
            break;
        case SURFACE_VOLUME:
            dk_volume_draw(d->panel.volume, d->panel.muted, &d->fonts, canvas);
#ifdef OK_GUI_NATIVE
            dk_volume_focus(canvas, d->volume_focus);
#endif
            break;
        case SURFACE_PANEL:
            d->panel.width = canvas->width;
            memcpy(d->drawn.pins, d->panel.pins, sizeof(d->drawn.pins));
            d->drawn.layout = dk_panel_layout(&d->panel, &d->fonts);
            for (int i = 0; i < d->panel.task_count; ++i)
            {
                d->drawn.id[i] = d->panel.tasks[i].id;
                d->drawn.state[i] = d->panel.tasks[i].state;
            }
            dk_panel_draw(&d->panel, &d->fonts, d->entries, d->entry_count, canvas);
            break;
        case SURFACE_MENU:
            dk_menu_draw(&d->menu, &d->fonts, canvas);
            break;
        case SURFACE_POWER:
            dk_power_draw(&d->power, &d->fonts, canvas);
            break;
        case SURFACE_CONFIRM:
            dk_confirm_draw(&d->confirm, &d->fonts, canvas);
            break;
        default:
            if (d->notice.fault)
            {
                const dk_entry* entry = &d->entries[d->faults[0]];
                snprintf(d->notice.title, sizeof(d->notice.title), "%s", dk_entry_name(entry));
                snprintf(
                    d->notice.body,
                    sizeof(d->notice.body),
                    "%s",
                    gui_text("It closed unexpectedly.", "程序意外退出了。")
                );
            }
            dk_notice_draw(&d->notice, &d->fonts, canvas);
            break;
    }
    if (!gui_reporting())
    {
        return;
    }
    s->locale = gui_names_locale();
    s->style = gui_names_style();
    if (!s->state)
    {
        s->state = malloc(DK_LINE);
    }
    if (s->state)
    {
        describe(s, s->state, DK_LINE);
    }
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct surface* s = user;
    if (s->kind == SURFACE_PANEL)
    {
        s->desktop->visible = s->desktop->drawn;
        if (!s->shown)
        {
            if (OK_STARTUP_TRACE || gui_reporting())
            {
                startup_mark("shell", "ready", "-");
            }
            /* Queue one status check without resetting the periodic timer. */
            s->desktop->probe_pending = 1;
            schedule(s->desktop);
        }
    }
    s->shown = 1;
#if OK_STARTUP_TRACE
    if (s->kind == SURFACE_MENU)
    {
        STARTUP_ONCE("shell", "menu-ready");
    }
#endif
    if (s->kind == SURFACE_CONFIRM)
    {
        s->desktop->confirm.presented = 1;
    }
    gui_report(
        "OK_DESKTOP frame=%u surface=%s size=%dx%d digest=0x%08x locale=%d style=%d %s\n",
        frame,
        surface_names[s->kind],
        s->width,
        s->height,
        digest,
        (int)s->locale,
        (int)s->style,
        s->state ? s->state : ""
    );
}

static void surface_key(void* user, const gui_key* key);
static void surface_button(void* user, int x, int y, uint32_t button, int pressed);
static void surface_motion(void* user, int x, int y);
static void surface_wheel(void* user, int x, int y, int steps);

static void dismissed(void* user)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    if (s->kind == SURFACE_NOTICE)
    {
        close_surface(d, SURFACE_NOTICE);
        return;
    }
    /* The press that dismisses a popup may be the one on its own button. */
    d->popup_was = d->panel.open;
    close_popups(d);
}

static void surface_closed(void* user)
{
    struct surface* s = user;
    if (s->kind == SURFACE_BACKGROUND || s->kind == SURFACE_PANEL)
    {
        gui_shell_quit(s->desktop->shell, 1); /* no desktop without them */
    }
    else
    {
        dismissed(s);
    }
}

static void surface_cancel(void* user)
{
    struct surface* s = user;
    if (s->kind == SURFACE_SHEET)
    {
        s->desktop->sheet.pressed = -1;
    }
    if (s->kind == SURFACE_VOLUME)
    {
        s->desktop->sliding = 0;
    }
    if (s->kind == SURFACE_NOTICE && s->layer && s->desktop->notice.pressed)
    {
        s->desktop->notice.pressed = DK_NONE;
        gui_layer_redraw(s->layer);
    }
    if (s->kind == SURFACE_CONFIRM && s->layer)
    {
        gui_ui_pointer_cancel(&s->desktop->confirm.ui);
        if (s->desktop->confirm.ui.dirty)
        {
            gui_layer_redraw(s->layer);
        }
    }
}

#ifdef OK_GUI_NATIVE
static void panel_leave(void* user);

static void surface_key_cancel(void* user)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    d->keys.super_down = 0;
    if (s->kind == SURFACE_SHEET && d->local_switch)
    {
        close_popups(d);
    }
}
#endif

static int open_surface(struct desktop* d, int kind, const gui_layer_options* options)
{
    static const gui_layer_handlers handlers = {
        .draw = draw,
#ifdef OK_GUI_NATIVE
        .leave = panel_leave,
        .key_cancel = surface_key_cancel,
#endif
        .key = surface_key,
        .pointer_button = surface_button,
        .pointer_cancel = surface_cancel,
        .pointer_motion = surface_motion,
        .wheel = surface_wheel,
        .presented = presented,
        .dismissed = dismissed,
        .closed = surface_closed
    };
    struct surface* s = &d->surfaces[kind];
    s->desktop = d;
    s->kind = kind;
    s->shown = 0;
    s->layer = gui_layer_open(d->shell, options, &handlers, s);
    if (!s->layer)
    {
        return -1;
    }
    if (kind > SURFACE_PANEL)
    {
        gui_report("OK_DESKTOP open=%s\n", surface_names[kind]);
    }
    return 0;
}

static int entry_index(const dk_entry* old, const dk_entry* entries, int count)
{
    for (int i = 0; i < count; ++i)
    {
        if (!strcmp(old->id, entries[i].id) && !strcmp(old->owner, entries[i].owner))
        {
            return i;
        }
    }
    return -1;
}

/* A command or crash notice may outlive a change in menu order. */
static int moved(const struct desktop* d, int old, const dk_entry* entries, int count)
{
    if (old < 0 || old >= d->entry_count)
    {
        return old;
    }
    return entry_index(&d->entries[old], entries, count);
}

#ifdef OK_GUI_NATIVE
static int update_pins(struct desktop* d, const gui_settings_view* view);
#endif

static int refresh_entries_view(struct desktop* d, const gui_settings_view* view)
{
    if (!d->store_root)
    {
        return 0;
    }
    dk_entry* entries = malloc(DK_MAX_ENTRIES * sizeof(*entries));
    if (!entries)
    {
        return 0;
    }
    int count = 0;
    for (int i = 0; i < d->entry_count; ++i)
    {
        if (!d->entries[i].owner[0])
        {
            entries[count++] = d->entries[i];
        }
    }
    count = dk_store_load(d->store_root, entries, count, DK_MAX_ENTRIES, d->entries, d->entry_count);
    d->store_loaded = 1;
    if (count == d->entry_count && (!count || !memcmp(d->entries, entries, (size_t)count * sizeof(*entries))))
    {
        free(entries);
        return 0;
    }
#ifdef OK_GUI_NATIVE
    if (d->pending == NATIVE_RUN || d->pending == NATIVE_DOCUMENT)
    {
        d->entry = moved(d, d->entry, entries, count);
    }
#else
    for (int i = 0; i < d->programs.count; ++i)
    {
        pg_child* child = &d->programs.children[i];
        child->entry = moved(d, child->entry, entries, count);
    }
#endif
    int kept = 0;
    for (int i = 0; i < d->fault_count; ++i)
    {
        int next = moved(d, d->faults[i], entries, count);
        if (next >= 0)
        {
            d->faults[kept++] = next;
        }
    }
    d->fault_count = kept;
    if (d->notice.fault)
    {
        close_surface(d, SURFACE_NOTICE);
    }
    int selected = moved(d, d->menu.selected, entries, count);
    /* Transfer pictures retained across a change in menu order. */
    for (int i = 0; i < d->entry_count; ++i)
    {
        if (d->entries[i].pixels)
        {
            int next = moved(d, i, entries, count);
            if (next >= 0 && entries[next].pixels == d->entries[i].pixels)
            {
                d->entries[i].pixels = NULL;
            }
        }
    }
    dk_entries_free(d->entries, d->entry_count);
    free(d->entries);
    dk_entry* kept_entries = realloc(entries, (size_t)(count ? count : 1) * sizeof(*entries));
    d->entries = kept_entries ? kept_entries : entries;
    d->entry_count = count;
#ifdef OK_GUI_NATIVE
    if (d->spaces.count)
    {
        update_pins(d, view);
    }
#endif
    d->menu =
        (dk_menu){.entries = d->entries, .count = count, .selected = selected >= 0 && selected < count ? selected : 0};
    panel_changed(d);
    return 1;
}

static int refresh_entries(struct desktop* d)
{
    return refresh_entries_view(d, NULL);
}

static void open_popup(struct desktop* d, int kind)
{
    gui_layer_options options = {
        .layer = GUI_LAYER_OVERLAY,
        .keyboard = GUI_KEYBOARD_EXCLUSIVE,
        .transparent = 1,
        .top = OK_THEME_PANEL_HEIGHT + 6,
        .left = 8,
        .right = 8
    };
    close_popups(d);
    if (kind == SURFACE_MENU)
    {
        STARTUP_ONCE("shell", "menu-start");
        refresh_entries(d);
        STARTUP_ONCE("shell", "menu-entries");
        d->menu = (dk_menu){.entries = d->entries, .count = d->entry_count};
        options.anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_LEFT;
        dk_menu_size(&d->menu, &options.width, &options.height);
        set_open(d, DK_HIT_MENU);
    }
    else if (kind == SURFACE_INBOX)
    {
        options.anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_RIGHT;
        options.width = 374;
        options.height = 346;
        d->inbox.selected = 0;
        d->inbox.prefix.text[0] = 0;
        d->fault_count = 0;
        d->panel.unread = 0;
        panel_changed(d);
        close_surface(d, SURFACE_NOTICE);
        set_open(d, DK_HIT_INBOX);
    }
    else if (kind == SURFACE_VOLUME)
    {
        options.anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_RIGHT;
        options.width = 240;
        options.height = 90;
        set_open(d, DK_HIT_SOUND);
    }
    else if (kind == SURFACE_POWER)
    {
        d->power = (dk_powermenu){0};
        options.anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_RIGHT;
        dk_power_size(&options.width, &options.height);
        set_open(d, DK_HIT_POWER);
    }
    else
    {
        int width, height;
        gui_shell_output(d->shell, &width, &height);
        dk_confirm_size(&options.width, &options.height);
        options.anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_LEFT;
        options.left = width > options.width ? (width - options.width) / 2 : 0;
        options.top = height > options.height ? (height - options.height) / 3 : 0;
    }
    if (open_surface(d, kind, &options))
    {
        close_popups(d);
    }
    else if (kind == SURFACE_MENU && d->store_root && d->watches[STORE].fd < 0)
    {
        d->refresh_due = gui_now_ms();
        schedule(d);
    }
}

static void open_notice(struct desktop* d)
{
    gui_layer_options options = {
        .layer = GUI_LAYER_OVERLAY,
        .anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_RIGHT,
        .keyboard = GUI_KEYBOARD_NONE,
        .transparent = 1,
        .buffers = 1,
        .right = 16,
        .top = OK_THEME_PANEL_HEIGHT + 16
    };
    dk_notice_size(&d->notice, &d->fonts, &options.width, &options.height);
    if (!open_surface(d, SURFACE_NOTICE, &options))
    {
        sound(d, AUDIO_NOTICE, 0);
    }
}

static void remember(struct desktop* d, const dk_notice* item, const char* reopen)
{
    dk_remember(&d->inbox, item, reopen);
    if (d->surfaces[SURFACE_INBOX].layer)
    {
        gui_layer_redraw(d->surfaces[SURFACE_INBOX].layer);
    }
    else
    {
        d->panel.unread = 1;
        panel_changed(d);
    }
}

static void post_item(struct desktop* d, dk_notice item, const char* title, const char* body, const char* reopen)
{
    snprintf(item.title, sizeof(item.title), "%s", title);
    snprintf(item.body, sizeof(item.body), "%s", body);
    remember(d, &item, reopen);
    if (d->inbox.quiet || d->surfaces[SURFACE_INBOX].layer || (d->notice.fault && d->surfaces[SURFACE_NOTICE].layer))
    {
        return;
    }
    close_surface(d, SURFACE_NOTICE);
    d->notice = item;
    d->notice_due = gui_now_ms() + NOTICE_SECONDS * 1000;
    open_notice(d);
    schedule(d);
}

static void post(struct desktop* d, const char* title, const char* body, const char* reopen)
{
    post_item(d, (dk_notice){0}, title, body, reopen);
}

static void notify(struct desktop* d, const char* title, const char* body)
{
    post(d, title, body, NULL);
}

static void post_program(struct desktop* d, int entry)
{
    if (entry < 0 || entry >= d->entry_count)
    {
        return;
    }
    dk_entry* program = &d->entries[entry];
    if (dk_post_allowed(&d->inbox, program->id, gui_now_ms()))
    {
        post(d, dk_entry_name(program), d->note_body, d->note_action ? program->id : NULL);
    }
}

/* Keep faults on the user's non-focusing layer, including across a lock. */
static void show_fault(struct desktop* d)
{
    if (!d->inbox.quiet && !d->surfaces[SURFACE_INBOX].layer && d->fault_count && !d->surfaces[SURFACE_NOTICE].layer
        && !d->waiting && !d->leaving)
    {
        d->notice = (dk_notice){.fault = 1};
        d->notice_due = 0;
        open_notice(d);
    }
}

static void queue_fault(struct desktop* d, int entry)
{
    if (entry < 0 || entry >= d->entry_count || d->leaving)
    {
        return;
    }
    for (int i = 0; i < d->fault_count; ++i)
    {
        if (d->faults[i] == entry)
        {
            return;
        }
    }
    dk_notice item = {0};
    snprintf(item.title, sizeof(item.title), "%s", dk_entry_name(&d->entries[entry]));
    strcpy(item.body, gui_text("It closed unexpectedly.", "程序意外退出了。"));
    remember(d, &item, d->entries[entry].id);
    if (d->inbox.quiet || d->surfaces[SURFACE_INBOX].layer)
    {
        return;
    }
    d->faults[d->fault_count++] = entry;
    show_fault(d);
}

/* ---- programs ----------------------------------------------------------------------- */

static const char* program_id(const struct desktop* d, int entry)
{
    if (!gui_reporting())
    {
        return "-";
    }
    return entry == INPUT_METHOD_ENTRY            ? "input-method"
           : entry >= 0 && entry < d->entry_count ? d->entries[entry].id
                                                  : "-";
}

#ifdef OK_GUI_NATIVE
static int launching(const struct desktop* d)
{
    return d->pending == NATIVE_RUN || d->pending == NATIVE_DOCUMENT;
}

static void launch_busy(struct desktop* d)
{
    notify(
        d,
        gui_text("Session", "会话"),
        gui_text("A program is starting. Try again shortly.", "程序正在启动，请稍后重试。")
    );
}
#endif

static void program_failed(struct desktop* d, int entry, int code)
{
#ifdef OK_GUI_NATIVE
    if (code == EBUSY && launching(d))
    {
        launch_busy(d);
        return;
    }
#endif
    if (entry < 0)
    {
        return;
    }
    const char* body = code == ENOENT
                           ? gui_text("Program missing. Check Package Manager.", "找不到程序，请在软件包管理器中检查。")
                           : gui_text("Could not start. Try again.", "无法启动。请重试。");
    notify(
        d,
        entry == INPUT_METHOD_ENTRY ? gui_text("Input method", "输入法") : dk_entry_name(&d->entries[entry]),
        body
    );
}

static int ending(const struct desktop* d)
{
#ifdef OK_GUI_NATIVE
    return d->waiting || d->leaving || d->lock_queued || (d->pending && !launching(d));
#else
    return d->waiting || d->leaving || (d->call.fd >= 0 && d->call.request != SC_LOCK);
#endif
}

#ifdef OK_GUI_NATIVE
static int submit(struct desktop* d, unsigned action, int entry, unsigned shot, const char* topic)
{
    if (d->pending)
    {
        return EBUSY;
    }
    struct native_command command = {.action = action, .shot = shot};
    if (action == NATIVE_RUN || action == NATIVE_DOCUMENT)
    {
        if (entry < 0 || entry >= d->entry_count)
        {
            return EINVAL;
        }
        const char* exec = action == NATIVE_DOCUMENT ? d->document : d->entries[entry].exec;
        if (topic)
        {
            if (snprintf(command.exec, sizeof(command.exec), "%s=%s", exec, topic) >= (int)sizeof(command.exec))
            {
                return E2BIG;
            }
        }
        else
        {
            strcpy(command.exec, exec);
        }
        strcpy(command.id, d->entries[entry].id);
    }
    if (d->control < 0)
    {
        return ENOTCONN;
    }
    ssize_t n;
    do
    {
        n = write(d->control, &command, sizeof(command));
    } while (n < 0 && errno == EINTR);
    if (n != sizeof(command))
    {
        if (n > 0)
        {
            shutdown(d->control, SHUT_RDWR);
        }
        return n < 0 ? errno : EIO;
    }
    d->pending = action;
    d->entry = entry;
    return 0;
}
#endif

static void start_at(struct desktop* d, int entry, const char* path)
{
    if (ending(d) || d->surfaces[SURFACE_CONFIRM].layer)
    {
        return;
    }
    if (entry != INPUT_METHOD_ENTRY && !dk_entry_active(d->store_root, &d->entries[entry]))
    {
        dk_entry previous = d->entries[entry];
        refresh_entries(d);
        entry = entry_index(&previous, d->entries, d->entry_count);
        if (entry < 0 || !dk_entry_active(d->store_root, &d->entries[entry]))
        {
            notify(
                d,
                dk_entry_name(&previous),
                gui_text("Package changed. Reopen the Desktop menu.", "软件包已变更，请重新打开桌面菜单。")
            );
            return;
        }
    }
#ifdef OK_GUI_NATIVE
    if (path)
    {
        snprintf(d->document, sizeof(d->document), "%s", path);
    }
    int error = submit(d, path ? NATIVE_DOCUMENT : NATIVE_RUN, entry, 0, NULL);
    if (error)
    {
        program_failed(d, entry, error);
    }
#else
    char buffer[256], *argv[16] = {(char*)d->input_method};
    pg_child* child = NULL;
    errno = EINVAL;
    if (entry == INPUT_METHOD_ENTRY || dk_entry_argv(&d->entries[entry], buffer, sizeof(buffer), argv, 16) > 0)
    {
        if (path)
        {
            argv[1] = (char*)path;
            argv[2] = NULL;
        }
        child = pg_start(&d->programs, entry, argv, getenv("HOME"));
    }
    if (!child || gui_shell_watch(d->shell, child->status_fd, POLLIN))
    {
        int error = errno;
        gui_message("OK_DESKTOP start=%s pid=0 result=%d\n", program_id(d, entry), error);
        if (!child)
        {
            program_failed(d, entry, error);
        }
    }
#endif
}

static void start_program(struct desktop* d, int entry)
{
    start_at(d, entry, NULL);
}

#include "media_actions.h"

#ifndef OK_GUI_NATIVE
/* The exec pipe of a program: 1 when it runs. */
static int started(struct desktop* d, int fd, int entry, pid_t pid)
{
    gui_shell_unwatch(d->shell, fd);
    int error = pg_exec_result(fd);
    if (error || gui_reporting())
    {
        gui_message("OK_DESKTOP start=%s pid=%d result=%d\n", program_id(d, entry), (int)pid, error);
    }
    if (error)
    {
        program_failed(d, entry, error);
    }
    return !error;
}

static int exec_result(struct desktop* d, int fd)
{
    for (int index = 0; index < d->programs.count; ++index)
    {
        pg_child* child = &d->programs.children[index];
        if (child->status_fd != fd)
        {
            continue;
        }
        child->status_fd = -1;
        if (!started(d, fd, child->entry, child->pid))
        {
            child->entry = -1; /* its exit is not news */
        }
        return 1;
    }
    return 0;
}

static void reap(struct desktop* d)
{
    pid_t pid;
    int entry, status, fd;
    while (pg_reap(&d->programs, &pid, &entry, &status, &fd))
    {
        if (fd >= 0 && !started(d, fd, entry, pid)) /* it ended before the pipe was read */
        {
            entry = -1;
        }
        gui_report("OK_DESKTOP exit pid=%d id=%s status=%d\n", (int)pid, program_id(d, entry), status);
        unsigned fault = program_fault(status);
        if (entry >= 0 && entry < d->entry_count && fault)
        {
            struct sc_call report = {.fd = -1};
            sc_start(&report, d->sessiond, SC_FAULT, d->entries[entry].id, fault, NULL, 0);
            sc_stop(&report);
            queue_fault(d, entry);
        }
    }
}

#endif

/* ---- session requests ------------------------------------------------------------------- */

static const char* request_name(enum sc_request request)
{
    return request == SC_LOCK ? "lock" : request == SC_LOGOUT ? "logout" : request == SC_REBOOT ? "reboot" : "shutdown";
}

static void request_failed(struct desktop* d, enum sc_request request, const char* code)
{
    gui_message("OK_DESKTOP request=%s result=%s\n", request_name(request), code);
    const char* message = request == SC_LOCK     ? gui_text("Could not lock. Try again.", "锁屏失败，请重试。")
                          : request == SC_LOGOUT ? gui_text("Could not log out. Try again.", "注销失败，请重试。")
                          : request == SC_REBOOT ? gui_text("Could not restart. Try again.", "重启失败，请重试。")
                                                 : gui_text("Could not shut down. Try again.", "关机失败，请重试。");
    notify(d, gui_text("Desktop", "桌面"), message);
}

static void clock_reply(struct desktop* d, int entry);
#include "notification_service.h"

#ifdef OK_GUI_NATIVE
static void ask_session(struct desktop* d, enum sc_request request)
{
    unsigned action = request == SC_LOCK     ? NATIVE_LOCK
                      : request == SC_LOGOUT ? NATIVE_LOGOUT
                      : request == SC_REBOOT ? NATIVE_REBOOT
                                             : NATIVE_SHUTDOWN;
    if (submit(d, action, -1, 0, NULL))
    {
        request_failed(d, request, "unavailable");
    }
}

static void session_reply(struct desktop* d)
{
    size_t need = d->received ? sizeof(d->event) - d->received : 1;
    ssize_t n = read(d->control, (char*)&d->event + d->received, need);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
    {
        return;
    }
    if (n <= 0)
    {
        gui_shell_quit(d->shell, 1);
        return;
    }
    char reply = d->event.tag;
    if (reply == '!' || reply == '?')
    {
        d->received += (size_t)n;
        if (d->received == sizeof(d->event))
        {
            if (!d->store_loaded)
            {
                refresh_entries(d);
            }
            d->received = 0;
            if (reply == '?')
            {
                if (!d->lookup)
                {
                    return;
                }
                int lookup = d->lookup;
                d->lookup = 0;
                if (lookup == CLOCK_ABANDONED)
                {
                    return;
                }
                int entry = -1;
                for (int i = 0; i < d->entry_count; i++)
                {
                    if (!strncmp(d->entries[i].id, d->event.id, sizeof(d->event.id)))
                    {
                        entry = i;
                        break;
                    }
                }
                if (lookup == CLOCK_IDENTIFY)
                {
                    clock_reply(d, entry);
                }
                else
                {
                    post_program(d, entry);
                }
                return;
            }
            for (int i = 0; i < d->entry_count; ++i)
            {
                if (!strncmp(d->entries[i].id, d->event.id, sizeof(d->entries[i].id)))
                {
                    queue_fault(d, i);
                    break;
                }
            }
        }
        return;
    }
    if ((reply != '+' && reply != '-') || !d->pending)
    {
        gui_shell_quit(d->shell, 1);
        return;
    }
    int action = d->pending;
    d->pending = 0;
    if (action == NATIVE_RUN || action == NATIVE_DOCUMENT)
    {
        if (reply != '+')
        {
            program_failed(d, d->entry, EIO);
        }
        gui_report("OK_DESKTOP start=%s result=%d\n", program_id(d, d->entry), reply == '+' ? 0 : EIO);
        if (d->lock_queued)
        {
            d->lock_queued = 0;
            ask_session(d, SC_LOCK);
        }
        return;
    }
    enum sc_request request = action == NATIVE_LOCK     ? SC_LOCK
                              : action == NATIVE_LOGOUT ? SC_LOGOUT
                              : action == NATIVE_REBOOT ? SC_REBOOT
                                                        : SC_SHUTDOWN;
    if (reply != '+')
    {
        request_failed(d, request, "refused");
        return;
    }
    gui_report("OK_DESKTOP request=%s result=ok\n", request_name(request));
    d->leaving = request != SC_LOCK;
}
#else
static void drop_call(struct desktop* d)
{
    if (d->call.fd >= 0)
    {
        gui_shell_unwatch(d->shell, d->call.fd);
    }
    sc_stop(&d->call);
}

static void ask_session(struct desktop* d, enum sc_request request)
{
    char code[32];
    drop_call(d);
    int error = sc_start(&d->call, d->sessiond, request, NULL, d->session, NULL, 0);
    if (!error && gui_shell_watch(d->shell, d->call.fd, POLLIN))
    {
        error = errno;
    }
    if (!error)
    {
        return;
    }
    sc_stop(&d->call);
    snprintf(code, sizeof(code), "errno-%d", error);
    request_failed(d, request, code);
}

static void session_reply(struct desktop* d)
{
    struct sc_reply reply;
    enum sc_request request = d->call.request;
    int fd = d->call.fd;
    if (!sc_read(&d->call, &reply))
    {
        return;
    }
    gui_shell_unwatch(d->shell, fd);
    sc_stop(&d->call);
    if (reply.kind == SC_OK)
    {
        gui_report("OK_DESKTOP request=%s result=ok\n", request_name(request));
        d->leaving |= request != SC_LOCK;
    }
    else
    {
        request_failed(d, request, reply.kind == SC_ERROR ? reply.text : "closed");
    }
}

#endif

static int open_windows(struct desktop* d)
{
    return d->listed && !d->overflow ? d->panel.task_count : -1;
}

static int session_processes(void)
{
    /* Only the session manager can check the session job. Children omit descendants. */
    return -1;
}

static void confirm_power(struct desktop* d, int what, int windows)
{
    open_popup(d, SURFACE_CONFIRM);
    if (d->surfaces[SURFACE_CONFIRM].layer && dk_confirm_open(&d->confirm, &d->fonts, (enum dk_power)what, windows))
    {
        close_popups(d);
    }
}

static void choose_power(struct desktop* d, int what)
{
    if (ending(d))
    {
        return;
    }
#ifdef OK_GUI_NATIVE
    if (launching(d))
    {
        close_popups(d);
        if (what == DK_LOCK)
        {
            d->lock_queued = 1;
        }
        else
        {
            launch_busy(d);
        }
        return;
    }
#endif
    if (what == DK_LOCK)
    {
        close_popups(d);
        ask_session(d, SC_LOCK);
        return;
    }
    confirm_power(d, what, open_windows(d));
}

static const enum sc_request requests[DK_POWERS] = {SC_LOCK, SC_LOGOUT, SC_REBOOT, SC_SHUTDOWN};

static void check_leave(struct desktop* d)
{
    if (!d->waiting)
    {
        return;
    }
    enum dk_leave action = dk_leave_policy(open_windows(d), session_processes(), gui_now_ms(), d->close_deadline);
    if (action == DK_WAIT)
    {
        return;
    }
    d->waiting = 0;
    if (action == DK_PROCEED)
    {
        ask_session(d, requests[d->operation]);
    }
    else
    {
        confirm_power(d, d->operation, -2);
    }
}

static void confirm_answered(struct desktop* d)
{
    int force = d->confirm.windows == -2;

    int answer = d->confirm.answer;
    enum dk_power what = d->confirm.what;
    if (!answer)
    {
        return;
    }
    close_popups(d);
    if (answer > 0)
    {
        if (force)
        {
            ask_session(d, requests[what]);
            return;
        }
        d->waiting = 1;
        d->operation = what;
        d->close_deadline = gui_now_ms() + 5000;
        schedule(d);
        for (int i = 0; i < d->panel.task_count; ++i)
        {
            gui_shell_close_toplevel(d->shell, d->panel.tasks[i].id);
        }
        check_leave(d);
    }
}

/* ---- input ---------------------------------------------------------------------------------- */

static void menu_open_entry(struct desktop* d, int entry)
{
    if (ending(d) || d->surfaces[SURFACE_CONFIRM].layer)
    {
        return;
    }
    close_popups(d);
    start_program(d, entry);
}

static const char* notice_name(void* context, int row)
{
    dk_inbox* inbox = context;
    return inbox->items[row].notice.title;
}

static void inbox_action(struct desktop* d, int action)
{
    dk_inbox* box = &d->inbox;
    if (action == GUI_KEY_ESCAPE)
    {
        close_popups(d);
        return;
    }
    if (action == GUI_KEY_CHAR)
    {
        d->panel.quiet = box->quiet = !box->quiet;
        panel_changed(d);
    }
    if (box->count)
    {
        if (action == GUI_KEY_UP && box->selected)
        {
            --box->selected;
        }
        if (action == GUI_KEY_DOWN && box->selected + 1 < box->count)
        {
            ++box->selected;
        }
        if (action == GUI_KEY_HOME)
        {
            box->selected = 0;
        }
        if (action == GUI_KEY_END)
        {
            box->selected = box->count - 1;
        }
        if (action == GUI_KEY_PAGE_UP)
        {
            box->selected = box->selected < DK_VISIBLE ? 0 : box->selected - DK_VISIBLE;
        }
        if (action == GUI_KEY_PAGE_DOWN)
        {
            box->selected = box->selected + DK_VISIBLE < box->count ? box->selected + DK_VISIBLE : box->count - 1;
        }
        if (action == GUI_KEY_DELETE)
        {
            dk_remove(box);
        }
        if (action == GUI_KEY_ENTER)
        {
            const char* id = box->items[box->selected].reopen;
            for (int i = 0; i < d->entry_count; i++)
            {
                if (!strcmp(id, d->entries[i].id))
                {
                    menu_open_entry(d, i);
                    return;
                }
            }
        }
    }
    gui_layer_redraw(d->surfaces[SURFACE_INBOX].layer);
}

static int entry_named(const struct desktop* d, const char* id)
{
    for (int i = 0; i < d->entry_count; ++i)
    {
        if (!strcmp(d->entries[i].id, id))
        {
            return i;
        }
    }
    return -1;
}

static void show_calendar(struct desktop* d)
{
    close_popups(d);
    d->sheet = (dk_sheet){.kind = DK_DATE, .pressed = -1};
    d->sheet.date = d->panel.now;
    d->sheet.today = d->panel.now.tm_mday;
    d->sheet.selected = 1;
    set_open(d, DK_HIT_CLOCK);
    gui_layer_options options = {
        .layer = GUI_LAYER_OVERLAY,
        .anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_RIGHT,
        .transparent = 1,
        .keyboard = GUI_KEYBOARD_EXCLUSIVE,
        .width = 296 + OK_THEME_SHADOW_WINDOW,
        .height = 314 + OK_THEME_SHADOW_WINDOW,
        .top = OK_THEME_PANEL_HEIGHT + 6,
        .right = 8
    };
    if (open_surface(d, SURFACE_SHEET, &options))
    {
        close_popups(d);
    }
}

static void calendar_action(struct desktop* d, int index)
{
    dk_sheet* s = &d->sheet;
    if (index == 2)
    {
        int entry = entry_named(d, "clock");
        if (entry >= 0)
        {
            menu_open_entry(d, entry);
        }
        return;
    }
    dk_month(&s->date, index ? 1 : -1);
    s->today =
        s->date.tm_year == d->panel.now.tm_year && s->date.tm_mon == d->panel.now.tm_mon ? d->panel.now.tm_mday : 0;
    s->selected = index;
    gui_layer_redraw(d->surfaces[SURFACE_SHEET].layer);
}

static void calendar_key(struct desktop* d, const gui_key* key)
{
    if (!key->pressed)
    {
        return;
    }
    dk_sheet* s = &d->sheet;
    switch (key->sym)
    {
        case GUI_KEY_ESCAPE:
            close_popups(d);
            return;
        case GUI_KEY_ENTER:
            if (key->pressed == 1 && d->surfaces[SURFACE_SHEET].shown)
            {
                calendar_action(d, s->selected);
            }
            return;
        case GUI_KEY_LEFT:
        case GUI_KEY_UP:
        case GUI_KEY_PAGE_UP:
            calendar_action(d, 0);
            return;
        case GUI_KEY_RIGHT:
        case GUI_KEY_DOWN:
        case GUI_KEY_PAGE_DOWN:
            calendar_action(d, 1);
            return;
        case GUI_KEY_HOME:
            s->selected = 0;
            break;
        case GUI_KEY_END:
            s->selected = 2;
            break;
        case GUI_KEY_TAB:
            s->selected = (s->selected + (key->mods & GUI_MOD_SHIFT ? 2 : 1)) % 3;
            break;
        default:
            return;
    }
    gui_layer_redraw(d->surfaces[SURFACE_SHEET].layer);
}

#ifdef OK_GUI_NATIVE
#include "actions.h"
#endif

static void surface_key(void* user, const gui_key* key)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    if (!s->layer)
    {
        return;
    }
    if (s->kind == SURFACE_INBOX)
    {
        if (!key->pressed)
        {
            return;
        }
        dk_inbox* box = &d->inbox;
        if (key->sym == GUI_KEY_CHAR && (key->utf8[0] == 'd' || key->utf8[0] == 'D'))
        {
            box->prefix.text[0] = 0;
            if (key->pressed == 1 && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT | GUI_MOD_SUPER)))
            {
                inbox_action(d, GUI_KEY_CHAR);
            }
            return;
        }
        int match = gui_prefix_key(&box->prefix, key, box->selected, box->count, notice_name, box);
        if (match >= 0)
        {
            box->selected = match;
            gui_layer_redraw(s->layer);
        }
        else if (key->sym == GUI_KEY_TAB && d->inbox.count)
        {
            int n = d->inbox.count;
            d->inbox.selected = (d->inbox.selected + (key->mods & GUI_MOD_SHIFT ? n - 1 : 1)) % n;
            gui_layer_redraw(s->layer);
        }
        else if (
            key->sym != GUI_KEY_CHAR
            && (key->pressed == 1 || key->sym == GUI_KEY_UP || key->sym == GUI_KEY_DOWN || key->sym == GUI_KEY_PAGE_UP
                || key->sym == GUI_KEY_PAGE_DOWN)
        )
        {
            inbox_action(d, key->sym);
        }
        return;
    }
    if (key->pressed == 1 && s->kind != SURFACE_CONFIRM
        && ((key->sym == GUI_KEY_F8 && !(key->mods & ~GUI_MOD_CAPS)) || gui_notify_chord(key->code, key->mods)))
    {
        open_popup(d, SURFACE_INBOX);
        return;
    }
    if (s->kind == SURFACE_SHEET && d->sheet.kind == DK_DATE)
    {
        calendar_key(d, key);
        return;
    }
#ifdef OK_GUI_NATIVE
    if (s->kind != SURFACE_CONFIRM)
    {
        if (!d->keys.chord[0])
        {
            gui_shortcuts_parse(&d->keys, "");
        }
        int action = gui_shortcut(&d->keys, key);
        if (action >= 0)
        {
            perform(d, action, 0);
            if ((action == GUI_SC_NEXT || action == GUI_SC_PREVIOUS) && d->surfaces[SURFACE_SHEET].layer
                && d->sheet.kind == DK_SWITCH)
            {
                d->local_switch = key->mods & (GUI_MOD_SUPER | GUI_MOD_ALT | GUI_MOD_CTRL);
                if (!d->local_switch)
                {
                    perform(d, GUI_SC_ACCEPT, 0);
                }
            }
            return;
        }
        if (s->kind == SURFACE_SHEET)
        {
            if (d->sheet.kind == DK_SWITCH && d->local_switch && !key->pressed && !(key->mods & d->local_switch))
            {
                perform(d, GUI_SC_ACCEPT, 0);
            }
            else
            {
                sheet_key(d, key);
            }
            return;
        }
        if (s->kind == SURFACE_MENU && key->pressed == 1 && key->sym == GUI_KEY_F10
            && (key->mods & ~GUI_MOD_CAPS) == GUI_MOD_SHIFT && d->menu.selected < d->entry_count)
        {
            program_menu(d, d->menu.selected, -1, 8);
            return;
        }
    }
#endif
    if (s->kind == SURFACE_VOLUME && key->pressed)
    {
        if (key->sym == GUI_KEY_ESCAPE)
        {
            close_popups(d);
        }
#ifdef OK_GUI_NATIVE
        else if (key->sym == GUI_KEY_TAB || key->sym == GUI_KEY_UP || key->sym == GUI_KEY_DOWN)
        {
            d->volume_focus = !d->volume_focus;
            gui_layer_redraw(s->layer);
        }
#endif
        else if (key->sym == GUI_KEY_ENTER && key->pressed == 1)
        {
            sound(d, AUDIO_MUTE, -1);
        }
        else if (key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_RIGHT)
        {
            sound(d, AUDIO_STEP, key->sym == GUI_KEY_LEFT ? -5 : 5);
        }
        return;
    }
    if (s->kind == SURFACE_MENU)
    {
        int before = d->menu.selected, result = dk_menu_key(&d->menu, key);
        if (result > 0 && key->pressed == 1)
        {
            menu_open_entry(d, d->menu.selected);
        }
        else if (result < 0)
        {
            close_popups(d);
        }
        else if (before != d->menu.selected)
        {
            gui_layer_redraw(s->layer);
        }
    }
    else if (s->kind == SURFACE_POWER)
    {
        int before = d->power.selected, result = dk_power_key(&d->power, key);
        if (result > 0 && key->pressed == 1)
        {
            choose_power(d, d->power.selected);
        }
        else if (result < 0)
        {
            close_popups(d);
        }
        else if (before != d->power.selected)
        {
            gui_layer_redraw(s->layer);
        }
    }
    else if (s->kind == SURFACE_CONFIRM)
    {
        dk_confirm_key(&d->confirm, key);
        if (d->confirm.ui.dirty)
        {
            gui_layer_redraw(s->layer);
        }
        confirm_answered(d);
    }
}

static void net_notice(struct desktop* d)
{
    char body[192];
    const dk_net* net = &d->net;
    if (net->state == DK_NET_OFF)
    {
        snprintf(
            body,
            sizeof(body),
            "%s",
            gui_text("Offline. Check Settings > Network.", "网络未连接，请查看“设置”中的“网络”。")
        );
    }
    else if (net->state == DK_NET_WAIT)
    {
        snprintf(body, sizeof(body), "%s", gui_text("Waiting for an address.", "正在等待地址。"));
    }
    else
    {
        const char* via = gui_text(" gateway ", " 网关 ");
        snprintf(
            body,
            sizeof(body),
            "%s %s%s%s%s%s%s%s",
            net->interface,
            net->address,
            net->gateway[0] ? via : "",
            net->gateway,
            net->address6[0] ? "  " : "",
            net->address6,
            net->gateway6[0] ? via : "",
            net->gateway6
        );
    }
    notify(d, gui_text("Network", "网络"), body);
}

static void im_send_toggle(struct desktop* d)
{
    static const char line[] = "OKPANEL1 TOGGLE\n";
    if (d->im_fd >= 0)
    {
        (void)!send(d->im_fd, line, sizeof(line) - 1, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
}

static void panel_button(struct desktop* d, int x, int y, uint32_t button, int pressed)
{
    int task, was = d->popup_was;
#ifdef OK_GUI_SERVER_FRAME
    if (!gui_shell_dismissed_press(d->shell))
    {
        was = DK_HIT_NONE;
    }
#endif
    enum dk_hit hit = dk_layout_hit(d->visible.layout, x, y, &task);
    if (!pressed)
    {
        return;
    }
    d->popup_was = DK_HIT_NONE;
    if (hit == DK_HIT_CLOCK && button == 0x111u)
    {
        hit = DK_HIT_INBOX;
        button = 0x110u;
    }
#ifdef OK_GUI_NATIVE
    if (hit == DK_HIT_SPACE || hit == DK_HIT_PIN)
    {
        int open = d->panel.open ? d->panel.open : was;
        close_popups(d);
        if (hit == DK_HIT_PIN)
        {
            if (task < d->panel.pin_count && !strcmp(d->visible.pins[task], d->panel.pins[task]))
            {
                number_program(d, task, button == 0x111u);
            }
        }
        else if (open != (int)hit && button == 0x110u)
        {
            show_spaces(d);
        }
        return;
    }
#endif
    if (hit == DK_HIT_TASK || hit == DK_HIT_TASK_CLOSE)
    {
        uint32_t id = d->visible.id[task], state = d->visible.state[task];
#ifdef OK_GUI_NATIVE
        int i = local_task(d, id);
#else
        int i = dk_find_task(&d->panel, id);
#endif
        if (i < 0)
        {
            return;
        }
        close_popups(d);
#ifdef OK_GUI_NATIVE
        if (button == 0x111u)
        {
            program_menu(d, task_entry(d, i), i, x);
            return;
        }
#endif
        if (button == 0x112u || (hit == DK_HIT_TASK_CLOSE && button == 0x110u))
        {
            gui_shell_close_toplevel(d->shell, id);
        }
        else if (button == 0x110u && (state & GUI_TOPLEVEL_ACTIVATED) && !(state & GUI_TOPLEVEL_MINIMIZED))
        {
            gui_shell_minimize(d->shell, id);
        }
        else if (button == 0x110u)
        {
            gui_shell_activate(d->shell, id);
        }
        return;
    }
    if (hit == DK_HIT_SOUND && button == 0x112u)
    {
        sound(d, AUDIO_MUTE, -1);
        return;
    }
    if (button != 0x110u)
    {
        return;
    }
    int open = d->panel.open ? d->panel.open : was;
    close_popups(d);
    switch (hit)
    {
        case DK_HIT_MENU:
            if (open != DK_HIT_MENU)
            {
                open_popup(d, SURFACE_MENU);
            }
            break;
        case DK_HIT_POWER:
            if (open != DK_HIT_POWER)
            {
                open_popup(d, SURFACE_POWER);
            }
            break;
        case DK_HIT_MORE:
            dk_panel_scroll(&d->panel, &d->fonts, 1);
            panel_changed(d);
            break;
        case DK_HIT_SOUND:
            sound(d, AUDIO_GET, 0);
            if (d->panel.sound && open != DK_HIT_SOUND)
            {
                open_popup(d, SURFACE_VOLUME);
            }
            break;
        case DK_HIT_CLOCK:
            if (open != DK_HIT_CLOCK)
            {
                show_calendar(d);
            }
            break;
        case DK_HIT_INBOX:
            if (open != DK_HIT_INBOX)
            {
                open_popup(d, SURFACE_INBOX);
            }
            break;
        case DK_HIT_NET:
            net_notice(d);
            break;
        case DK_HIT_IM:
            im_send_toggle(d);
            break;
        default:
            break;
    }
}

static void surface_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    if (!s->layer)
    {
        return;
    }
    switch (s->kind)
    {
        case SURFACE_INBOX:
            if (button == 0x110u && pressed)
            {
                if (x >= 192 && x < 354 && y >= 9 && y < 39)
                {
                    inbox_action(d, GUI_KEY_CHAR);
                }
                else if (y >= 48 && y < 308 && x >= 12 && x < 356)
                {
                    int at = d->inbox.selected / DK_VISIBLE * DK_VISIBLE + (y - 48) / 52;
                    if (at < d->inbox.count)
                    {
                        d->inbox.selected = at;
                        inbox_action(d, x >= 270 ? GUI_KEY_ENTER : 0);
                    }
                }
            }
            break;
        case SURFACE_VOLUME:
            if (button == 0x110u)
            {
                int value = dk_volume_hit(x, y);
                d->sliding = pressed && value >= 0;
#ifdef OK_GUI_NATIVE
                if (pressed && value != -1)
                {
                    d->volume_focus = value == -2;
                    gui_layer_redraw(s->layer);
                }
#endif
                if (d->sliding)
                {
                    sound(d, AUDIO_VOLUME, value);
                }
                else if (pressed && value == -2)
                {
                    sound(d, AUDIO_MUTE, -1);
                }
            }
            break;
        case SURFACE_PANEL:
            panel_button(d, x, y, button, pressed);
            break;
        case SURFACE_SHEET:
            if (button == 0x110u && s->shown)
            {
                int hit = dk_sheet_hit(&d->sheet, x, y);
                int previous = d->sheet.pressed;
                d->sheet.pressed = pressed ? hit : -1;
                if (!pressed && hit >= 0 && previous == hit)
                {
                    if (d->sheet.kind == DK_DATE)
                    {
                        calendar_action(d, hit);
                    }
#ifdef OK_GUI_NATIVE
                    else
                    {
                        sheet_action(d, hit);
                    }
#endif
                }
            }
            break;
        case SURFACE_MENU:
#ifdef OK_GUI_NATIVE
            if (button == 0x111u && pressed)
            {
                int i = dk_menu_hit(&d->menu, x, y);
                if (i >= 0)
                {
                    program_menu(d, i, -1, x);
                }
                break;
            }
#endif
            /* On the release, so the press never lands on the new window. */
            if (button == 0x110u && !pressed)
            {
                int hit = dk_menu_hit(&d->menu, x, y);
                if (hit >= 0)
                {
                    menu_open_entry(d, hit);
                }
                else if (dk_menu_page(&d->menu, dk_menu_pager(&d->menu, x, y)))
                {
                    gui_layer_redraw(s->layer);
                }
            }
            break;
        case SURFACE_POWER:
            if (button == 0x110u && !pressed && dk_power_hit(x, y) >= 0)
            {
                choose_power(d, dk_power_hit(x, y));
            }
            break;
        case SURFACE_CONFIRM:
            dk_confirm_button(&d->confirm, x, y, button, pressed);
            if (d->confirm.ui.dirty)
            {
                gui_layer_redraw(s->layer);
            }
            confirm_answered(d);
            break;
        case SURFACE_NOTICE:
        {
            if (!d->notice.fault && !d->notice.review)
            {
                if (pressed)
                {
                    close_surface(d, SURFACE_NOTICE);
                    show_fault(d);
                }
                break;
            }
            if (!s->shown || button != 0x110u)
            {
                break;
            }
            int hit = dk_notice_hit(x, y);
            int previous = d->notice.pressed;
            d->notice.pressed = pressed ? hit : DK_NONE;
#ifdef OK_GUI_NATIVE
            if (!pressed && hit == DK_REOPEN && hit == previous && launching(d))
            {
                launch_busy(d);
                break;
            }
#endif
            if (!pressed && hit && hit == previous
                && !(hit == DK_REOPEN && (ending(d) || d->surfaces[SURFACE_CONFIRM].layer)))
            {
                if (d->notice.review)
                {
                    close_surface(d, SURFACE_NOTICE);
                    media_action(d, hit == DK_REOPEN);
                    show_fault(d);
                    break;
                }
                int entry = d->faults[0];
                --d->fault_count;
                memmove(d->faults, d->faults + 1, (size_t)d->fault_count * sizeof(d->faults[0]));
                close_surface(d, SURFACE_NOTICE);
                if (hit == DK_REOPEN)
                {
                    menu_open_entry(d, entry);
                }
                show_fault(d);
            }
            else if (previous != d->notice.pressed)
            {
                gui_layer_redraw(s->layer);
            }
            break;
        }
        default:
            break;
    }
}

static void surface_motion(void* user, int x, int y)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
#ifdef OK_GUI_NATIVE
    if (s->kind == SURFACE_PANEL)
    {
        int i;
        enum dk_hit hit = dk_layout_hit(d->visible.layout, x, y, &i);
        uint32_t hover = hit == DK_HIT_TASK ? d->visible.id[i] : 0;
        if (hover != d->hover)
        {
            panel_leave(s);
            if (hover && !d->panel.open && !d->surfaces[SURFACE_SHEET].layer && !d->surfaces[SURFACE_CONFIRM].layer)
            {
                d->hover = hover;
                d->hover_x = x;
                d->hover_due = gui_now_ms() + 350;
                schedule(d);
            }
        }
        return;
    }
#endif
    if (s->kind == SURFACE_SHEET)
    {
        int i = dk_sheet_hit(&d->sheet, x, y);
        if (i >= 0 && i != d->sheet.selected)
        {
            d->sheet.selected = i;
            gui_layer_redraw(s->layer);
        }
        return;
    }
    if (s->kind == SURFACE_VOLUME && d->sliding)
    {
        int level = x <= 18 ? 0 : x >= 218 ? 100 : (x - 18) / 2;
        if (level != d->panel.volume)
        {
            sound(d, AUDIO_VOLUME, level);
        }
        return;
    }
    int hit = -1, *selected = NULL;
    if (s->kind == SURFACE_MENU)
    {
        hit = dk_menu_hit(&d->menu, x, y);
        selected = &d->menu.selected;
    }
    else if (s->kind == SURFACE_POWER)
    {
        hit = dk_power_hit(x, y);
        selected = &d->power.selected;
    }
    if (s->layer && hit >= 0 && *selected != hit)
    {
        *selected = hit;
        gui_layer_redraw(s->layer);
    }
}

static void surface_wheel(void* user, int x, int y, int steps)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    int task;
    if (s->kind == SURFACE_INBOX && steps)
    {
        inbox_action(d, steps > 0 ? GUI_KEY_DOWN : GUI_KEY_UP);
        return;
    }
    if (s->kind == SURFACE_SHEET && d->sheet.kind == DK_DATE && steps)
    {
        calendar_action(d, steps > 0);
        return;
    }
#ifdef OK_GUI_NATIVE
    if (s->kind == SURFACE_SHEET && steps)
    {
        sheet_key(d, &(gui_key){.pressed = 1, .sym = steps > 0 ? GUI_KEY_DOWN : GUI_KEY_UP});
        return;
    }
    if (s->kind == SURFACE_PANEL && steps && d->spaces.count
        && dk_layout_hit(d->visible.layout, x, y, &task) == DK_HIT_SPACE)
    {
        change_space(d, (d->spaces.current + d->spaces.count + (steps > 0 ? 1 : -1)) % d->spaces.count);
        return;
    }
#endif
    if (s->kind == SURFACE_MENU && steps)
    {
        if (dk_menu_page(&d->menu, steps > 0 ? 1 : -1))
        {
            gui_layer_redraw(s->layer);
        }
        return;
    }
    if (s->kind == SURFACE_VOLUME
        || (s->kind == SURFACE_PANEL && dk_layout_hit(d->visible.layout, x, y, &task) == DK_HIT_SOUND))
    {
        if (steps)
        {
            sound(d, AUDIO_STEP, steps > 0 ? -5 : 5);
        }
        return;
    }
    if (s->kind == SURFACE_PANEL)
    {
        int first = d->panel.first;
        dk_panel_scroll(&d->panel, &d->fonts, steps);
        if (first != d->panel.first)
        {
            panel_changed(d);
        }
    }
}

static int settings_open(const struct desktop* d)
{
    for (int i = 0; i < d->panel.task_count; ++i)
    {
        if (!strcmp(d->panel.tasks[i].app_id, "org.obfuscationos.settings"))
        {
            return 1;
        }
    }
    return 0;
}

static void toplevel(void* user, uint32_t id, uint32_t pid, uint32_t state, const char* app_id, const char* title)
{
    (void)pid;
    struct desktop* d = user;
    d->listed = 0;
    /* A surviving window can need its package icon before the first menu. */
    if (!d->store_loaded)
    {
        refresh_entries(d);
    }
    int opened = !settings_open(d);
#ifdef OK_GUI_NATIVE
    int i = dk_find_task(&d->panel, id);
    if (i < 0 && d->panel.task_count < DK_MAX_TASKS)
    {
        i = d->panel.task_count;
        d->spaces.tasks[i] = (dk_member){.pid = pid, .home = d->spaces.current};
        if (d->spaces.showing)
        {
            d->spaces.showing = 0;
            arrange(d);
        }
    }
    if (i >= 0)
    {
        if (!dk_here(&d->spaces, i))
        {
            state |= DK_OTHER_DESKTOP;
            if (dk_visibility(&d->spaces, i, state) < 0)
            {
                gui_shell_minimize(d->shell, id);
            }
        }
        else
        {
            if (!(state & GUI_TOPLEVEL_MINIMIZED))
            {
                d->spaces.tasks[i].hidden = 0;
            }
            if (state & GUI_TOPLEVEL_ACTIVATED)
            {
                d->spaces.focus[d->spaces.current] = id;
            }
        }
    }
#endif
    int changed = dk_panel_task(&d->panel, id, state, app_id, title);
    if (opened && settings_open(d))
    {
        d->refresh_due = gui_now_ms();
        schedule(d);
    }
    if (changed < 0)
    {
        /* A delta cannot reconstruct omitted windows. */
        d->overflow = 1;
    }
    else if (changed)
    {
        panel_changed(d);
    }
}

static void toplevel_done(void* user)
{
    struct desktop* d = user;
    d->listed = 1;
#ifdef OK_GUI_NATIVE
    if (d->switch_origin)
    {
        int current = active_task(d);
        if (current < 0 || d->panel.tasks[current].id != d->switch_origin)
        {
            close_popups(d);
        }
    }
    if (d->shell && d->surfaces[SURFACE_PANEL].layer)
    {
        int idle = !d->overflow;
        for (int i = 0; i < d->panel.task_count; ++i)
        {
            if (!(d->panel.tasks[i].state & GUI_TOPLEVEL_MINIMIZED))
            {
                idle = 0;
            }
        }
        gui_panel_keyboard(d->surfaces[SURFACE_PANEL].layer, idle);
    }
#endif
    check_leave(d);
}

static void toplevel_removed(void* user, uint32_t id)
{
    struct desktop* d = user;
    d->listed = 0;
#ifdef OK_GUI_NATIVE
    int i = dk_find_task(&d->panel, id);
    if (i >= 0)
    {
        dk_spaces_remove(&d->spaces, i, id);
    }
    if (d->surfaces[SURFACE_SHEET].layer && (d->sheet.target == id || d->switch_origin == id))
    {
        close_popups(d);
    }
#endif
    if (dk_panel_task_gone(&d->panel, id))
    {
        panel_changed(d);
    }
}

/* ---- the input method's slot: OKPANEL1 ------------------------------------------------------- */

static void im_listen(struct desktop* d)
{
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    d->im_listen = d->im_fd = -1;
    if (!runtime || snprintf(d->im_path, sizeof(d->im_path), "%s/panel.sock", runtime) >= (int)sizeof(d->im_path))
    {
        d->im_path[0] = 0;
        return;
    }
    memcpy(address.sun_path, d->im_path, sizeof(address.sun_path));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(d->im_path);
    mode_t mask = umask(0177);
    int bad = fd < 0 || bind(fd, (const struct sockaddr*)&address, sizeof(address)) || listen(fd, 2)
              || gui_shell_watch(d->shell, fd, POLLIN);
    umask(mask);
    if (bad)
    {
        gui_message("OK_DESKTOP fail=panel-socket errno=%d\n", errno);
        if (fd >= 0)
        {
            close(fd);
        }
        return;
    }
    d->im_listen = fd;
}

static void im_label(struct desktop* d, const char* label)
{
    if (strcmp(d->panel.im, label))
    {
        snprintf(d->panel.im, sizeof(d->panel.im), "%s", label);
        panel_changed(d);
    }
}

static void im_drop(struct desktop* d)
{
    if (d->im_fd >= 0)
    {
        gui_shell_unwatch(d->shell, d->im_fd);
        close(d->im_fd);
    }
    d->im_fd = -1;
    d->im_used = 0;
}

static void im_accept(struct desktop* d)
{
    int fd = accept4(d->im_listen, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0)
    {
        return;
    }
    im_drop(d);
    if (gui_shell_watch(d->shell, fd, POLLIN))
    {
        close(fd);
    }
    else
    {
        d->im_fd = fd;
    }
}

/* One line of the engine; 0 when it is well-formed. */
static int im_command(struct desktop* d, const char* line)
{
    static const char prefix[] = "OKPANEL1 IM label=";
    char label[16] = "";
    if (strncmp(line, prefix, sizeof(prefix) - 1))
    {
        return -1;
    }
    line += sizeof(prefix) - 1;
    if (strcmp(line, "-"))
    {
        size_t length = strlen(line), used = 0;
        int characters = 0;
        if (!length || length % 2 || length / 2 >= sizeof(label) || strspn(line, "0123456789abcdef") != length)
        {
            return -1;
        }
        for (size_t index = 0; index < length; index += 2)
        {
            unsigned value;
            sscanf(line + index, "%2x", &value);
            label[index / 2] = (char)value;
        }
        while (used < length / 2)
        {
            uint32_t codepoint;
            used += gui_utf8_next(label + used, length / 2 - used, &codepoint);
            if (codepoint < 0x20 || codepoint == GUI_REPLACEMENT || ++characters > 2)
            {
                return -1;
            }
        }
    }
    im_label(d, label);
    return 0;
}

static void im_read(struct desktop* d)
{
    for (;;)
    {
        ssize_t got = recv(d->im_fd, d->im_line + d->im_used, sizeof(d->im_line) - d->im_used, 0);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return;
        }
        int bad = got <= 0;
        if (!bad)
        {
            d->im_used += (size_t)got;
            char* end;
            while (!bad && (end = memchr(d->im_line, '\n', d->im_used)))
            {
                *end = 0;
                bad = im_command(d, d->im_line) != 0;
                d->im_used -= (size_t)(end + 1 - d->im_line);
                memmove(d->im_line, end + 1, d->im_used);
            }
            bad |= d->im_used == sizeof(d->im_line);
        }
        if (bad)
        {
            im_drop(d);
            im_label(d, "");
            return;
        }
    }
}

/* ---- the clock, the network and the settings ---------------------------------------------------- */

/* Without netd: any interface but lo that is up with an address. */
static int interface_up(void)
{
    struct ifreq requests[8];
    struct ifconf list = {.ifc_len = sizeof(requests), .ifc_req = requests};
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), up = 0;
    if (fd < 0)
    {
        return 0;
    }
    memset(requests, 0, sizeof(requests));
    if (ioctl(fd, SIOCGIFCONF, &list) == 0)
    {
        for (int index = 0; index < (int)(list.ifc_len / (int)sizeof(requests[0])); ++index)
        {
            up |= strcmp(requests[index].ifr_name, "lo") != 0;
        }
    }
    close(fd);
    return up;
}

static int stamp_changed(struct file_stamp* stamp, const char* path);

static void read_net(struct desktop* d)
{
    if (!stamp_changed(&d->net_stamp, d->net_path) && d->net_stamp.size > 0)
    {
        return;
    }
    if (dk_net_read(d->net_path, &d->net))
    {
        d->net_stamp.size = -1;
        if (interface_up())
        {
            d->net.state = DK_NET_UP;
        }
    }
    if (d->panel.net != d->net.state)
    {
        d->panel.net = d->net.state;
        panel_changed(d);
    }
}

static int stamp_changed(struct file_stamp* stamp, const char* path)
{
    struct stat status;
    struct file_stamp now = {.size = -1};
    if (stat(path, &status) == 0)
    {
        now = (struct file_stamp){
            status.st_size,
            status.st_mtim.tv_sec,
            status.st_mtim.tv_nsec,
            (long long)status.st_ino
        };
    }
    int changed = now.size != stamp->size || now.seconds != stamp->seconds || now.nanoseconds != stamp->nanoseconds
                  || now.inode != stamp->inode;
    *stamp = now;
    return changed;
}

static void apply_settings(struct desktop* d)
{
    char name[32] = "";
#ifdef OK_GUI_NATIVE
    gui_appearance_visit(name, sizeof(name), panel_settings, d);
#else
    gui_appearance_load(name, sizeof(name));
#endif
    int wallpaper = gui_wallpaper_find(name);
    wallpaper = wallpaper < 0 ? GUI_WALLPAPER_MOUNTAINS : wallpaper;
    if (d->wallpaper != wallpaper)
    {
        d->wallpaper = wallpaper;
        if (d->surfaces[SURFACE_BACKGROUND].layer)
        {
            gui_layer_redraw(d->surfaces[SURFACE_BACKGROUND].layer);
        }
    }
    /* Names and language are in everything else that is open. */
    for (int kind = SURFACE_PANEL; kind < SURFACES; ++kind)
    {
        if (d->surfaces[kind].layer)
        {
            gui_layer_redraw(d->surfaces[kind].layer);
        }
    }
}

static void stop_watch(struct desktop* d, gui_file_watch* watch)
{
    if (watch->fd >= 0)
    {
        gui_shell_unwatch(d->shell, watch->fd);
        close(watch->fd);
        watch->fd = -1;
    }
}

static void watch_file(struct desktop* d, int index, const char* path)
{
    gui_file_watch* watch = &d->watches[index];
    if (gui_watch_open(watch, path, 0, GUI_WATCH_ENTRIES) && gui_shell_watch(d->shell, watch->fd, POLLIN))
    {
        close(watch->fd);
        watch->fd = -1;
    }
}

static void watch_store(struct desktop* d)
{
    /* pkg clears its transaction after switching cur and settling exports. */
    char path[512];
    if (snprintf(path, sizeof(path), "%s/var/pkg/txn", d->store_root) < (int)sizeof(path))
    {
        watch_file(d, STORE, path);
    }
}

static void refresh_menu(struct desktop* d)
{
    struct surface* menu = &d->surfaces[SURFACE_MENU];
    if (refresh_entries(d) && menu->layer)
    {
        int width, height;
        dk_menu_size(&d->menu, &width, &height);
        if (height != menu->height)
        {
            open_popup(d, SURFACE_MENU);
        }
        else
        {
            gui_layer_redraw(menu->layer);
        }
    }
}

static void read_settings(struct desktop* d)
{
    const char* own = gui_settings_path();
    int changed = 0;
    for (int i = SYSTEM_SETTINGS; i <= USER_SETTINGS; i++)
    {
        if (d->watches[i].fd >= 0 || (i == SYSTEM_SETTINGS && (getenv("OKGUI_SETTINGS") || !strcmp(own, GUI_SETTINGS))))
        {
            continue;
        }
        const char* path = i == SYSTEM_SETTINGS ? GUI_SETTINGS : own;
        watch_file(d, i, path);
        if (stamp_changed(&d->settings[i], path))
        {
            changed = 1;
        }
    }
    if (changed)
    {
        apply_settings(d);
    }
}

static int needs_refresh(const struct desktop* d)
{
    return (getenv(AUDIO_CHANNEL) && d->mixer < 0) || d->appearance.fd >= 0 || (d->session && !d->reported[0])
           || d->watches[NETWORK].fd < 0 || d->net_stamp.size <= 0 || d->watches[TIME_ZONE].fd < 0
           || d->watches[USER_SETTINGS].fd < 0
           || (d->watches[SYSTEM_SETTINGS].fd < 0 && !getenv("OKGUI_SETTINGS")
               && strcmp(gui_settings_path(), GUI_SETTINGS))
           || (d->store_root && d->watches[STORE].fd < 0 && d->surfaces[SURFACE_MENU].layer)
           || (d->surfaces[SURFACE_BACKGROUND].layer && !d->surfaces[SURFACE_BACKGROUND].shown);
}

/* Also covers idle locks. A slow reply must never hold up a power request. */
static void report_appearance(struct desktop* d)
{
    if (!d->session)
    {
        return;
    }
    if (d->appearance.fd >= 0)
    {
        struct sc_reply reply;
        if (!sc_read(&d->appearance, &reply))
        {
            return;
        }
        sc_stop(&d->appearance);
        if (reply.kind != SC_OK)
        {
            d->reported[0] = 0;
        }
    }
    char look[SS_LOOK_SIZE] = {'0' + gui_names_locale(), '0' + gui_names_style(), '0' + d->wallpaper, 0};
    if (strcmp(look, d->reported))
    {
        d->reported[0] = 0;
        if (!sc_start(&d->appearance, d->sessiond, SC_APPEARANCE, look, d->session, NULL, 0))
        {
            memcpy(d->reported, look, sizeof(look));
        }
    }
}

static void schedule(struct desktop* d)
{
    uint64_t now = gui_now_ms();
    uint64_t due = d->refresh_due < d->minute_due ? d->refresh_due : d->minute_due;
    if (d->media_due && d->media_due < due)
    {
        due = d->media_due;
    }
    if (d->waiting && d->close_deadline < due)
    {
        due = d->close_deadline;
    }
    if (d->surfaces[SURFACE_NOTICE].layer && d->notice_due && d->notice_due < due)
    {
        due = d->notice_due;
    }
    if (d->note_fd >= 0 && d->note_deadline && d->note_deadline < due)
    {
        due = d->note_deadline;
    }
#ifdef OK_GUI_NATIVE
    if (d->hover_due && d->hover_due < due)
    {
        due = d->hover_due;
    }
    if (d->preview_due && d->preview_due < due)
    {
        due = d->preview_due;
    }
    if (d->key_due && d->key_due < due)
    {
        due = d->key_due;
    }
#endif
    due = clock_deadline(&d->reminders, due);
    gui_shell_set_timer(d->shell, !d->probe_pending && due > now ? (int)(due - now) : 1);
}

static void ring(void* user, int alarm, clock_item item)
{
    struct desktop* d = user;
    char body[128];
    if (alarm)
    {
        snprintf(
            body,
            sizeof(body),
            gui_text("Alarm · %02u:%02u", "闹钟 · %02u:%02u"),
            (unsigned)item.value / 60,
            (unsigned)item.value % 60
        );
    }
    else
    {
        snprintf(
            body,
            sizeof(body),
            gui_text("Timer %llu finished", "计时器 %llu 已结束"),
            (unsigned long long)item.id
        );
    }
    gui_report("OK_DESKTOP ring=%s id=%llu\n", alarm ? "alarm" : "timer", (unsigned long long)item.id);
    post(d, gui_display_name("clock", "Clock"), body, "clock");
}

static void panel_time(struct desktop* d, uint64_t ms)
{
    time_t now = time(NULL);
    struct tm local;
    struct ts_zone old = d->clock.choice;
    int valid = now != (time_t)-1 && gui_local_time(&d->clock, now, &local);
    int zone_changed = old.city != d->clock.choice.city || old.minutes != d->clock.choice.minutes;
    clock_check(&d->reminders, valid ? &local : NULL, zone_changed, ms, ring, d);
    if (!valid)
    {
        local = (struct tm){0};
    }
    d->minute_due = ms + (uint64_t)(local.tm_sec < 60 ? 60 - local.tm_sec : 1) * 1000;
    if (!d->space_due || d->space_due > d->minute_due)
    {
        d->space_due = d->minute_due;
    }
    int changed = local.tm_min != d->panel.now.tm_min || local.tm_hour != d->panel.now.tm_hour
                  || local.tm_yday != d->panel.now.tm_yday || local.tm_year != d->panel.now.tm_year;
    if (changed && d->surfaces[SURFACE_SHEET].layer && d->sheet.kind == DK_DATE)
    {
        if (d->sheet.date.tm_year == d->panel.now.tm_year && d->sheet.date.tm_mon == d->panel.now.tm_mon)
        {
            d->sheet.date = local;
        }
        d->sheet.today =
            d->sheet.date.tm_year == local.tm_year && d->sheet.date.tm_mon == local.tm_mon ? local.tm_mday : 0;
        gui_layer_redraw(d->surfaces[SURFACE_SHEET].layer);
    }
    gui_layer* panel = d->surfaces[SURFACE_PANEL].layer;
    if (changed && panel && d->panel.width > 0)
    {
        gui_rect clock = dk_panel_clock(&d->panel, &d->fonts, &local);
        gui_layer_damage(panel, clock.x, clock.y, clock.width, clock.height);
    }
    else
    {
        d->panel.now = local;
    }
}

static void clock_reply(struct desktop* d, int entry)
{
    uint64_t now = gui_now_ms();
    if (entry >= 0 && entry < d->entry_count && !strcmp(d->entries[entry].id, "clock") && !d->entries[entry].owner[0]
        && now < d->note_deadline && !ending(d))
    {
        panel_time(d, now);
        clock_schedule* s = &d->reminders;
        s->view.rejected = !clock_change(s, d->request, now);
        (void)!write(d->note_fd, &s->view, sizeof(s->view));
    }
    note_close(d);
    schedule(d);
}

static void tick(void* user)
{
    struct desktop* d = user;
    check_leave(d);
    uint64_t ms = gui_now_ms();
    if (d->note_fd >= 0 && d->note_deadline && ms >= d->note_deadline)
    {
        note_close(d);
    }
    if (d->media_due && ms >= d->media_due)
    {
        if (d->disk.fd >= 0)
        {
            media_reply(d);
        }
        else
        {
            media_check(d);
        }
        d->media_due = ms + (d->disk.fd >= 0 ? 40 : 1000);
    }
    int shown = d->surfaces[SURFACE_PANEL].shown;
    if (shown && d->space_due && ms >= d->space_due)
    {
        d->space_due = 0;
        struct statvfs fs;
        if (!statvfs("/", &fs))
        {
            int low = dk_low_space(d->low, fs.f_bavail, fs.f_blocks);
            if (low && !d->low)
            {
                post(
                    d,
                    gui_text("Storage", "存储"),
                    gui_text("5% or less of disk space remains.", "可用磁盘空间不超过 5%。"),
                    "settings"
                );
            }
            d->low = low;
        }
    }
#ifdef OK_GUI_NATIVE
    if (d->key_due && ms >= d->key_due)
    {
        drop_key(d);
    }
    if (d->preview_due && ms >= d->preview_due)
    {
        close_popups(d);
    }
    if (d->hover_due && ms >= d->hover_due)
    {
        d->hover_due = 0;
        int index = local_task(d, d->hover);
        if (index >= 0 && !ending(d))
        {
            preview_task(d, index, d->hover_x, 0);
        }
    }
#endif
    if (d->watches[TIME_ZONE].fd < 0 && ms >= d->refresh_due)
    {
        watch_file(d, TIME_ZONE, TS_ZONE_PATH);
    }
    if (!d->probe_pending || ms >= d->minute_due || ms >= d->refresh_due)
    {
        panel_time(d, ms);
    }
    if (shown && (d->probe_pending || ms >= d->refresh_due))
    {
        const int first = d->probe_pending;
        d->probe_pending = 0;
        if (first || d->watches[NETWORK].fd < 0 || d->net_stamp.size <= 0)
        {
            if (d->watches[NETWORK].fd < 0)
            {
                watch_file(d, NETWORK, d->net_path);
            }
            read_net(d);
        }
        if (d->mixer < 0)
        {
            sound(d, AUDIO_GET, 0);
        }
    }
    if (ms >= d->refresh_due)
    {
        read_settings(d);
        report_appearance(d);
        struct surface* background = &d->surfaces[SURFACE_BACKGROUND];
        if (d->store_root && d->watches[STORE].fd < 0 && d->surfaces[SURFACE_MENU].layer)
        {
            refresh_menu(d);
        }
        if (background->layer && !background->shown)
        {
            gui_layer_redraw(background->layer); /* there may be room for it by now */
        }
        d->refresh_due = settings_open(d) ? ms + SETTINGS_REFRESH_MS : needs_refresh(d) ? ms + REFRESH_MS : UINT64_MAX;
    }
    if (d->surfaces[SURFACE_NOTICE].layer && d->notice_due && ms >= d->notice_due)
    {
        close_surface(d, SURFACE_NOTICE);
    }
    show_fault(d);
    schedule(d);
}

static void ready(void* user, int fd, short revents)
{
    struct desktop* d = user;
    if (fd == d->mixer)
    {
        stop_mixer_watch(d);
        sound(d, AUDIO_GET, 0);
        return;
    }
#ifdef OK_GUI_NATIVE
    if (fd == d->key_listener)
    {
        if (d->key_fd < 0)
        {
            accept_action(d, accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK));
        }
        return;
    }
    if (fd == d->key_fd)
    {
        read_action(d);
        return;
    }
#endif
    for (int i = 0; i < WATCH_COUNT; ++i)
    {
        gui_file_watch* watch = &d->watches[i];
        if (fd != watch->fd)
        {
            continue;
        }
        unsigned changes = gui_watch_read(watch, revents);
        if (changes & (GUI_WATCH_LOST | IN_Q_OVERFLOW))
        {
            stop_watch(d, watch);
            if (i == STORE)
            {
                watch_store(d);
            }
            else if (i == NETWORK || i == TIME_ZONE)
            {
                watch_file(d, i, i == NETWORK ? d->net_path : TS_ZONE_PATH);
            }
            else
            {
                watch_file(d, i, i == SYSTEM_SETTINGS ? GUI_SETTINGS : gui_settings_path());
            }
        }
        if (changes && i == NETWORK)
        {
            /* Same length and timestamp can still mean different bytes. */
            d->net_stamp.size = -1;
            read_net(d);
        }
        else if (changes && i == TIME_ZONE)
        {
            d->clock.valid = 0;
            tick(d);
        }
        else if (changes && i == STORE)
        {
            if (d->store_loaded)
            {
                refresh_menu(d);
            }
        }
        else if (changes)
        {
            apply_settings(d);
            report_appearance(d);
        }
        if (changes && needs_refresh(d) && d->refresh_due == UINT64_MAX)
        {
            d->refresh_due = gui_now_ms() + REFRESH_MS;
            schedule(d);
        }
        return;
    }
    if (fd == signal_pipe[0])
    {
        char numbers[32];
        ssize_t got = read(fd, numbers, sizeof(numbers));
        for (ssize_t index = 0; index < got; ++index)
        {
            if (numbers[index] != SIGCHLD)
            {
                gui_shell_quit(d->shell, 0);
            }
        }
#ifndef OK_GUI_NATIVE
        reap(d);
#endif
    }
#ifdef OK_GUI_NATIVE
    else if (fd == d->control)
#else
    else if (fd == d->call.fd)
#endif
    {
        session_reply(d);
    }
    else if (fd == d->note_listener)
    {
        note_accept(d);
    }
    else if (fd == d->note_fd)
    {
        note_read(d);
    }
    else if (fd == d->im_listen)
    {
        im_accept(d);
    }
    else if (fd == d->im_fd)
    {
        im_read(d);
    }
#ifdef OK_GUI_NATIVE
    else
#else
    else if (!exec_result(d, fd))
#endif
    {
        gui_shell_unwatch(d->shell, fd);
    }
}

/* ---- start and end ---------------------------------------------------------------------------------- */

static void report_skip(const char* file)
{
    gui_report("OK_DESKTOP skip=%s\n", file);
}

/* sessiond opens the session once the program runs, and answers whoever asked
 * for it. Nothing may show on the screen before; EOF is its refusal. */
static int await_session(int fd)
{
    char byte;
    ssize_t count;
    do
    {
        count = write(fd, "R", 1);
    } while (count < 0 && errno == EINTR);
    if (count != 1)
    {
        return -1;
    }
    for (;;)
    {
        count = read(fd, &byte, 1);
        if (count >= 0)
        {
            return count == 1 && byte == 'G' ? 0 : -1;
        }
        struct pollfd wait = {.fd = fd, .events = POLLIN};
        if ((errno != EAGAIN && errno != EINTR) || (poll(&wait, 1, -1) < 0 && errno != EINTR))
        {
            return -1;
        }
    }
}

static int start_allowed(void)
{
    const char* value = getenv("OK_DESKTOP_START_FD");
    if (!value)
    {
        return 0;
    }
    char* end;
    errno = 0;
    long fd = strtol(value, &end, 10);
    if (errno || *end || fd < 3 || fd > INT_MAX || unsetenv("OK_DESKTOP_START_FD"))
    {
        return -1;
    }
    int result = await_session((int)fd);
    return close((int)fd) ? -1 : result;
}

int main(int argc, char** argv)
{
    STARTUP("shell", "start");
    static struct desktop d;
    const char *font_dir = NULL, *entries = DK_ENTRIES_DIR, *session = getenv("OK_SESSION_ID");
    for (int i = 0; i < WATCH_COUNT; ++i)
    {
        d.watches[i].fd = -1;
    }
    d.sessiond = SC_PATH;
    d.net_path = "/run/netd/state";
    d.input_method = INPUT_METHOD;
    d.appearance.fd = d.call.fd = d.im_fd = d.im_listen = d.mixer = -1;
    for (int index = 1; index < argc; ++index)
    {
        const char** target = !strcmp(argv[index], "--sessiond")       ? &d.sessiond
                              : !strcmp(argv[index], "--font-dir")     ? &font_dir
                              : !strcmp(argv[index], "--entries")      ? &entries
                              : !strcmp(argv[index], "--net-state")    ? &d.net_path
                              : !strcmp(argv[index], "--input-method") ? &d.input_method
                                                                       : NULL;
        if (!target || index + 1 >= argc)
        {
            fprintf(
                stderr,
                "usage: wldesktop [--sessiond PATH] [--font-dir DIR] [--entries DIR] [--net-state PATH] "
                "[--input-method PATH]\n"
            );
            return 2;
        }
        *target = argv[++index];
    }
    d.session = session ? (unsigned)strtoul(session, NULL, 10) : 0;
    if (pipe2(signal_pipe, O_CLOEXEC | O_NONBLOCK))
    {
        return fail("pipe");
    }
    struct sigaction action = {.sa_handler = on_signal, .sa_flags = SA_RESTART};
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    sigaction(SIGCHLD, &action, NULL);
    signal(SIGPIPE, SIG_IGN);

#ifndef OK_GUI_NATIVE
    STARTUP_WAIT("shell", "sessiond");
#endif
    if (start_allowed() < 0)
    {
        return fail("start");
    }
    STARTUP("shell", "fonts-start");
    gui_font_data* fonts = gui_font_data_load(font_dir);
    if (!fonts || dk_fonts_open(&d.fonts, fonts))
    {
        return fail("fonts");
    }
    STARTUP("shell", "fonts");
    const gui_shell_handlers handlers = {
        .ready = ready,
        .timer = tick,
        .toplevel = toplevel,
        .toplevel_removed = toplevel_removed,
        .toplevel_done = toplevel_done
    };
#ifdef OK_GUI_NATIVE
    STARTUP_WAIT("shell", "sessiond");
#else
    STARTUP_WAIT("shell", "compositor");
#endif
    d.shell = gui_shell_open(&handlers, &d);
    if (!d.shell)
    {
        int status = fail("connect");
        dk_fonts_close(&d.fonts);
        gui_font_data_free(fonts);
        return status;
    }
#ifdef OK_GUI_NATIVE
    d.key_listener = d.key_fd = -1;
    d.control = gui_shell_control(d.shell);
    if (d.control >= 0 && gui_shell_watch(d.shell, d.control, POLLIN))
    {
        return fail("session");
    }
#endif
    STARTUP("shell", "connected");
    int width, height, skipped;
    gui_shell_output(d.shell, &width, &height);
    d.panel.width = width;
    d.entry_count = dk_entries_read(entries, &d.entries, &skipped, report_skip);
    if (d.entry_count < 0)
    {
        return fail("entries");
    }
    if (!strcmp(entries, DK_ENTRIES_DIR))
    {
        d.store_root = "";
        watch_store(&d);
    }
#ifdef OK_GUI_SERVER_FRAME
    d.input_method = NULL; /* sessiond starts it */
    im_listen(&d);
#else
    if (d.input_method)
    {
        im_listen(&d);
    }
#endif
    note_listen(&d);
    d.disk.fd = -1;
    d.media_due = 1;
    d.space_due = gui_now_ms() + 1000;
#ifdef OK_GUI_NATIVE
    listen_keys(&d);
#endif
    d.panel.net = d.net.state = DK_NET_WAIT;
    tick(&d); /* The clock and appearance belong in the first frame. */
    STARTUP("shell", "config");
    const gui_layer_options background =
        {.layer = GUI_LAYER_BACKGROUND, .anchor = GUI_ANCHOR_ALL, .buffers = 1, .paints_background = 1};
    const gui_layer_options panel = {
        .layer = GUI_LAYER_PANEL,
        .anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_LEFT | GUI_ANCHOR_RIGHT,
        .height = OK_THEME_PANEL_HEIGHT,
        .exclusive = OK_THEME_PANEL_HEIGHT
    };
    if (open_surface(&d, SURFACE_BACKGROUND, &background) || open_surface(&d, SURFACE_PANEL, &panel)
        || (gui_shell_list_toplevels(d.shell) < 0 && errno != ENOTSUP)
        || gui_shell_watch(d.shell, signal_pipe[0], POLLIN))
    {
        return fail("surfaces");
    }
    /* The first wallpaper may need a retry after the startup tick. */
    if (d.refresh_due == UINT64_MAX)
    {
        d.refresh_due = gui_now_ms() + REFRESH_MS;
        schedule(&d);
    }
    gui_report(
        "OK_DESKTOP ready output=%dx%d entries=%d skipped=%d session=%u\n",
        width,
        height,
        d.entry_count,
        skipped,
        d.session
    );
    if (d.input_method && !access(d.input_method, X_OK))
    {
        start_program(&d, INPUT_METHOD_ENTRY);
    }
    STARTUP_WAIT("shell", "compositor");
    int status = gui_shell_run(d.shell);
    disk_close(&d.disk);
    sc_stop(&d.appearance);
#ifndef OK_GUI_NATIVE
    /* sessiond has the compositor close the session before it signals the
     * leader: after a granted request, a lost connection is that end. The
     * answer may still wait beside it. */
    if (status && d.call.fd >= 0)
    {
        session_reply(&d);
    }
    int programs = d.programs.count;
    pg_stop_all(&d.programs, STOP_GRACE_MS);
    drop_call(&d);
#else
    int programs = 0;
    /* The windows can be gone before the answer that said so was read. */
    struct pollfd reply = {.fd = d.control, .events = POLLIN};
    /* Notices of crashed programs may be queued before it, each read in two parts. */
    for (int left = 66; left && d.pending && d.control >= 0 && poll(&reply, 1, 0) > 0; --left)
    {
        session_reply(&d);
    }
#endif
    if (d.leaving)
    {
        status = 0;
    }
    im_drop(&d);
    note_close(&d);
    if (d.note_listener >= 0)
    {
        close(d.note_listener);
        unlink(d.notify_address.sun_path);
    }
#ifdef OK_GUI_NATIVE
    drop_key(&d);
    if (d.key_listener >= 0)
    {
        close(d.key_listener);
        unlink(d.key_path);
    }
#endif
    if (d.im_listen >= 0)
    {
        close(d.im_listen);
        unlink(d.im_path);
    }
    if (d.surfaces[SURFACE_CONFIRM].layer)
    {
        dk_confirm_close(&d.confirm);
    }
    for (int i = 0; i < WATCH_COUNT; ++i)
    {
        stop_watch(&d, &d.watches[i]);
    }
    if (d.mixer >= 0)
    {
        stop_mixer_watch(&d);
    }
    gui_shell_close(d.shell);
    for (int index = 0; index < SURFACES; ++index)
    {
        free(d.surfaces[index].state);
    }
    dk_entries_free(d.entries, d.entry_count);
    free(d.entries);
    dk_fonts_close(&d.fonts);
    gui_font_data_free(fonts);
    if (status || gui_reporting())
    {
        gui_message("OK_DESKTOP exit=%d programs=%d\n", status, programs);
    }
    return status;
}
