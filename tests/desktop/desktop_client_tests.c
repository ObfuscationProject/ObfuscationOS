/* Exercise the desktop callbacks with a model clock, launcher and layers. */
#define _GNU_SOURCE
#define TS_ZONE_DIR "."
#define main desktop_main
#define gui_shell_set_timer test_timer
#define gui_layer_redraw queue_redraw
#define gui_layer_open test_open_layer
#define gui_layer_close test_close_layer
#define gui_shell_output test_output
#define gui_shell_close_toplevel test_close_task
#ifdef OK_GUI_NATIVE
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>

static int model_peer(int fd, int level, int option, void* value, socklen_t* size)
{
    assert(fd >= 0 && level == SOL_SOCKET && option == SO_PEERCRED && *size == sizeof(struct ucred));
    *(struct ucred*)value = (struct ucred){.pid = getpid(), .uid = geteuid()};
    return 0;
}

#define getsockopt model_peer
#define gui_shell_list_toplevels list_tasks
#define gui_shell_activate activate_task
#define gui_shell_minimize minimize_task
#endif
#define gui_shell_dismissed_press test_dismissed
#define gui_shell_watch test_watch
#define gui_shell_unwatch test_unwatch
#define sc_start test_start
#include "../../lib/audio/protocol.h"
#undef AUDIO_GRANT
#define AUDIO_GRANT "grant"
#define audio_watch model_mixer
static int subscriptions;
static int model_mixer(struct audio_state* state);
#include "../../lib/netproto/include/netproto/netproto.h"
#include "../idle_clock.h"
#include "desktop.h"

#include <assert.h>
static uint64_t ms;
static int clock_frames, reads;
static void draw_panel(void);
static time_t wall_offset = 1700000040;

static time_t model_time(time_t* unused)
{
    return wall_offset + (time_t)(ms / 1000);
}

static uint64_t model_now(void)
{
    return ms;
}

static int model_read(const char* path, dk_net* net)
{
    ++reads;
    return dk_net_read(path, net);
}

static void model_damage(gui_layer* layer, int x, int y, int width, int height)
{
    assert(width > 0 && height == OK_THEME_PANEL_HEIGHT);
    draw_panel();
}

#define gui_layer_damage model_damage
#define dk_net_read model_read
#define gui_now_ms model_now
#define time model_time
#ifndef OK_GUI_NATIVE
#define pg_start model_start
#define pg_reap model_reap
#endif
#include "../../apps/gui/desktop/main.c"
#undef main
#ifdef OK_GUI_NATIVE
#undef getsockopt
#endif

static struct desktop desktop;

static void draw_panel(void)
{
    struct surface* s = &desktop.surfaces[SURFACE_PANEL];
    static uint32_t pixels[1024 * OK_THEME_PANEL_HEIGHT];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 1024, OK_THEME_PANEL_HEIGHT, 1024);
    draw(s, &canvas);
    presented(s, ++clock_frames, 0);
}

static int redraws[SURFACES];
static int closes, calls;
static int reports, service;
static int interval;
#ifdef OK_GUI_NATIVE
static void (*cancel_keys)(void*);
#endif
#ifndef OK_GUI_NATIVE
static int status_next, entry_next = -1, logged, launched;

pg_child* model_start(pg_table* table, int entry, char** argv, const char* dir)
{
    static pg_child child;
    assert(!entry && !argv[2]);
    if (desktop.store_root)
    {
        assert(!strcmp(argv[0], "/usr/pkg/bin/draw") && !strcmp(argv[1], "-v2"));
    }
    else
    {
        assert(!strcmp(argv[0], "/bin/wledit") && !strcmp(argv[1], "notes.txt"));
    }
    ++launched;
    return &child;
}

int model_reap(pg_table* table, pid_t* pid, int* entry, int* status, int* fd)
{
    if (entry_next < 0)
    {
        return 0;
    }
    *pid = 55;
    *entry = entry_next;
    *status = status_next;
    *fd = -1;
    entry_next = -1;
    return 1;
}
#endif

void test_timer(gui_shell* shell, int ms)
{
    interval = ms;
}

gui_layer* test_open_layer(gui_shell* shell, const gui_layer_options* options, const gui_layer_handlers* h, void* user)
{
    struct surface* s = user;
    if (s->kind == SURFACE_NOTICE)
    {
        assert(options->layer == GUI_LAYER_OVERLAY && options->keyboard == GUI_KEYBOARD_NONE);
    }
#ifdef OK_GUI_NATIVE
    if (s->kind == SURFACE_SHEET)
    {
        cancel_keys = h->key_cancel;
    }
#endif
    return (gui_layer*)((char*)&desktop + s->kind);
}

void test_close_layer(gui_layer* layer)
{
}

void test_output(const gui_shell* shell, int* width, int* height)
{
    *width = 800;
    *height = 600;
}

void test_close_task(gui_shell* shell, uint32_t id)
{
    assert(id == 513);
    ++closes;
}

static int deny_watch;

void test_unwatch(gui_shell* shell, int fd)
{
}

int test_watch(gui_shell* shell, int fd, short events)
{
    return deny_watch ? -1 : 0;
}

int test_start(
    struct sc_call* call,
    const char* path,
    enum sc_request request,
    const char* user,
    unsigned id,
    const void* secret,
    size_t n
)
{
    if (request == SC_APPEARANCE)
    {
        assert(id == 7 && !secret && !n);
        assert(!strcmp(user, reports ? "111" : "000"));
        int channel[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, channel));
        call->fd = channel[0];
        service = channel[1];
        ++reports;
        return 0;
    }
#ifndef OK_GUI_NATIVE
    if (request == SC_FAULT)
    {
        assert(!strcmp(user, "editor") && id == SIGSEGV && !secret && !n);
        ++logged;
        return ENOENT;
    }
#endif
    assert(request == SC_LOGOUT);
    call->fd = 10;
    call->request = request;
    ++calls;
    return 0;
}

int test_dismissed(const gui_shell* shell)
{
    return 0;
}

#ifdef OK_GUI_NATIVE
static int listed, activated, minimized;

int list_tasks(gui_shell* shell)
{
    ++listed;
    return 0;
}

void activate_task(gui_shell* shell, uint32_t id)
{
    activated = id;
}

void minimize_task(gui_shell* shell, uint32_t id)
{
    minimized = id;
}

static void send_action(struct desktop* d, unsigned char action)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    assert(write(pair[0], &action, 1) == 1);
    close(pair[0]);
    accept_action(d, pair[1]);
    assert(d->key_fd == -1);
}

static void remote_actions(void)
{
    static struct desktop d;
    dk_entry entry = {0};
    d.entries = &entry;
    d.key_listener = d.key_fd = d.mixer = -1;
    d.spaces.count = 2;
    toplevel(&d, 12, getpid() + 1, GUI_TOPLEVEL_ACTIVATED, "one", "First");
    toplevel(&d, 13, getpid(), 0, "two", "Second");
    d.listed = 1;
    send_action(&d, GUI_SC_NEXT);
    struct surface* sheet = &d.surfaces[SURFACE_SHEET];
    assert(listed && !sheet->layer);
    d.spaces.tasks[0].pid = getpid();
    send_action(&d, GUI_SC_NEXT);
    assert(sheet->layer && d.sheet.kind == DK_SWITCH && d.sheet.target == 13 && !activated);
    send_action(&d, GUI_SC_ACCEPT);
    assert(!sheet->layer && activated == 13);
    perform(&d, GUI_SC_FORWARD, 0);
    assert(d.spaces.current == 1 && minimized == 13 && (d.panel.tasks[0].state & DK_OTHER_DESKTOP));
    perform(&d, GUI_SC_BACK, 0);
    assert(!d.spaces.current && activated == 12 && !(d.panel.tasks[0].state & DK_OTHER_DESKTOP));
    perform(&d, GUI_SC_ALL, 0);
    assert(d.spaces.tasks[0].all);
    perform(&d, GUI_SC_DESKTOP, 0);
    assert(d.spaces.showing && d.spaces.tasks[0].hidden == DK_SHOWING);
    perform(&d, GUI_SC_DESKTOP, 0);
    assert(!d.spaces.showing && !d.spaces.tasks[0].hidden);
    int channel[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, channel));
    d.control = channel[0];
    d.entry_count = 1;
    strcpy(d.entries[0].exec, SHOT_PROGRAM);
    send_action(&d, GUI_SC_AREA);
    assert(sheet->layer && d.sheet.kind == DK_CAPTURE && !d.pending);
    gui_key enter = {.pressed = 1, .sym = GUI_KEY_ENTER};
    surface_key(sheet, &enter);
    assert(!d.pending);
    sheet->shown = 1;
    surface_key(sheet, &enter);
    struct native_command command;
    assert(read(channel[1], &command, sizeof(command)) == sizeof(command) && command.shot == SHOT_AREA);
    close(channel[0]);
    close(channel[1]);
}

