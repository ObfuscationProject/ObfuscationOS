/* Exercise the desktop callbacks with a model clock, launcher and layers. */
#define _GNU_SOURCE
#define main desktop_main
#define gui_shell_set_timer test_timer
#define gui_layer_redraw queue_redraw
#define gui_layer_open test_open_layer
#define gui_layer_close test_close_layer
#define gui_shell_output test_output
#define gui_shell_close_toplevel test_close_task
#define gui_shell_dismissed_press test_dismissed
#define gui_shell_watch test_watch
#define sc_start test_start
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

static int model_read(const char* path, size_t limit, char** data, size_t* length)
{
    ++reads;
    return gui_read_file(path, limit, data, length);
}

static void model_damage(gui_layer* layer, int x, int y, int width, int height)
{
    assert(width > 0 && height == OK_THEME_PANEL_HEIGHT);
    draw_panel();
}

#define gui_layer_damage model_damage
#define gui_read_file model_read
#define gui_now_ms model_now
#define time model_time
#ifndef OK_GUI_NATIVE
#define pg_start model_start
#define pg_reap model_reap
#endif
#include "../../apps/gui/desktop/main.c"
#undef main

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
#ifndef OK_GUI_NATIVE
static int status_next, entry_next = -1, logged, launched;

pg_child* model_start(pg_table* table, int entry, char** argv, const char* dir)
{
    static pg_child child;
    assert(!entry && !strcmp(argv[0], "/bin/wledit") && !strcmp(argv[1], "notes.txt") && !argv[2]);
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

int test_watch(gui_shell* shell, int fd, short events)
{
    return 0;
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

static void idle(struct desktop* d)
{
    memset(d->surfaces, 0, sizeof(d->surfaces));
    memset(redraws, 0, sizeof(redraws));
    d->net_path = "state";
    net_file("address 192.0.2.1\n");
    tick(d);
    assert(reads == 1 && d->panel.net == DK_NET_UP);
    d->panel.width = 1024;
    d->surfaces[SURFACE_PANEL].desktop = d;
    d->surfaces[SURFACE_PANEL].kind = SURFACE_PANEL;
    d->surfaces[SURFACE_PANEL].layer = (gui_layer*)((char*)d + SURFACE_PANEL);
    d->surfaces[SURFACE_BACKGROUND].layer = (gui_layer*)d;
    d->surfaces[SURFACE_BACKGROUND].shown = 1;
    unsigned wakes = 0;
    while (ms < 600000)
    {
        assert(interval > 0 && interval <= 5000);
        ms += interval;
        tick(d);
        assert(++wakes <= 120);
    }
    assert(wakes == 120 && clock_frames == 10 && reads == 1);
    assert(!redraws[SURFACE_PANEL] && !redraws[SURFACE_BACKGROUND]);
    /* An open Settings window is watched closely, and only then. */
    toplevel(d, 90, 0, 0, "org.obfuscationos.settings", "Settings");
    assert(interval == 1);
    tick(d);
    assert(interval == 1000);
    toplevel_removed(d, 90);
    ms += 1000;
    tick(d);
    assert(interval == 5000);
    memset(redraws, 0, sizeof(redraws));
    printf("idle seconds=600 wakes=%u clock=%d network_reads=%d background=0\n", wakes, clock_frames, reads - 1);
    net_file("address 192.0.2.2\n");
    ms += 5000;
    tick(d);
    assert(reads == 2 && !strcmp(d->net.address, "192.0.2.2") && !redraws[SURFACE_PANEL]);
    net_file("interface eth0\n");
    wall_offset += 48; /* a second to the next minute */
    ms += 5000;
    tick(d);
    assert(d->panel.net == DK_NET_WAIT && redraws[SURFACE_PANEL] == 1 && interval == 1000);
    ms += 1000;
    tick(d);
    assert(clock_frames == 11 && reads == 3 && interval == 4000);
    notify(d, "Network", "test");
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
    write_settings("locale = en\n");
    gui_names_load(NULL, NULL);
    struct desktop* d = &desktop;
    d->entry_count = 1;
    strcpy(d->entries[0].id, "private");
    assert(!strcmp(program_id(d, 0), "-"));
    d->entry_count = 0;
    gui_font_data* data = gui_font_data_load(argv[1]);
    assert(data && !dk_fonts_open(&d->fonts, data) && !dk_confirm_open(&d->confirm, &d->fonts, DK_RESTART, 1));
    read_settings(d);
    for (int kind = 0; kind < SURFACES; ++kind)
    {
        d->surfaces[kind].layer = (gui_layer*)((char*)d + kind);
        redraws[kind] = 0;
    }
    read_settings(d);
    assert(!redraws[SURFACE_PANEL] && !redraws[SURFACE_MENU]);
    write_settings("locale = zh\n# longer\n");
    read_settings(d);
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
    idle(d);
    faults(d);
    panel_click(d);
    leave(d);
    dk_fonts_close(&d->fonts);
    gui_font_data_free(data);
    unlink("settings.conf");
    return 0;
}
