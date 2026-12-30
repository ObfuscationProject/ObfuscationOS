/* Run the real worker against a watched pipe and a model window. */
#define main viewer_main
#define gui_window_watch watch_fd
#define gui_window_unwatch unwatch_fd
#define gui_window_quit quit_window
#define gui_window_redraw redraw_window
#define gui_window_open open_window
#define gui_window_set_timer set_timer
#define gui_window_close close_window
#define gui_window_run run_window
#include "../../apps/gui/viewer/main.c"
#undef main
#include <sys/stat.h>

#include <assert.h>
#include <limits.h>

static int closed, interval;

int watch_fd(gui_window* window, int fd, short events)
{
    return 0;
}

void unwatch_fd(gui_window* window, int fd)
{
}

void quit_window(gui_window* window, int status)
{
    closed++;
}

void redraw_window(gui_window* window)
{
}

void set_timer(gui_window* window, int ms)
{
    interval = ms;
}

gui_window* open_window(const char* name, const char* id, int w, int h, const gui_window_handlers* handlers, void* user)
{
    assert(!strcmp(id, "org.obfuscationos.viewer"));
    return user;
}

void close_window(gui_window* window)
{
}

static void finish(app* a)
{
    struct pollfd fd = {.fd = a->job.pipe[0], .events = POLLIN};
    assert(a->job.work.run && poll(&fd, 1, 5000) == 1);
    ready(a, fd.fd, fd.revents);
}

static void press(app* a, unsigned code, unsigned mods)
{
    gui_key k;
    gui_key_translate(code, mods, 1, &k);
    key(a, &k);
}

static void click(app* a, unsigned index)
{
    gui_widget* b = &a->view.ui.widgets[index];
    button(a, b->x + 4, b->y + 4, 0x110, 1);
    button(a, b->x + 4, b->y + 4, 0x110, 0);
}