static void write_settings(const char* text);

static struct desktop* action_model(void)
{
    static struct desktop d;
    static dk_entry entries[3];
    memset(&d, 0, sizeof(d));
    memset(entries, 0, sizeof(entries));
    d.entries = entries;
    d.key_listener = d.key_fd = d.control = d.mixer = -1;
    d.fonts = desktop.fonts;
    d.refresh_due = ms + 60000;
    d.spaces.count = 2;
    toplevel(&d, 12, getpid(), GUI_TOPLEVEL_ACTIVATED, "one", "First");
    toplevel(&d, 13, getpid(), 0, "two", "Second");
    toplevel_done(&d);
    activated = minimized = 0;
    return &d;
}

static void program_help(void)
{
    struct desktop* d = action_model();
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    d->control = pair[0];
    d->entry_count = 2;
    d->entries[0] = (dk_entry){.id = "files", .app_id = "one", .name_key = "files"};
    d->entries[1] = (dk_entry){.id = "help", .exec = "/bin/wledit --guide", .name_key = "help"};
    program_menu(d, task_entry(d, 0), 0, 8);
    int row = 0;
    while (row < d->sheet.count && d->sheet.rows[row].action != OPEN_HELP)
    {
        ++row;
    }
    assert(row < d->sheet.count);
    sheet_action(d, row);
    struct native_command command;
    assert(read(pair[1], &command, sizeof(command)) == sizeof(command));
    assert(command.action == NATIVE_RUN && !strcmp(command.id, "help"));
    assert(!strcmp(command.exec, "/bin/wledit --guide=files"));
    close(pair[0]);
    close(pair[1]);
}

static void lock_after_launch(void)
{
    for (int document = 0; document <= 1; ++document)
    {
        struct desktop* d = action_model();
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
        d->control = pair[0];
        d->entry_count = 1;
        strcpy(d->entries[0].id, "files");
        strcpy(d->entries[0].exec, "/bin/files");
        int launch = document ? NATIVE_DOCUMENT : NATIVE_RUN;
        assert(!submit(d, launch, 0, 0, NULL));
        struct native_command command;
        assert(read(pair[1], &command, sizeof(command)) == sizeof(command));
        if (document)
        {
            choose_power(d, DK_LOCK);
        }
        else
        {
            perform(d, GUI_SC_LOCK, 1);
            perform(d, GUI_SC_LOCK, 1);
        }
        struct native_fault fault = {.tag = '!', .id = "files"};
        assert(write(pair[1], &fault, sizeof(fault)) == sizeof(fault));
        session_reply(d);
        session_reply(d);
        assert(d->fault_count == 1);
        assert(d->pending == launch && read(pair[1], &command, sizeof(command)) < 0 && errno == EAGAIN);
        assert(write(pair[1], document ? "-" : "+", 1) == 1);
        session_reply(d);
        assert(d->pending == NATIVE_LOCK);
        assert(read(pair[1], &command, sizeof(command)) == sizeof(command) && command.action == NATIVE_LOCK);
        assert(write(pair[1], "+", 1) == 1);
        session_reply(d);
        assert(!d->pending && read(pair[1], &command, sizeof(command)) < 0 && errno == EAGAIN);
        close(pair[0]);
        close(pair[1]);
    }
}

static void launch_in_progress(void)
{
    struct desktop* d = action_model();
    d->pending = NATIVE_RUN;
    perform(d, GUI_SC_FORWARD, 1);
    assert(d->spaces.current == 1 && d->pending == NATIVE_RUN);
    d->entry_count = 1;
    strcpy(d->entries[0].exec, SHOT_PROGRAM);
    request_shot(d, SHOT_AREA);
    assert(d->pending == NATIVE_RUN && d->surfaces[SURFACE_NOTICE].layer);
}

static void reduced_space(void)
{
    struct desktop* d = action_model();
    dk_spaces_resize(&d->spaces, 3);
    change_space(d, 1);
    toplevel(d, 14, getpid(), GUI_TOPLEVEL_ACTIVATED, "three", "Third");
    change_space(d, 2);
    toplevel(d, 14, getpid(), GUI_TOPLEVEL_MINIMIZED, "three", "Third");
    toplevel(d, 15, getpid(), GUI_TOPLEVEL_ACTIVATED, "four", "Fourth");
    perform(d, GUI_SC_DESKTOP, 0);
    toplevel(d, 15, getpid(), GUI_TOPLEVEL_MINIMIZED, "four", "Fourth");
    assert(d->spaces.showing);
    write_settings("desktops = 2\n");
    apply_settings(d);
    assert(d->spaces.current == 1 && !d->spaces.showing && !d->spaces.focus[2]);
    assert(activated == 14 && !d->spaces.tasks[3].hidden);
}

static void restored_task(void)
{
    struct desktop* d = action_model();
    perform(d, GUI_SC_DESKTOP, 0);
    toplevel(d, 12, getpid(), GUI_TOPLEVEL_MINIMIZED, "one", "First");
    toplevel(d, 13, getpid(), GUI_TOPLEVEL_MINIMIZED, "two", "Second");
    toplevel(d, 12, getpid(), GUI_TOPLEVEL_ACTIVATED, "one", "First");
    minimized = 0;
    change_space(d, 1);
    assert(minimized == 12);
    minimized = 0;
    toplevel(d, 12, getpid(), GUI_TOPLEVEL_ACTIVATED, "one", "First");
    assert(minimized == 12 && active_task(d) < 0);
}

static void manual_minimize(void)
{
    struct desktop* d = action_model();
    toplevel_removed(d, 13);
    perform(d, GUI_SC_DESKTOP, 0);
    toplevel(d, 12, getpid(), GUI_TOPLEVEL_MINIMIZED, "one", "First");
    toplevel(d, 12, getpid(), GUI_TOPLEVEL_ACTIVATED, "one", "First");
    toplevel(d, 12, getpid(), GUI_TOPLEVEL_MINIMIZED, "one", "First");
    perform(d, GUI_SC_DESKTOP, 0);
    assert(!activated);
}

static void wheel_menu(void)
{
    struct desktop* d = action_model();
    program_menu(d, -1, 0, 10);
    assert(d->surfaces[SURFACE_SHEET].layer);
    d->visible.layout = (struct dk_layout){.width = 800, .menu_width = 40, .pin_x = 80};
    struct surface panel = {.desktop = d, .kind = SURFACE_PANEL};
    surface_wheel(&panel, 50, 10, 1);
    assert(d->spaces.current == 1 && !d->surfaces[SURFACE_SHEET].layer);
}

static void stale_menu(void)
{
    struct desktop* d = action_model();
    program_menu(d, -1, 0, 10);
    d->spaces.tasks[0].home = 1;
    sheet_action(d, 0);
    assert(!activated);
}

static void stale_panel(void)
{
    struct desktop* d = action_model();
    d->visible.layout = (struct dk_layout){
        .width = 800,
        .tasks_x = 40,
        .task_width = 100,
        .shown = 1,
        .im_x = 600,
        .net_x = 620,
        .sound_x = 640,
        .clock_x = 660,
        .power_x = 760,
        .more_x = -1
    };
    d->visible.id[0] = 13;
    change_space(d, 1);
    panel_button(d, 50, 10, 0x110, 1);
    assert(!activated);
}

static void switch_hold(void)
{
    struct desktop* d = action_model();
    perform(d, GUI_SC_NEXT, 1);
    ms += 6000;
    tick(d);
    perform(d, GUI_SC_ACCEPT, 1);
    assert(activated == 13 && !d->surfaces[SURFACE_SHEET].layer);
    perform(d, GUI_SC_LEFT_HALF, 1);
    assert(d->preview_due);
    ms += 500;
    tick(d);
    assert(!d->surfaces[SURFACE_SHEET].layer);
}

static void switch_focus(void)
{
    struct desktop* d = action_model();
    perform(d, GUI_SC_NEXT, 1);
    toplevel(d, 12, getpid(), 0, "one", "First");
    toplevel(d, 13, getpid(), GUI_TOPLEVEL_ACTIVATED, "two", "Second");
    toplevel_done(d);
    assert(!d->surfaces[SURFACE_SHEET].layer);
    perform(d, GUI_SC_ACCEPT, 1);
    assert(!activated);
}

