/* Deliver local replies before the first draw, including a split snapshot. */
#define main greeter_main
#define sc_start model_start
#define gui_shell_watch model_watch
#define gui_shell_unwatch model_unwatch
#define gui_shell_quit model_quit
#define gui_layer_redraw model_redraw
#define gui_layer_damage model_damage
#include "../../apps/gui/greeter/main.c"
#undef main

#include <sys/socket.h>

#include <assert.h>

static int requests, fail_users, watch_writer, users_writer;

int model_start(
    struct sc_call* call,
    const char* path,
    enum sc_request request,
    const char* value,
    unsigned id,
    const void* secret,
    size_t length
)
{
    if (request == SC_AUTHENTICATE)
    {
        assert(requests == 2 && secret && length);
        close(users_writer);
    }
    else
    {
        assert(request == (requests == 0 ? SC_WATCH : SC_USERS));
        assert(!secret && !length);
    }
    ++requests;
    assert(call->fd == -1);
    if (request == SC_USERS && fail_users)
    {
        return ECONNREFUSED;
    }
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    *call = (struct sc_call){.fd = pair[0], .request = request};
    if (request == SC_WATCH)
    {
        watch_writer = pair[1];
    }
    else
    {
        users_writer = pair[1];
    }
    return 0;
}

int model_watch(gui_shell* shell, int fd, short events)
{
    assert(events == POLLIN && fd >= 0);
    return 0;
}

void model_unwatch(gui_shell* shell, int fd)
{
}

void model_quit(gui_shell* shell, int status)
{
    assert(0);
}

void model_redraw(gui_layer* layer)
{
}

void model_damage(gui_layer* layer, int x, int y, int width, int height)
{
}

static void send_reply(int fd, const char* reply)
{
    assert(write(fd, reply, strlen(reply)) == (ssize_t)strlen(reply));
}

static gui_locale language(unsigned uid, int last, gui_locale fallback)
{
    return last || uid == 1000 ? GUI_LOCALE_ZH : fallback;
}

static void check(gui_font_data* fonts, const char* snapshot, int lock, enum gr_mode expected)
{
    static struct greeter g;
    memset(&g, 0, sizeof(g));
    g.sessiond = SC_PATH;
    g.call.fd = g.watch.fd = -1;
    fail_users = !snapshot;
    requests = 0;
    prefetch_users(&g);
    assert(requests == 2);
    send_reply(watch_writer, lock ? "OKSESS1 OK\nEVENT locked id=7\n" : "OKSESS1 OK\n");
    if (snapshot)
    {
        send_reply(users_writer, snapshot);
    }
    assert(!gr_init(&g.app, fonts, 1024, 768, 0));
    if (expected == GR_LOGIN)
    {
        g.app.language = language;
    }
    gr_begin(&g.app, 0, 0, NULL, NULL);
    first_tick(&g);
    assert(requests == 2);
    assert(g.app.mode == expected);
    assert(fail_users || g.app.watched);
    static uint32_t pixels[1024 * 768];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 1024, 768, 1024);
    if (expected == GR_STARTING)
    {
        draw(&g, &canvas);
        presented(&g, 1, 0);
        assert(!g.reported_form);
    }
    if (expected == GR_STARTING && snapshot)
    {
        assert(g.call.fd >= 0 && g.app.loading && !g.app.user_count);
        send_reply(users_writer, "END\n");
        ready(&g, g.call.fd, POLLIN);
        assert(g.app.mode == GR_LOGIN);
    }
    if (fail_users)
    {
        assert(g.app.retry_users && g.app.message == GR_NO_SERVICE);
        fail_users = 0;
        tick(&g);
        assert(requests == 3 && g.call.fd >= 0);
        send_reply(users_writer, "END\n");
        ready(&g, g.call.fd, POLLIN);
        assert(g.app.mode == GR_ENROLL);
    }
    assert(g.call.fd == -1);
    draw(&g, &canvas);
    assert(!g.reported_form);
    presented(&g, 2, 0);
    presented(&g, 3, 0);
    if (expected == GR_LOGIN)
    {
        assert(gui_names_locale() == GUI_LOCALE_ZH);
        if (g.app.user_count == 2)
        {
            gui_focus(&g.app.ui, g.app.user_list);
            g.app.secret.length = 1;
            gr_key(&g.app, &(gui_key){.sym = GUI_KEY_UP, .pressed = 1});
            assert(!g.app.secret.length && gui_names_locale() == GUI_LOCALE_EN);
            gr_key(&g.app, &(gui_key){.sym = GUI_KEY_DOWN, .pressed = 1});
            assert(gui_names_locale() == GUI_LOCALE_ZH);
            gui_focus(&g.app.ui, g.app.secret_field);
        }
        g.app.secret.bytes[0] = 'x';
        g.app.secret.length = 1;
        gr_key(&g.app, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 1});
        pump(&g);
        assert(g.app.busy && requests == 3 && !g.app.secret.length);
        gr_draw(&g.app, &canvas);
        static uint32_t reference[1024 * 768];
        gui_canvas full;
        gui_canvas_init(&full, reference, 1024, 768, 1024);
        canvas.bounds = gr_busy_area(&g.app);
        assert(canvas.bounds.height < g.app.card_height / 2);
        gui_canvas_unclip(&canvas);
        for (int elapsed = 1; elapsed <= 3; ++elapsed)
        {
            assert(gr_tick(&g.app, &g.app.now, elapsed));
            gr_draw(&g.app, &canvas);
            gr_draw(&g.app, &full);
            assert(!memcmp(pixels, reference, sizeof(pixels)));
        }
    }
    sc_stop(&g.call);
    sc_stop(&g.watch);
    close(watch_writer);
    close(users_writer);
    gr_free(&g.app);
}

int main(int argc, char** argv)
{
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    gui_font_data* fonts = gui_font_data_load(argv[1]);
    assert(fonts);
    check(fonts, "END\n", 0, GR_ENROLL);
    check(fonts, "USER uid=0 name=root\nUSER uid=1000 name=bob\nEND\n", 0, GR_LOGIN);
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    check(fonts, "USER uid=0 name=root\nEND\n", 0, GR_LOGIN);
    check(fonts, "USER uid=0 name=root\n", 0, GR_STARTING);
    check(fonts, "END\n", 1, GR_LOCK);
    check(fonts, NULL, 0, GR_STARTING);
    gui_font_data_free(fonts);
    return 0;
}
