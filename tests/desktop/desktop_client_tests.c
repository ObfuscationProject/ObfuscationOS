/* A settings change reaches the surfaces that are open, not only the panel. */
#define main desktop_main
#define gui_layer_redraw queue_redraw
#include "../../apps/gui/desktop/main.c"
#undef main
#include <sys/wait.h>

#include <assert.h>

static struct desktop desktop;
static int redraws[SURFACES];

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
    dk_fonts_close(&d->fonts);
    gui_font_data_free(data);
    unlink("settings.conf");
    return 0;
}