static void local_cancel(void)
{
    struct desktop* d = action_model();
    perform(d, GUI_SC_NEXT, 0);
    struct surface* sheet = &d->surfaces[SURFACE_SHEET];
    assert(sheet->layer && d->sheet.target == 13);
    surface_key(sheet, &(gui_key){.pressed = 1, .sym = GUI_KEY_LEFT});
    assert(d->sheet.target == 12 && !activated);
    surface_key(sheet, &(gui_key){.pressed = 1, .sym = GUI_KEY_RIGHT});
    assert(d->sheet.target == 13 && !activated);
    if (cancel_keys)
    {
        cancel_keys(sheet);
    }
    assert(!sheet->layer && !activated);
    sheet_begin(d, DK_CAPTURE, "Actions");
    row(&d->sheet, 0, 0, "First");
    row(&d->sheet, 0, 0, "Last");
    show_sheet(d, 0);
    assert(sheet->layer);
    sheet_key(d, &(gui_key){.pressed = 1, .sym = GUI_KEY_CHAR, .utf8 = "l"});
    assert(d->sheet.selected == 1);
    sheet_key(d, &(gui_key){.pressed = 1, .sym = GUI_KEY_PAGE_DOWN});
    assert(d->sheet.selected == 1);
    sheet_key(d, &(gui_key){.pressed = 1, .sym = GUI_KEY_PAGE_UP});
    assert(!d->sheet.selected);
    close_popups(d);
}

static void extended_code(void)
{
    gui_shortcuts keys;
    gui_shortcuts_parse(&keys, "");
    assert(gui_shortcut(&keys, &(gui_key){.code = 355, .pressed = 1}) < 0);
    assert(!gui_valid_chord(gui_chord(355, 0)));
}

static void stale_pins(void)
{
    struct desktop* d = action_model();
    d->entry_count = 3;
    strcpy(d->entries[0].id, "a");
    strcpy(d->entries[1].id, "b");
    strcpy(d->entries[2].id, "c");
    write_settings("pin1 = a\npin2 = b\n");
    apply_settings(d);
    write_settings("pin1 = a\npin2 = b\npin3 = c\n");
    change_pin(d, "b", -1, 0);
    apply_settings(d);
    assert(d->panel.pin_count == 3 && !strcmp(d->panel.pins[0], "b") && !strcmp(d->panel.pins[2], "c"));
}

static void reordered_menu(void)
{
    struct desktop* d = action_model();
    d->entry_count = 2;
    strcpy(d->entries[0].id, "a");
    strcpy(d->entries[1].id, "b");
    write_settings("pin1 = a\npin2 = b\n");
    apply_settings(d);
    panel_menu(d);
    assert(d->surfaces[SURFACE_SHEET].layer);
    write_settings("pin1 = b\npin2 = a\n");
    apply_settings(d);
    assert(!d->surfaces[SURFACE_SHEET].layer);
}

static void pending_reopen(void)
{
    struct desktop* d = action_model();
    d->pending = NATIVE_RUN;
    d->entry_count = 1;
    strcpy(d->entries[0].id, "files");
    d->fault_count = d->notice.fault = 1;
    sheet_begin(d, DK_CHOICES, "Panel");
    row(&d->sheet, REOPEN, 0, "Open again");
    sheet_action(d, 0);
    assert(d->fault_count == 1 && d->pending == NATIVE_RUN);
}

static void desktop_models(const dk_fonts* fonts)
{
    gui_shortcuts keys, parsed;
    gui_shortcuts_parse(&keys, "");
    char value[GUI_SC_COUNT * 4 + 1], line[128];
    gui_shortcuts_write(&keys, value);
    gui_shortcuts_parse(&parsed, value);
    for (int i = 0; i < GUI_SC_COUNT; ++i)
    {
        assert(gui_valid_chord(keys.chord[i]));
        assert(gui_binding_for(&parsed, keys.chord[i]) == i);
        gui_shortcut_line(&keys, i, 1, line, sizeof(line));
        assert(strstr(line, "    ") && *line);
    }
    parsed.chord[1] = parsed.chord[0];
    gui_shortcuts_write(&parsed, value);
    gui_shortcuts_parse(&parsed, value);
    assert(!memcmp(&parsed, &keys, sizeof(keys)));
    gui_key super = {.code = 126, .pressed = 1, .mods = GUI_MOD_SUPER};
    assert(gui_shortcut(&keys, &super) < 0);
    super.pressed = 0;
    assert(gui_shortcut(&keys, &super) == GUI_SC_LAUNCHER);
    super.pressed = 1;
    assert(gui_shortcut(&keys, &super) < 0);
    assert(gui_shortcut(&keys, &(gui_key){.code = 10, .pressed = 1, .mods = GUI_MOD_SUPER}) == GUI_SC_LAST_PROGRAM);
    super.pressed = 0;
    assert(gui_shortcut(&keys, &super) < 0);
    assert(
        gui_shortcut(&keys, &(gui_key){.code = 15, .pressed = 1, .mods = GUI_MOD_SHIFT | GUI_MOD_ALT})
        == GUI_SC_PREVIOUS
    );
    assert(
        gui_shortcut(&keys, &(gui_key){.code = 105, .pressed = 1, .mods = GUI_MOD_SUPER | GUI_MOD_SHIFT})
        == GUI_SC_TOP_LEFT
    );
    assert(
        gui_shortcut(&keys, &(gui_key){.code = 106, .pressed = 1, .mods = GUI_MOD_SUPER | GUI_MOD_ALT})
        == GUI_SC_BOTTOM_RIGHT
    );

    dk_spaces spaces = {0};
    dk_spaces_resize(&spaces, 8);
    dk_spaces_resize(&spaces, 9);
    assert(spaces.count == 8);
    spaces.tasks[1].home = 7;
    spaces.tasks[2].all = 1;
    spaces.tasks[2].home = 3;
    static dk_panel panel;
    panel.width = 1024;
    panel.desktops = 8;
    assert(dk_pin_edit(&panel, "files", 0) && dk_pin_edit(&panel, "editor", 0));
    assert(dk_pin_edit(&panel, "editor", -1) && !dk_pin_index(&panel, "editor"));
    assert(!dk_pin_edit(&panel, "editor", -1) && dk_pin_edit(&panel, "files", 0));
    for (int i = 0; i < 3; ++i)
    {
        dk_panel_task(&panel, i + 1, dk_here(&spaces, i) ? 0 : DK_OTHER_DESKTOP, "app", "test");
    }
    struct dk_layout layout = dk_panel_layout(&panel, fonts);
    assert(layout.total == 2 && layout.index[1] == 2 && layout.pin_count == 1);
    int task;
    assert(dk_layout_hit(layout, layout.pin_x, 10, &task) == DK_HIT_PIN && task == 0);
    assert(dk_layout_hit(layout, layout.menu_width + 1, 10, &task) == DK_HIT_SPACE);
    panel.width = 360;
    layout = dk_panel_layout(&panel, fonts);
    assert(!layout.pin_count && layout.task_width > 0);
    assert(dk_cycle(&panel, &spaces, 1, 1) == 2 && dk_cycle(&panel, &spaces, 1, -1) == 2);
    assert(dk_visibility(&spaces, 1, 0) == -1 && dk_visibility(&spaces, 1, GUI_TOPLEVEL_MINIMIZED) == 0);
    spaces.current = 7;
    assert(dk_visibility(&spaces, 1, GUI_TOPLEVEL_MINIMIZED) == 1 && dk_visibility(&spaces, 2, 0) == 0);
    spaces.showing = 1;
    assert(dk_visibility(&spaces, 1, GUI_TOPLEVEL_MINIMIZED) == 0 && dk_visibility(&spaces, 2, 0) == -1);
    spaces.showing = 0;
    assert(
        !dk_visibility(&spaces, 1, GUI_TOPLEVEL_MINIMIZED) && dk_visibility(&spaces, 2, GUI_TOPLEVEL_MINIMIZED) == 1
    );
    dk_spaces_resize(&spaces, 2);
    assert(spaces.current == 1 && spaces.tasks[1].home == 1);
    dk_spaces_remove(&spaces, 1, 2);
    assert(spaces.tasks[1].all && !spaces.tasks[2].all);

    dk_sheet sheet = {.kind = DK_DATE, .date = {.tm_year = 100, .tm_mon = 1, .tm_mday = 29, .tm_wday = 2}};
    assert(dk_calendar_days(1900, 1) == 28 && dk_calendar_days(2000, 1) == 29);
    dk_month(&sheet.date, 1);
    assert(sheet.date.tm_mon == 2 && sheet.date.tm_wday == 3);
    dk_month(&sheet.date, -1);
    assert(sheet.date.tm_mon == 1 && sheet.date.tm_wday == 2);
    assert(dk_sheet_hit(&sheet, 250, 10) == 1);
    sheet.kind = DK_CHOICES;
    sheet.selected = sheet.count = DK_ROWS;
    row(&sheet, OPEN_POWER, 0, "Power");
    assert(dk_sheet_hit(&sheet, 50, 50) == DK_ROWS);
    dk_sheet_describe(&sheet, line, sizeof(line));
    memset(&sheet, 0, sizeof(sheet));
    assert(!dk_sheet_restore(&sheet, line) && !strcmp(sheet.rows[0].label, "Power"));

    char cwd[512];
    assert(getcwd(cwd, sizeof(cwd)) && !setenv("XDG_RUNTIME_DIR", cwd, 1));
    struct gui_recent recent;
    assert(!gui_recent_list("terminal", &recent, "/a"));
    assert(gui_recent_list("editor", &recent, "/a b") == 1);
    assert(gui_recent_list("editor", &recent, "/c") == 2);
    assert(gui_recent_list("editor", &recent, "/a b") == 2);
    assert(
        gui_recent_list("editor", &recent, NULL) == 2 && !strcmp(recent.path[0], "/a b")
        && !strcmp(recent.path[1], "/c")
    );
    unlink("recent-editor");
    remote_actions();
    static dk_panel restored;
    char state[1024];
    dk_panel_describe(&panel, state, sizeof(state));
    assert(!dk_panel_restore(&restored, state) && restored.desktops == 8 && restored.pin_count == 1);
    assert(restored.tasks[1].state & DK_OTHER_DESKTOP);
    write_settings("access = 7\n");
    dk_fonts large;
    assert(!dk_fonts_open(&large, fonts->data));
    assert(gui_fontset_size(large.ui) == OK_THEME_FONT_UI + 2 && gui_access_read() == 7);
    dk_fonts_close(&large);
    uint32_t pixel = 0;
    gui_canvas canvas;
    gui_canvas_init(&canvas, &pixel, 1, 1, 1);
    gui_fill(&canvas, 0, 0, 1, 1, OK_THEME_MUTED);
    assert(pixel == OK_THEME_MUTED);
    canvas.contrast = 1;
    gui_fill(&canvas, 0, 0, 1, 1, OK_THEME_MUTED);
    assert(pixel == OK_THEME_INK);
}
#endif

