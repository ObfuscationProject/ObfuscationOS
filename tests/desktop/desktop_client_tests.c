/* A settings change reaches the surfaces that are open, not only the panel. */
#define main desktop_main
#define gui_layer_redraw queue_redraw
#define gui_layer_open test_open_layer
#define gui_layer_close test_close_layer
#define gui_shell_output test_output
#define gui_shell_close_toplevel test_close_task
#define gui_shell_dismissed_press test_dismissed
#define gui_shell_watch test_watch
#define sc_start test_start
#include "../../apps/gui/desktop/main.c"
#undef main
#include <sys/wait.h>

#include <assert.h>

static struct desktop desktop;
static int redraws[SURFACES];
static int closes, calls;
static int reports, service;

gui_layer* test_open_layer(gui_shell* shell, const gui_layer_options* options, const gui_layer_handlers* h, void* user)
{
    return (gui_layer*)user;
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
    panel_click(d);
    leave(d);
    dk_fonts_close(&d->fonts);
    gui_font_data_free(data);
    unlink("settings.conf");
    return 0;
}