int run_window(gui_window* window)
{
    app* a = (void*)window;
    a->chrome.window = NULL;
    viewer* v = &a->view;
    gui_canvas canvas;
    static uint32_t pixels[560 * 480];
    gui_canvas_init(&canvas, pixels, 560, 420, 560);
    draw(a, &canvas);
    assert(v->message && !v->picture.pixels);
    finish(a);
    draw(a, &canvas);
    assert(v->picture.width == 16 && v->picture.height == 12 && v->fit && v->zoom > VIEWER_ONE);
    assert(gui_focused(&v->ui) == &v->ui.widgets[FIT]);
    press(a, 15, GUI_MOD_SHIFT);
    assert(gui_focused(&v->ui) == &v->ui.widgets[NEXT]);
    press(a, 15, 0);
    key(a, &(gui_key){.pressed = 2, .sym = GUI_KEY_CHAR, .utf8 = "r"});
    press(a, 19, GUI_MOD_CTRL);
    assert(!v->turns);
    int fit_zoom = v->zoom;
    uint32_t digest = gui_canvas_digest(&canvas);
    press(a, 19, 0);
    draw(a, &canvas);
    assert(v->turns == 1 && gui_canvas_digest(&canvas) != digest);
    for (int i = 0; i < 3; i++)
    {
        press(a, 19, 0);
    }
    draw(a, &canvas);
    assert(gui_canvas_digest(&canvas) == digest);
    click(a, ACTUAL);
    assert(!v->fit && v->zoom == VIEWER_ONE);
    press(a, 33, 0);
    assert(v->fit);
    wheel(a, 320, (v->top + v->bottom) / 2, -1);
    assert(v->zoom > fit_zoom && abs(v->pan_x + 10) <= 1);
    button(a, 200, 240, 0x110, 1);
    motion(a, 220, 250);
    assert(v->pan_y == 10);
    cancel(a);
    motion(a, 20, 100);
    assert(!v->dragging && v->pan_y == 10);
    press(a, 108, 0);
    assert(v->pan_y == -22);
    wheel(a, INT_MIN, INT_MAX, INT_MIN);
    wheel(a, 0, 0, INT_MAX);
    draw(a, &canvas);
    gui_canvas_init(&canvas, pixels, 360, 240, 560);
    press(a, 33, 0);
    draw(a, &canvas);
    assert(v->zoom < fit_zoom && v->width == 360 && v->top > GUI_CONTENT_Y + 42);
    /* A new direction supersedes even a completed but undispatched scan. */
    click(a, PREVIOUS);
    click(a, NEXT);
    finish(a);
    assert(strstr(v->path, "a.txt") && v->picture.width == 16 && a->job.work.run);
    finish(a);
    assert(strstr(v->path, "c.data") && v->picture.width == 2 && v->picture.height == 1);
    press(a, 2, 0);
    for (int i = 1; i <= 8; i++)
    {
        v->picture.orientation = i;
        draw(a, &canvas);
        int reversed = i == 2 || i == 3 || i == 7 || i == 8;
        int x = (360 - (i >= 5 ? 1 : 2)) / 2, y = (v->top + v->bottom - (i >= 5 ? 2 : 1)) / 2;
        assert(pixels[y * 560 + x] == (reversed ? 0x0000ff00 : 0x00ff0000));
    }
    v->picture.orientation = 1;
    v->zoom = VIEWER_ONE / 2;
    draw(a, &canvas);
    assert(pixels[(v->top + v->bottom - 1) / 2 * 560 + 179] == 0x00808000);
    press(a, 109, 0);
    finish(a);
    assert(interval == 50 && v->picture.pixels[0] == 0xffff0000);
#ifdef OK_GUI_NATIVE
    assert(!setenv("OKGUI_SETTINGS", "viewer.conf", 1));
    assert(!gui_durable_write("viewer.conf", "access = 1\n", 11));
    focus(a, 1);
    assert(a->reduced && !interval && !a->timed);
    assert(!gui_durable_write("viewer.conf", "access = 0\n", 11));
    focus(a, 1);
    assert(!a->reduced && interval == 50 && a->timed);
    struct gui_recent recent;
    assert(gui_recent_list("viewer", &recent, NULL) > 0 && strstr(recent.path[0], "d.gif"));
#endif
    timer(a);
    assert(v->picture.pixels[0] == 0xffff0000);
    finish(a);
    assert(!interval && v->picture.pixels[0] == 0xff00ff00);
    press(a, 109, 0);
    finish(a);
    assert(!v->picture.pixels && v->message);
    press(a, 2, 0);
    assert(v->message); /* Still explain why there is no picture. */
    press(a, 109, 0);
    finish(a);
    assert(v->picture.width == 16);
    press(a, 104, 0);
    finish(a);
    assert(!v->picture.pixels && v->message);
    /* An animation goes on when there is nowhere to go. */
    strcpy(a->work.path, "alone/d.gif");
    start(a, 0, 0);
    finish(a);
    click(a, NEXT);
    press(a, 2, 0);
    assert(v->message); /* Still loading. */
    finish(a);
    assert(v->message && strstr(v->message, "Files") && interval == 50);
    timer(a);
    finish(a);
    assert(v->picture.pixels[0] == 0xff00ff00);
    /* A smaller window pulls a moved picture back into view. */
    press(a, 2, 0);
    assert(!v->message); /* 1:1 must uncover the picture after Next found no other pictures. */
    int middle = (v->top + v->bottom) / 2;
    button(a, 180, middle, 0x110, 1);
    motion(a, 5000, middle);
    button(a, 5000, middle, 0x110, 0);
    int far = v->pan_x;
    gui_canvas_init(&canvas, pixels, 320, 240, 560);
    draw(a, &canvas);
    assert(v->pan_x < far && !v->fit);
    /* The old name is no longer relevant. Replace the current animation twice,
     * including once while a frame is being decoded. */
    start(a, 0, 0);
    finish(a);
    assert(!unlink("pictures/e"));
    timer(a);
    assert(a->job.work.run);
    const char* picture = "P3 1 1 1 0 1 0";
    assert(!gui_durable_write(v->path, picture, strlen(picture)));
    ready(a, a->watch.fd, POLLIN);
    assert(a->reload);
    finish(a);
    finish(a);
    assert(v->picture.width == 1 && v->picture.height == 1 && !interval);
    picture = "P3 2 1 1 0 1 0 0 1 0";
    assert(!gui_durable_write(v->path, picture, strlen(picture)));
    ready(a, a->watch.fd, POLLIN);
    finish(a);
    assert(v->picture.width == 2 && v->picture.height == 1);
    press(a, 16, GUI_MOD_CTRL);
    assert(closed == 1);
    return 0;
}

int main(int argc, char** argv)
{
    assert(argc == 3);
#ifdef OK_GUI_NATIVE
    char cwd[512];
    assert(getcwd(cwd, sizeof(cwd)) && !setenv("XDG_RUNTIME_DIR", cwd, 1));
#endif
    char* bytes = NULL;
    size_t n;
    assert(!gui_read_regular(argv[2], IMAGE_FILE_LIMIT, &bytes, &n));
    assert(!mkdir("pictures", 0700));
    assert(!gui_durable_create("pictures/a.txt", bytes, n));
    free(bytes);
    assert(!gui_durable_create("pictures/b.png", "text", 4));
    const char pair[] = "P3 2 1 1 1 0 0 0 1 0";
    assert(!gui_durable_create("pictures/c.data", pair, sizeof(pair) - 1));
    const char movie[] = "GIF89a\1\0\1\0\200\0\0\377\0\0\0\377\0"
                         "!\371\4\4\5\0\0\0,\0\0\0\0\1\0\1\0\0\2\2D\1\0"
                         "!\371\4\4\5\0\0\0,\0\0\0\0\1\0\1\0\0\2\2L\1\0;";
    assert(!gui_durable_create("pictures/d.gif", movie, sizeof(movie) - 1));
    assert(!gui_durable_create("pictures/e", "GIF89a", 6));
    assert(!mkdir("alone", 0700) && !gui_durable_create("alone/d.gif", movie, sizeof(movie) - 1));
    char* args[] = {"wlviewer", "--font-dir", argv[1], "pictures/a.txt", NULL};
    assert(!viewer_main(4, args));
    puts("viewer: worker, controls, orientation, animation and navigation passed");
    return 0;
}