static void panel_click(struct desktop* d)
{
    memset(d->surfaces, 0, sizeof(d->surfaces));
    struct surface panel = {.desktop = d, .kind = SURFACE_PANEL};
    static uint32_t pixels[1280 * OK_THEME_PANEL_HEIGHT];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 1280, OK_THEME_PANEL_HEIGHT, 1280);
    for (int id = 512; id <= 514; ++id)
    {
        toplevel(d, id, 1, 0, "app", "title");
    }
    draw(&panel, &canvas);
    presented(&panel, 1, 0);
    int task, x = 0;
    while (x < 1280 && (dk_panel_hit(&d->panel, &d->fonts, x, 10, &task) != DK_HIT_TASK || task != 1))
    {
        ++x;
    }
    assert(x < 1280);
    toplevel_removed(d, 512);
    draw(&panel, &canvas);
    panel_button(d, x, 10, 0x112, 1);
    assert(closes == 1);
    toplevel_removed(d, 513);
    panel_button(d, x, 10, 0x112, 1);
    assert(closes == 1);
    toplevel_removed(d, 514);
    closes = 0;
}

static void leave(struct desktop* d)
{
    memset(d->surfaces, 0, sizeof(d->surfaces));
    d->call.fd = -1;
#ifdef OK_GUI_NATIVE
    int control[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, control));
    d->control = control[0];
    struct native_command command;
    d->entry_count = 1;
    strcpy(d->entries[0].exec, "/bin/wledit");
    start_program(d, 0);
    assert(read(control[1], &command, sizeof(command)) == sizeof(command));
    assert(command.action == NATIVE_RUN && !strcmp(command.exec, "/bin/wledit"));
    assert(write(control[1], "+", 1) == 1);
    ready(d, d->control, POLLIN);
    strcpy(d->entries[0].exec, SHOT_PROGRAM);
    struct surface menu = {.desktop = d, .kind = SURFACE_MENU, .layer = (gui_layer*)d};
    gui_key print = {.code = 99, .pressed = 2};
    surface_key(&menu, &print);
    assert(!d->pending);
    print.pressed = 1;
    print.mods = GUI_MOD_SHIFT;
    surface_key(&menu, &print);
    assert(read(control[1], &command, sizeof(command)) == sizeof(command));
    assert(command.action == NATIVE_RUN && !strcmp(command.exec, SHOT_PROGRAM) && command.shot == SHOT_AREA);
    assert(write(control[1], "+", 1) == 1);
    ready(d, d->control, POLLIN);
    d->entry_count = 0;
#endif
    assert(open_windows(d) == -1);
    toplevel_done(d);
    assert(!open_windows(d));
    toplevel(d, 513, 123, 0, "app", "dirty");
    assert(open_windows(d) == -1);
    toplevel_done(d);
    choose_power(d, DK_LOGOUT);
    assert(d->confirm.windows == 1);
    d->confirm.answer = 1;
    confirm_answered(d);
    assert(closes == 1 && !calls && d->waiting);
    menu_open_entry(d, 0);
    assert(d->waiting && ending(d));
    check_leave(d);
    assert(closes == 1 && !calls);
    d->close_deadline = 0;
    check_leave(d);
    assert(!calls && !d->waiting && d->confirm.windows == -2);
    d->confirm.answer = -1;
    confirm_answered(d);
    assert(!calls && d->panel.task_count == 1);
    choose_power(d, DK_LOGOUT);
    d->confirm.answer = 1;
    confirm_answered(d);
    assert(closes == 2 && !calls);
    toplevel_removed(d, 513);
    check_leave(d);
    assert(!calls && d->waiting);
    toplevel_done(d);
    check_leave(d);
    assert(!calls && d->confirm.windows == -2);
    d->confirm.answer = 1;
    confirm_answered(d);
#ifdef OK_GUI_NATIVE
    assert(!calls && read(control[1], &command, sizeof(command)) == sizeof(command));
    assert(command.action == NATIVE_LOGOUT);
    ++calls;
    close(control[1]);
    close(control[0]);
#endif
    assert(calls == 1 && !d->waiting && ending(d));
    choose_power(d, DK_LOCK);
    assert(calls == 1);
    for (int i = 1; i <= DK_MAX_TASKS + 1; ++i)
    {
        toplevel(d, i, 1, 0, "app", "title");
    }
    toplevel_done(d);
    assert(open_windows(d) == -1);
    for (int i = 1; i <= DK_MAX_TASKS; ++i)
    {
        toplevel_removed(d, i);
    }
    toplevel_done(d);
    assert(open_windows(d) == -1);
}

void queue_redraw(gui_layer* layer)
{
    const int kind = (int)((char*)layer - (char*)&desktop);
    ++redraws[kind];
}

static void write_settings(const char* text)
{
    FILE* stream = fopen("settings.conf", "w");
    assert(stream && fputs(text, stream) >= 0 && !fclose(stream));
}

/* The desktop reports itself, then waits for the session it belongs to. */
static void start_channel(const char* reply, int expected)
{
    int channel[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, channel));
    int own = fcntl(channel[1], F_DUPFD, 96);
    assert(own >= 96 && !close(channel[1]));
    char number[32], byte;
    snprintf(number, sizeof(number), "%d", own);
    assert(!setenv("OK_DESKTOP_START_FD", number, 1));
    fflush(NULL);
    pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        close(channel[0]);
        int result = start_allowed();
        _exit(!getenv("OK_DESKTOP_START_FD") && fcntl(own, F_GETFD) < 0 && errno == EBADF ? result + 1 : 9);
    }
    assert(!close(own));
    struct pollfd wait = {.fd = channel[0], .events = POLLIN};
    assert(poll(&wait, 1, 5000) == 1 && read(channel[0], &byte, 1) == 1 && byte == 'R');
    /* Still there: no answer is no permission. */
    int status;
    assert(!poll(&wait, 1, 50) && !waitpid(child, &status, WNOHANG));
    assert(write(channel[0], reply, strlen(reply)) == (ssize_t)strlen(reply) && !close(channel[0]));
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == expected + 1);
    assert(!unsetenv("OK_DESKTOP_START_FD"));
}

static void net_file(const char* content)
{
    FILE* f = fopen("next", "w");
    assert(f && fputs(content, f) >= 0 && !fclose(f) && !rename("next", "state"));
}

static int model_mixer(struct audio_state* state)
{
    state->master.volume = ++subscriptions == 1 ? 40 : 50;
    return open(AUDIO_GRANT, O_RDONLY);
}

static void idle(struct desktop* d)
{
    memset(d->surfaces, 0, sizeof(d->surfaces));
    memset(redraws, 0, sizeof(redraws));
    assert(!unsetenv("TZ"));
    d->net_path = "state";
    assert(!setenv(AUDIO_CHANNEL, "-1", 1));
    FILE* grant = fopen(AUDIO_GRANT, "w");
    assert(grant && !fclose(grant));
    net_file("address 192.0.2.1\n");
    tick(d);
    assert(!reads);
    d->panel.width = 1024;
    d->surfaces[SURFACE_PANEL].desktop = d;
    d->surfaces[SURFACE_PANEL].kind = SURFACE_PANEL;
    d->surfaces[SURFACE_PANEL].layer = (gui_layer*)((char*)d + SURFACE_PANEL);
    d->surfaces[SURFACE_BACKGROUND].layer = (gui_layer*)d;
    presented(&d->surfaces[SURFACE_PANEL], 1, 0);
    assert(interval == 1 && !reads);
    tick(d);
    /* The network state and the volume each ask for a redraw. */
    assert(reads == 1 && d->panel.net == DK_NET_UP && redraws[SURFACE_PANEL] == 2);
    assert(!redraws[SURFACE_BACKGROUND]);
    redraws[SURFACE_PANEL] = 0;
    d->surfaces[SURFACE_BACKGROUND].shown = 1;
    assert(d->watches[NETWORK].fd >= 0 && d->watches[TIME_ZONE].fd >= 0);
    struct idle_clock idle = {0};
    while (idle_wait(&idle, interval))
    {
        ms = (unsigned)idle.elapsed;
        tick(d);
    }
    /* Ten minutes, and the one check set up before the panel was shown. */
    assert(idle.wakes == 11 && clock_frames == 10 && reads == 1);
    assert(!redraws[SURFACE_PANEL] && !redraws[SURFACE_BACKGROUND]);
    assert(d->mixer >= 0 && subscriptions == 1 && d->panel.volume == 40);
    ready(d, d->mixer, POLLHUP);
    assert(d->mixer >= 0 && subscriptions == 2 && d->panel.volume == 50);
    /* An open Settings window is watched closely, and only then. */
    toplevel(d, 90, 0, 0, "org.obfuscationos.settings", "Settings");
    assert(interval == 1);
    tick(d);
    assert(interval == 1000);
    toplevel_removed(d, 90);
    ms += 1000;
    tick(d);
    assert(interval == 59000);
    memset(redraws, 0, sizeof(redraws));
    printf("idle seconds=600 wakes=%d clock=%d network_reads=%d background=0\n", idle.wakes, clock_frames, reads - 1);
    net_file("address 192.0.2.2\n");
    ready(d, d->watches[NETWORK].fd, POLLIN);
    assert(reads == 2 && !strcmp(d->net.address, "192.0.2.2") && !redraws[SURFACE_PANEL]);
    /* A lost watch and a refused reattach restore the old metadata check. */
    ms += 4000;
    deny_watch = 1;
    ready(d, d->watches[NETWORK].fd, POLLHUP);
    assert(d->watches[NETWORK].fd < 0 && interval == 5000);
    struct idle_clock fallback = {0};
    while (idle_wait(&fallback, interval))
    {
        ms += interval;
        tick(d);
    }
    assert(fallback.wakes == 120 && clock_frames == 20 && reads == 3);
    assert(!unlink(AUDIO_GRANT));
    ready(d, d->mixer, POLLHUP);
    assert(d->mixer < 0 && !d->panel.sound);
    unsetenv(AUDIO_CHANNEL);
    memset(redraws, 0, sizeof(redraws));
    net_file("interface eth0\n");
    wall_offset += 49; /* a second to the next minute */
    ms += 5000;
    tick(d);
    assert(d->panel.net == DK_NET_WAIT && redraws[SURFACE_PANEL] == 1 && interval == 1000);
    ms += 1000;
    tick(d);
    assert(clock_frames == 21 && reads == 4 && interval == 4000);
    program_failed(d, 0, ENOENT);
    assert(strstr(d->notice.body, gui_text("Packages", "软件包")));
    ms += 4000;
    tick(d);
    assert(interval == 2000 && d->surfaces[SURFACE_NOTICE].layer);
    ms += 2000;
    tick(d);
    assert(!d->surfaces[SURFACE_NOTICE].layer);
    assert(!unlink("state"));
    ms += 5000;
    tick(d);
    assert(!d->net.address[0] && !d->net.interface[0]);
    net_file("address 192.0.2.3\n");
    ms += 5000;
    tick(d);
    assert(d->net.state == DK_NET_UP && !strcmp(d->net.address, "192.0.2.3"));
    /* A zone notification must redraw the same minute on both backends. */
    int hour = d->panel.now.tm_hour;
    unsigned char record[TS_ZONE_SIZE];
    size_t length = ts_zone_encode((struct ts_zone){.city = 2}, record);
    assert(length && !gui_durable_write(TS_ZONE_PATH, record, length));
    ready(d, d->watches[TIME_ZONE].fd, POLLIN);
    assert(d->panel.now.tm_hour == (hour + 9) % 24 && !getenv("TZ"));
    assert(!unlink(TS_ZONE_PATH));
    ready(d, d->watches[TIME_ZONE].fd, POLLIN);
    assert(d->panel.now.tm_hour == hour);
    deny_watch = 0;
    stop_watch(d, &d->watches[TIME_ZONE]);
    stop_watch(d, &d->watches[USER_SETTINGS]);
    unlink("state");
}

static void faults(struct desktop* d)
{
    assert(program_fault(SIGBUS) == 7 && program_fault(SIGSEGV | 128) == 11);
    assert(program_fault(SIGABRT) && program_fault(SIGILL) && program_fault(SIGTRAP) && program_fault(SIGFPE));
    assert(!program_fault((SIGSEGV << 8) | 0x7f) && !program_fault(0xffff));
    d->call.fd = -1;
    d->entry_count = 2;
    d->entries[0] = (dk_entry){.id = "editor", .name_key = "edit", .exec = "/bin/wledit notes.txt"};
    d->entries[1] = (dk_entry){.id = "files", .name_key = "files", .exec = "/bin/wlfiles"};
    assert(!gui_names_parse("edit\tapp\t墨\tInk\t编辑器\tText Editor\n"));
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
#ifdef OK_GUI_NATIVE
    int ctl[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, ctl));
    d->control = ctl[0];
    d->pending = NATIVE_RUN;
    d->entry = 1;
    char event[34] = "!editor";
    event[33] = '+';
    assert(write(ctl[1], event, 4) == 4);
    session_reply(d);
    session_reply(d);
    assert(!d->fault_count && d->pending);
    assert(write(ctl[1], event + 4, 30) == 30);
    session_reply(d);
    assert(d->fault_count == 1 && d->pending);
    session_reply(d);
    assert(!d->pending);
#else
    const int quiet[] = {0, 256, 139 << 8, SIGHUP, SIGINT, SIGTERM, SIGKILL, SIGPIPE};
    for (unsigned i = 0; i < sizeof(quiet) / sizeof(quiet[0]); ++i)
    {
        entry_next = 0;
        status_next = quiet[i];
        reap(d);
        assert(!d->fault_count && !logged && !d->surfaces[SURFACE_NOTICE].layer);
    }
    entry_next = 0;
    status_next = SIGSEGV;
    reap(d);
    assert(logged == 1);
#endif
    struct surface* s = &d->surfaces[SURFACE_NOTICE];
    assert(s->layer && d->notice.fault && !d->notice_due && d->fault_count == 1);
    queue_fault(d, 0);
    queue_fault(d, 1);
    queue_fault(d, 1);
    assert(d->fault_count == 2);
    static uint32_t pixels[320 * 120];
    int width, height;
    dk_notice_size(&d->notice, &d->fonts, &width, &height);
    assert(width <= 320 && height <= 120);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, width, height, width);
    draw(s, &canvas);
    assert(!strcmp(d->notice.title, "Text Editor") && !strcmp(d->notice.body, "It closed unexpectedly."));
    gui_names_configure(GUI_NAMES_FUN, GUI_LOCALE_ZH);
    draw(s, &canvas);
    assert(!strcmp(d->notice.title, "墨") && !strcmp(d->notice.body, "程序意外退出了。"));
    presented(s, 1, 0);
    surface_button(s, 210, 78, 0x110, 1);
    surface_cancel(s);
    surface_button(s, 210, 78, 0x110, 0);
    surface_button(s, 210, 78, 0x110, 1);
    surface_button(s, 80, 78, 0x110, 0);
    assert(d->fault_count == 2);
    surface_button(s, 210, 78, 0x110, 1);
    surface_button(s, 210, 78, 0x110, 0);
    assert(d->fault_count == 1 && d->faults[0] == 1 && !s->shown);
#ifdef OK_GUI_NATIVE
    struct native_command command;
    assert(read(ctl[1], &command, sizeof(command)) == sizeof(command));
    assert(
        command.action == NATIVE_RUN && !strcmp(command.id, "editor") && !strcmp(command.exec, "/bin/wledit notes.txt")
    );
    assert(write(ctl[1], "+", 1) == 1);
    session_reply(d);
#else
    assert(launched == 1);
#endif
    presented(s, 1, 0);
    surface_button(s, 80, 78, 0x110, 1);
    surface_button(s, 80, 78, 0x110, 0);
    assert(!d->fault_count && !s->layer);
#ifdef OK_GUI_NATIVE
    assert(read(ctl[1], &command, sizeof(command)) < 0 && errno == EAGAIN);
    close(ctl[0]);
    close(ctl[1]);
#else
    assert(launched == 1);
#endif
    d->entry_count = 0;
}

static void notification_channel(struct desktop* d)
{
    d->inbox = (dk_inbox){.quiet = 1};
    d->entry_count = 1;
    d->entries[0] = (dk_entry){.id = "editor", .name_key = "edit"};
    const char request[] = "OKNOTE1 O finished\n";
#ifdef OK_GUI_NATIVE
    int channel[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, channel));
    d->control = channel[0];
#else
    d->programs.count = 1;
    d->programs.children[0] = (pg_child){.pid = 77, .entry = 0};
#endif
    for (int i = 0; i < 2; i++)
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
        d->note_fd = pair[0];
        d->note_pid = i ? 77 : 78;
        d->note_deadline = ms + 100;
        assert(write(pair[1], request, 5) == 5);
        note_read(d);
        assert(d->note_used == 5 && !d->inbox.count);
        assert(write(pair[1], request + 5, sizeof(request) - 6) == sizeof(request) - 6);
        note_read(d);
        close(pair[1]);
#ifdef OK_GUI_NATIVE
        struct native_command query;
        assert(read(channel[1], &query, sizeof(query)) == sizeof(query));
        assert(query.action == NATIVE_IDENTIFY && query.shot == (unsigned)d->note_pid);
        struct native_fault reply = {.tag = '?'};
        if (i)
        {
            strcpy(reply.id, "editor");
        }
        assert(write(channel[1], &reply, sizeof(reply)) == sizeof(reply));
        session_reply(d);
        session_reply(d);
#endif
        assert(d->inbox.count == i && !d->surfaces[SURFACE_NOTICE].layer);
    }
    assert(!strcmp(d->inbox.items[0].reopen, "editor") && !strcmp(d->inbox.items[0].notice.body, "finished"));
    d->visible.layout = (struct dk_layout){.width = 800, .clock_x = 680, .power_x = 762};
    panel_button(d, 710, 10, 0x110u, 1);
    assert(d->surfaces[SURFACE_SHEET].layer && d->sheet.kind == DK_DATE);
    assert(dk_sheet_hit(&d->sheet, 150, 280) == 2);
    calendar_key(d, &(gui_key){.pressed = 1, .sym = GUI_KEY_TAB});
    assert(d->sheet.selected == 2);
    panel_button(d, 710, 10, 0x111u, 1);
    assert(!d->surfaces[SURFACE_SHEET].layer);
    struct surface* inbox = &d->surfaces[SURFACE_INBOX];
    assert(inbox->layer);
    d->inbox.count = DK_VISIBLE + 2;
    strcpy(d->inbox.items[2].notice.title, "Updates");
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_CHAR, .utf8 = "u"});
    assert(d->inbox.selected == 2);
    surface_key(inbox, &(gui_key){.pressed = 2, .sym = GUI_KEY_CHAR, .utf8 = "d"});
    assert(d->inbox.quiet);
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_END});
    assert(d->inbox.selected == DK_VISIBLE + 1);
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_PAGE_UP});
    assert(d->inbox.selected == 1);
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_TAB, .mods = GUI_MOD_SHIFT});
    assert(!d->inbox.selected);
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_PAGE_DOWN});
    assert(d->inbox.selected == DK_VISIBLE);
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_HOME});
    assert(!d->inbox.selected);
    d->inbox.count = 1;
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_CHAR, .utf8 = {'d'}});
    assert(!d->inbox.quiet && !d->panel.unread);
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_DELETE});
    surface_key(inbox, &(gui_key){.pressed = 1, .sym = GUI_KEY_ESCAPE});
    assert(!inbox->layer && !d->inbox.count);
    d->inbox.quiet = 1;
    for (int i = 0; i < 3; i++)
    {
        if (i == 1)
        {
            d->entries[0] = (dk_entry){.id = "clock", .name_key = "clock", .exec = "/bin/wlclock"};
        }
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
        d->note_fd = pair[0];
        d->note_pid = 77;
        d->note_deadline = ms + 100;
        assert(write(pair[1], i == 2 ? "OKCLOCK1 G 0\n" : "OKCLOCK1 T 1\n", 13) == 13);
        note_read(d);
#ifdef OK_GUI_NATIVE
        struct native_command query;
        assert(read(channel[1], &query, sizeof(query)) == sizeof(query));
        assert(query.action == NATIVE_IDENTIFY && query.shot == 77);
        struct native_fault reply = {.tag = '?'};
        strcpy(reply.id, d->entries[0].id);
        assert(write(channel[1], &reply, sizeof(reply)) == sizeof(reply));
        session_reply(d);
        session_reply(d);
#endif
        clock_snapshot snapshot;
        ssize_t bytes = read(pair[1], &snapshot, sizeof(snapshot));
        if (!i)
        {
            assert(!bytes && !d->reminders.serial);
        }
        else
        {
            assert(
                bytes == sizeof(snapshot) && snapshot.timers[0].id == 1 && snapshot.timers[0].value == ms + 1000
                && !snapshot.rejected
            );
        }
        close(pair[1]);
    }
    assert(interval == 1000);
    ms += 1000;
    panel_time(d, ms);
    panel_time(d, ms);
    assert(d->inbox.count == 1 && !strcmp(d->inbox.items[0].reopen, "clock"));
    assert(!d->surfaces[SURFACE_NOTICE].layer && !d->reminders.view.timers[0].id);
    d->inbox = (dk_inbox){0};
#ifdef OK_GUI_NATIVE
    close(channel[0]);
    close(channel[1]);
    d->control = -1;
#else
    d->programs.count = 0;
#endif
    d->entry_count = 0;
}

static void fixture_file(FILE* info, const char* path, unsigned mode, const void* data, size_t size)
{
    char name[160], hex[65];
    snprintf(name, sizeof(name), "files/%s", path);
    FILE* file = fopen(name, "wb");
    assert(file && fwrite(data, 1, size, file) == size && !fclose(file) && !chmod(name, mode));
    struct np_sha256 hash;
    uint8_t digest[32];
    np_sha256_init(&hash);
    np_sha256_update(&hash, data, size);
    np_sha256_final(&hash, digest);
    gui_hex(hex, digest, 32);
    fprintf(info, "file %s %04o %zu %s\n", path, mode, size, hex);
}

static void generation(int version)
{
    static const unsigned char png[] = {137, 80, 78,  71, 13, 10,  26,  10, 0,  0,  0,  13,  73,  72, 68,  82, 0,   0,
                                        0,   1,  0,   0,  0,  1,   8,   2,  0,  0,  0,  144, 119, 83, 222, 0,  0,   0,
                                        12,  73, 68,  65, 84, 120, 156, 99, 16, 50, 9,  3,   0,   0,  248, 0,  157, 204,
                                        106, 33, 120, 0,  0,  0,   0,   73, 69, 78, 68, 174, 66,  96, 130};
    char name[12], entry[300];
    snprintf(name, sizeof(name), "%d", version);
    assert(!mkdir(name, 0755) && !chdir(name));
    const char* dirs[] = {"files", "files/bin", "files/share", "files/share/applications", "files/share/icons"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i)
    {
        assert(!mkdir(dirs[i], 0755));
    }
    FILE* info = fopen("info", "w");
    assert(info);
    fprintf(info, "name paint\nversion %d\narch x86_64\nlayout store\ndir bin 0755\n", version);
    if (version == 3)
    {
        fixture_file(info, "bin/chalk", 0755, "run", 3);
    }
    if (version == 1)
    {
        fixture_file(info, "bin/draw", 0755, "run", 3);
    }
    else
    {
        assert(!symlink("real", "files/bin/draw"));
        fprintf(info, "symlink bin/draw real\n");
        fixture_file(info, "bin/real", 0755, "run", 3);
    }
    fprintf(info, "dir share 0755\ndir share/applications 0755\n");
    fixture_file(info, "share/applications/bad.desktop", 0644, "bad", 3);
    if (version == 3)
    {
        const char* chalk = "ID=chalk\nNAME_EN=Chalk\nNAME_ZH=粉笔\nORDER=5\nEXEC=/usr/pkg/bin/chalk\n";
        fixture_file(info, "share/applications/chalk.desktop", 0644, chalk, strlen(chalk));
    }
    snprintf(
        entry,
        sizeof(entry),
        "ID=paint\nNAME_EN=Canvas %d\nNAME_ZH=画布\nORDER=%d\n"
        "EXEC=/usr/pkg/bin/draw -v%d\nICON=%s\n",
        version,
        version == 1 ? 80 : 10,
        version,
        version == 2 ? "editor" : "share/icons/paint.png"
    );
    fixture_file(info, "share/applications/paint.desktop", 0644, entry, strlen(entry));
    fprintf(info, "dir share/icons 0755\n");
    fixture_file(info, "share/icons/paint.png", 0644, png, sizeof(png));
    if (version == 3)
    {
        fprintf(info, "export bin/chalk\n");
    }
    fprintf(info, "export bin/draw\nend\n");
    assert(!fclose(info) && !chdir(".."));
}

static void store_menu(struct desktop* d)
{
    char root[] = "store-XXXXXX";
    assert(mkdtemp(root) && !chdir(root));
    const char* dirs[] = {"var", "var/pkg", "var/pkg/store", "var/pkg/store/paint", "usr", "usr/pkg", "usr/pkg/bin"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i)
    {
        assert(!mkdir(dirs[i], 0755));
    }
    assert(!chdir("var/pkg/store/paint"));
    generation(1);
    generation(2);
    generation(3);
    assert(!chdir("../../../.."));
    const char *cur = "var/pkg/store/paint/cur", *link = "usr/pkg/bin/draw";
    const char* target = "../../../var/pkg/store/paint/cur/files/bin/draw";
    d->session = 0;
    d->store_root = ".";
    watch_store(d);
    assert(d->watches[STORE].fd >= 0);
    d->entry_count = 1;
    d->entries[0] = (dk_entry){.id = "editor", .name_key = "edit", .order = 50, .icon = "editor"};
    assert(!symlink("1", cur) && !symlink(target, link));
    assert(!mkdir("var/pkg/txn", 0755));
    ready(d, d->watches[STORE].fd, POLLIN);
    assert(!d->store_loaded && d->entry_count == 1);
    assert(!rmdir("var/pkg/txn"));
#ifdef OK_GUI_NATIVE
    write_settings("pin1 = editor\npin2 = -\n");
    apply_settings(d);
    assert(!d->store_loaded && d->panel.pin_count == 1);
    write_settings("pin1 = paint\npin2 = editor\ndesktops = 3\nwallpaper = paper\n");
    apply_settings(d);
    assert(d->store_loaded && d->panel.pin_count == 2 && !strcmp(d->panel.pins[0], "paint"));
    assert(d->spaces.count == 3 && d->wallpaper == gui_wallpaper_find("paper"));
#endif
    open_popup(d, SURFACE_MENU);
    assert(d->store_loaded);
    assert(d->entry_count == 2 && d->menu.count == 2 && !refresh_entries(d));

    assert(!strcmp(d->entries[1].id, "paint") && !strcmp(d->entries[1].exec, "/usr/pkg/bin/draw -v1"));
    assert(d->entries[1].pixels && d->entries[1].width == 1 && d->entries[1].height == 1);
    assert(!gui_names_parse("paint\tapp\t墨\tInk\t编辑器\tText Editor\n"));
    gui_names_configure(GUI_NAMES_FUN, GUI_LOCALE_EN);
    assert(!strcmp(dk_entry_name(&d->entries[1]), "Canvas 1"));
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    assert(!strcmp(dk_entry_name(&d->entries[1]), "画布"));
    int width, height;
    dk_menu_size(&d->menu, &width, &height);
    static uint32_t pixels[640 * 480];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, width, height, width);
    dk_menu_draw(&d->menu, &d->fonts, &canvas);
    assert(pixels[56 * width + 184] == 0x123456);
#ifdef OK_GUI_NATIVE
    int ctl[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, ctl));
    d->control = ctl[0];
    start_program(d, 1);
    struct native_command command;
    assert(read(ctl[1], &command, sizeof(command)) == sizeof(command));
    assert(
        command.action == NATIVE_RUN && !strcmp(command.id, "paint") && !strcmp(command.exec, "/usr/pkg/bin/draw -v1")
    );
    assert(write(ctl[1], "+", 1) == 1);
    session_reply(d);
    close(ctl[0]);
    close(ctl[1]);
#endif
    d->menu.selected = 1;
    d->faults[0] = 1;
    d->fault_count = 1;
    assert(!unlink(cur) && !symlink("2", cur) && !dk_entry_active(".", &d->entries[1]));
    d->surfaces[SURFACE_MENU].height = height;
    ms += REFRESH_MS;
    tick(d);
    assert(!strcmp(d->entries[1].en, "Canvas 1"));
    assert(!gui_durable_create("var/pkg/txn", "done", 4));
    ready(d, d->watches[STORE].fd, POLLIN);
    stop_watch(d, &d->watches[STORE]);
    assert(!unlink("var/pkg/txn"));
    assert(d->entry_count == 2 && d->faults[0] == 0 && d->menu.selected == 0);
    assert(!strcmp(d->entries[0].en, "Canvas 2") && !strcmp(d->entries[0].icon, "editor"));
    assert(!unlink(cur) && !symlink("1", cur) && refresh_entries(d));
    assert(d->menu.selected == 1 && d->faults[0] == 1 && d->entries[1].pixels);
    assert(!unlink(link) && !symlink("../../../var/pkg/store/paint/1/files/bin/draw", link));
    assert(!dk_entry_active(".", &d->entries[1]) && refresh_entries(d) && d->entry_count == 1 && !d->fault_count);
    assert(!unlink(link) && !symlink(target, link) && refresh_entries(d));
    const char* program = "var/pkg/store/paint/1/files/bin/draw";
    assert(!rename(program, "saved") && !symlink("../../../2/files/bin/real", program));
    assert(!access(link, X_OK) && !dk_entry_active(".", &d->entries[1]));
    assert(refresh_entries(d) && d->entry_count == 1);
    assert(!unlink(program) && !rename("saved", program) && refresh_entries(d));
    uint32_t* picture = d->entries[1].pixels;
    const char* icon = "var/pkg/store/paint/1/files/share/icons/paint.png";
    assert(!rename(icon, "icon"));
    assert(!refresh_entries(d) && d->entries[1].pixels == picture);
    close_popups(d);
    open_popup(d, SURFACE_MENU);
    assert(d->entry_count == 2 && d->entries[1].pixels == picture && (picture[0] & 0xffffff) == 0x123456);
    const char* info = "var/pkg/store/paint/1/info";
    assert(!rename(info, "saved-info"));
    FILE* damaged = fopen(info, "w");
    assert(damaged && !fclose(damaged));
    assert(!dk_entry_active(".", &d->entries[1]) && refresh_entries(d) && d->entry_count == 1);
    assert(!rename("saved-info", info) && !refresh_entries(d));
    assert(!rename("icon", icon) && refresh_entries(d) && d->entries[1].pixels);
    close_popups(d);

    struct surface* notice = &d->surfaces[SURFACE_NOTICE];
    queue_fault(d, 1);
    assert(notice->layer && d->notice.fault);
    presented(notice, 1, 0);
    assert(!unlink(cur) && !symlink("2", cur));
#ifdef OK_GUI_NATIVE
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, ctl));
    d->control = ctl[0];
#endif
    surface_button(notice, 210, 78, 0x110, 1);
    surface_button(notice, 210, 78, 0x110, 0);
    assert(!notice->layer && !d->fault_count && !strcmp(d->entries[0].en, "Canvas 2"));
#ifdef OK_GUI_NATIVE
    assert(read(ctl[1], &command, sizeof(command)) == sizeof(command));
    assert(
        command.action == NATIVE_RUN && !strcmp(command.id, "paint") && !strcmp(command.exec, "/usr/pkg/bin/draw -v2")
    );
    assert(write(ctl[1], "+", 1) == 1);
    session_reply(d);
    close(ctl[0]);
    close(ctl[1]);
#else
    assert(launched == 2);
#endif
    queue_fault(d, 0);
    presented(notice, 1, 0);
    /* Even the same ID from the image cannot take over a crash notice. */
    strcpy(d->entries[1].id, "paint");
    assert(!unlink(cur) && !symlink("1", cur));
    surface_button(notice, 210, 78, 0x110, 1);
    surface_button(notice, 210, 78, 0x110, 0);
    assert(notice->layer && !d->notice.fault && !d->fault_count && d->entry_count == 1);
    assert(!strcmp(d->notice.title, gui_text("Canvas 2", "画布")));
    close_surface(d, SURFACE_NOTICE);
    assert(!d->entries[0].owner[0] && !strcmp(d->entries[0].id, "paint"));
    strcpy(d->entries[0].id, "editor");

    assert(!unlink(cur) && !symlink("3", cur));
    open_popup(d, SURFACE_MENU);
    assert(d->entry_count == 2 && d->entries[0].pixels);
    picture = d->entries[0].pixels;
    assert(!symlink("../../../var/pkg/store/paint/cur/files/bin/chalk", "usr/pkg/bin/chalk"));
    assert(refresh_entries(d) && d->entry_count == 3 && !strcmp(d->entries[0].id, "chalk"));
    assert(d->entries[1].pixels == picture && !refresh_entries(d));
    assert(!unlink("usr/pkg/bin/chalk") && refresh_entries(d) && d->entry_count == 2);
    assert(d->entries[0].pixels == picture && (picture[0] & 0xffffff) == 0x123456);
    assert(!unlink(cur) && refresh_entries(d) && d->entry_count == 1);
    assert(!strcmp(d->entries[0].id, "editor"));
    struct surface* menu = &d->surfaces[SURFACE_MENU];
    d->menu.count = 128;
    dk_menu_size(&d->menu, &width, &height);
    surface_button(menu, width - 30, height - 30, 0x110, 0);
    assert(d->menu.selected == 9);
    surface_wheel(menu, 30, 30, -1);
    assert(!d->menu.selected);
    close_popups(d);
    d->store_root = NULL;
    d->entry_count = 0;
    assert(!chdir(".."));
}

static void startup(void)
{
    start_channel("G", 0);
    start_channel("", -1);
    start_channel("X", -1);
    const char* invalid[] = {"", "2", "-1", "3!", "4294967299", "999999999999999999999999"};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
    {
        assert(!setenv("OK_DESKTOP_START_FD", invalid[i], 1));
        assert(start_allowed() < 0);
    }
    assert(!unsetenv("OK_DESKTOP_START_FD") && !start_allowed());
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    startup();
    setenv("OKGUI_TRACE", "0", 1);
    setenv("OKGUI_SETTINGS", "settings.conf", 1);
    write_settings("locale = en\naccess = 2\n");
    gui_names_load(NULL, NULL);
    struct desktop* d = &desktop;
    d->mixer = -1;
    for (int i = 0; i < WATCH_COUNT; i++)
    {
        d->watches[i].fd = -1;
    }
    assert(sizeof(*d) < 128 * 1024);
    d->entries = calloc(3, sizeof(*d->entries));
    assert(d->entries);
    d->entry_count = 1;
    strcpy(d->entries[0].id, "private");
    assert(!strcmp(program_id(d, 0), "-"));
    d->entry_count = 0;
    gui_font_data* data = gui_font_data_load(argv[1]);
    assert(data && !dk_fonts_open(&d->fonts, data) && !dk_confirm_open(&d->confirm, &d->fonts, DK_RESTART, 1));
    gui_fontset* initial = d->fonts.ui;
    read_settings(d);
    assert(initial == d->fonts.ui);
#ifdef OK_GUI_NATIVE
    assert(gui_fontset_size(d->fonts.ui) == OK_THEME_FONT_UI + 2);
#endif
    for (int kind = 0; kind < SURFACES; ++kind)
    {
        d->surfaces[kind].layer = (gui_layer*)((char*)d + kind);
        redraws[kind] = 0;
    }
    read_settings(d);
    assert(!redraws[SURFACE_PANEL] && !redraws[SURFACE_MENU]);
    assert(d->watches[USER_SETTINGS].fd >= 0);
    const char* next = "locale = zh\n# longer\n";
    assert(!gui_durable_write("settings.conf", next, strlen(next)));
    read_settings(d);
    assert(!redraws[SURFACE_PANEL] && gui_names_locale() == GUI_LOCALE_EN);
    ready(d, d->watches[USER_SETTINGS].fd, POLLIN);
    assert(gui_names_locale() == GUI_LOCALE_ZH);
    assert(gui_fontset_size(d->fonts.ui) == OK_THEME_FONT_UI);
    assert(!redraws[SURFACE_BACKGROUND] && redraws[SURFACE_PANEL] && redraws[SURFACE_MENU]);
    assert(redraws[SURFACE_POWER] && redraws[SURFACE_CONFIRM]);
    /* The open question changes its buttons with its text. */
    int width, height;
    dk_confirm_size(&width, &height);
    uint32_t* pixels = calloc((size_t)width * (size_t)height, 4);
    assert(pixels);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, width, height, width);
    dk_confirm_draw(&d->confirm, &d->fonts, &canvas);
    const uint32_t followed = gui_canvas_digest(&canvas);
    dk_confirm_close(&d->confirm);
    assert(!dk_confirm_open(&d->confirm, &d->fonts, DK_RESTART, 1));
    dk_confirm_draw(&d->confirm, &d->fonts, &canvas);
    assert(followed == gui_canvas_digest(&canvas));
    dk_confirm_close(&d->confirm);
    free(pixels);
    stop_watch(d, &d->watches[USER_SETTINGS]);
    deny_watch = 1;
    d->session = 7;
    d->appearance.fd = -1;
    write_settings("locale = en\n");
    read_settings(d);
    report_appearance(d);
    assert(reports == 1);
    write_settings("locale = zh\nnames = fun\nwallpaper = paper\nunknown = private\n");
    read_settings(d);
    report_appearance(d);
    assert(reports == 1);
    assert(write(service, "OKSESS1 OK\n", 11) == 11 && !close(service));
    report_appearance(d);
    assert(reports == 2);
    assert(!close(service));
    report_appearance(d);
    assert(reports == 3);
    assert(write(service, "OKSESS1 OK\n", 11) == 11 && !close(service));
    report_appearance(d);
    assert(reports == 3 && d->appearance.fd < 0);
    assert(d->watches[USER_SETTINGS].fd < 0);
    deny_watch = 0;
    idle(d);
    faults(d);
    notification_channel(d);
    store_menu(d);
    panel_click(d);
    leave(d);
#ifdef OK_GUI_NATIVE
    desktop_models(&d->fonts);
    program_help();
    lock_after_launch();
    launch_in_progress();
    reduced_space();
    restored_task();
    manual_minimize();
    wheel_menu();
    stale_menu();
    stale_panel();
    switch_hold();
    switch_focus();
    local_cancel();
    extended_code();
    stale_pins();
    reordered_menu();
    pending_reopen();
#endif
    dk_fonts_close(&d->fonts);
    free(d->entries);
    gui_font_data_free(data);
    unlink("settings.conf");
    return 0;
}
