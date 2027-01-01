/*
 * wlgreeter: the login screen, the first account and the lock screen
 * (docs/DESKTOP_SHELL.md), a client of okgui's shell layer. It runs as
 * the greeter user, draws one surface on the lock layer and asks sessiond
 * (OKSESS1). First start can also save preferences through setupd.
 *
 *   wlgreeter [--sessiond PATH] [--font-dir DIR]
 *
 * OK_GREETER_MODE=lock with OK_SESSION_ID=N and OK_GREETER_USER=NAME starts
 * as the lock screen of that session; otherwise sessiond's USERS decides
 * between the first account and login. WATCH events change the mode of a
 * running greeter.
 *
 * Markers. Keys are never reported, and a frame that shows a filled password
 * field has no digest, since that would tell the number of characters:
 *   OK_GREETER ready output=WxH
 *   OK_GREETER request=N result=sent|errno=E
 *   OK_GREETER reply=ok|error|created|closed
 *   OK_GREETER frame=F secret=empty|filled digest=0x...|- STATE    (gr_describe)
 *   OK_GREETER exit=N | fail=STEP errno=E
 */
#define _GNU_SOURCE
#define OK_GUI_STARTUP_REPORTS
#include "../../lib/startup.h"
#include "../installer/setup.h"
#include "../local_clock.h"
#include "greeter.h"
#include "shell.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct greeter
{
    gr_app app;
    struct gui_clock clock;
    struct setup first;
    int live;
    gui_shell* shell;
    gui_layer* layer;
    const char* sessiond;
    struct sc_call call, watch;
    uint64_t busy_since;
    int watch_wait; /* ticks until WATCH is tried again */
    char drawn[400];
    int drawn_filled;
    const char* drawn_form;
    int reported_form;
    int prefetched, prefetch_error;
};

static int signal_pipe[2] = {-1, -1};

static int fail(const char* step)
{
    gui_message("OK_GREETER fail=%s errno=%d\n", step, errno);
    return 1;
}

static void on_signal(int number)
{
    int saved = errno;
    char byte = (char)number;
    if (write(signal_pipe[1], &byte, 1) < 0)
    {
        /* The pipe is full: a stop is already on its way. */
    }
    errno = saved;
}

static void damage(struct greeter* g, gui_rect rect)
{
    if (rect.height > 0)
    {
        gui_layer_damage(g->layer, rect.x, rect.y, rect.width, rect.height);
    }
}

static void drop_call(struct greeter* g)
{
    if (g->call.fd >= 0)
    {
        gui_shell_unwatch(g->shell, g->call.fd);
    }
    sc_stop(&g->call);
}

static int wizard(const struct greeter* g)
{
    return g->first.first && g->first.page != ACCOUNT && g->app.mode != GR_POWER && g->app.mode != GR_LOCK;
}

static void setup_input(struct greeter* g)
{
    if (setup_poll(&g->first))
    {
        gui_names_configure(GUI_NAMES_PLAIN, g->first.prefs.language ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        setenv("OK_KEYBOARD", g->first.prefs.keyboard ? "gb" : "us", 1);
        g->app.system_locale = gui_names_locale();
        if (g->first.page == ACCOUNT)
        {
            gr_size(&g->app, g->first.prefs.large);
        }
        g->app.system_wallpaper = g->app.wallpaper = g->first.prefs.look;
        gui_layer_redraw(g->layer);
    }
}

/* Send what the core asks for. */
static void pump(struct greeter* g)
{
    if (wizard(g))
    {
        return;
    }
    if (g->first.first && !g->first.submitted && g->app.wanted == SC_ENROLL_LOGIN)
    {
        g->first.page = NETWORK;
        g->first.focus = NEXT;
        g->first.prefs.language = gui_names_locale() == GUI_LOCALE_ZH;
        g->first.total = 0;
        gui_layer_redraw(g->layer);
        return;
    }
    if (g->live && !g->app.busy && g->call.fd < 0 && (g->app.mode == GR_STARTING || g->app.mode == GR_LOCK))
    {
        strcpy(g->app.users[0], "live");
        g->app.user = 0;
        g->app.secret.bytes[0] = '1';
        g->app.secret.length = 1;
        g->app.busy = 1;
        g->app.wanted = g->app.mode == GR_LOCK ? SC_UNLOCK : SC_AUTHENTICATE;
    }
    gr_call next;
    while (gr_take(&g->app, &next))
    {
        int error;
        if (g->prefetched && next.request == SC_USERS)
        {
            error = g->prefetch_error;
        }
        else
        {
            drop_call(g);
            if (!g->live && (next.request == SC_AUTHENTICATE || next.request == SC_ENROLL_LOGIN)
                && (OK_STARTUP_TRACE || gui_reporting()))
            {
                startup_mark("greeter", next.request == SC_AUTHENTICATE ? "login-submit" : "enroll-submit", "-");
            }
            error = sc_start(
                &g->call,
                g->sessiond,
                next.request,
                next.user,
                next.id,
                next.secret ? next.secret->bytes : NULL,
                next.secret ? next.secret->length : 0
            );
        }
        g->prefetched = 0;
        if (!error && gui_shell_watch(g->shell, g->call.fd, POLLIN))
        {
            error = errno;
            sc_stop(&g->call);
        }
        g->busy_since = gui_now_ms();
        if (error)
        {
            gui_message("OK_GREETER request=%d result=errno=%d\n", (int)next.request, error);
        }
        else
        {
            STARTUP_WAIT("greeter", "sessiond");
            gui_report("OK_GREETER request=%d result=sent\n", (int)next.request);
        }
        gr_sent(&g->app, error);
        if (error)
        {
            break; /* the next tick tries again */
        }
    }
    if (g->app.layout_failed)
    {
        errno = ENOMEM;
        gui_shell_quit(g->shell, fail("layout"));
    }
}

static void start_watch(struct greeter* g)
{
    if (g->watch.fd >= 0 || g->watch_wait-- > 0)
    {
        return;
    }
    g->watch_wait = 3;
    if (!sc_start(&g->watch, g->sessiond, SC_WATCH, NULL, 0, NULL, 0) && gui_shell_watch(g->shell, g->watch.fd, POLLIN))
    {
        sc_stop(&g->watch);
    }
}

/* After the display grant, overlap the read-only snapshot with appearance,
 * layout and surface creation. WATCH still precedes USERS. The first pump
 * registers the fd or reports the error through the ordinary retry path. */
static void prefetch_users(struct greeter* g)
{
    start_watch(g);
    g->prefetched = 1;
    g->prefetch_error = sc_start(&g->call, g->sessiond, SC_USERS, NULL, 0, NULL, 0);
}

static void tick(void* user)
{
    struct greeter* g = user;
    if (wizard(g))
    {
        setup_input(g);
        if (wizard(g))
        {
            return;
        }
    }
    time_t now = time(NULL);
    struct tm local;
    if (!gui_local_time(&g->clock, now, &local))
    {
        local = (struct tm){0};
    }
    if (!g->prefetched)
    {
        start_watch(g);
    }
    struct tm old = g->app.now;
    int clock_changed = old.tm_min != local.tm_min || old.tm_hour != local.tm_hour || old.tm_mday != local.tm_mday
                        || old.tm_mon != local.tm_mon;
    gui_rect previous = clock_changed ? gr_clock_area(&g->app) : (gui_rect){0};
    int elapsed = g->app.elapsed;
    int changed = gr_tick(&g->app, &local, (int)((gui_now_ms() - g->busy_since) / 1000));
    pump(g);
    if (g->app.ui.dirty)
    {
        gui_layer_redraw(g->layer);
    }
    else if (changed)
    {
        if (clock_changed)
        {
            damage(g, previous);
            damage(g, gr_clock_area(&g->app));
        }
        if (elapsed != g->app.elapsed)
        {
            damage(g, gr_busy_area(&g->app));
        }
    }
}

static void ready(void* user, int fd, short revents)
{
    (void)revents;
    struct greeter* g = user;
    struct sc_reply reply;
    if (fd == signal_pipe[0])
    {
        /* The session it asked for ends it: the answer may wait beside the signal. */
        if (g->call.fd >= 0)
        {
            ready(user, g->call.fd, 0);
        }
        gui_shell_quit(g->shell, 0);
        return;
    }
    if (fd == g->watch.fd)
    {
        while (sc_read(&g->watch, &reply))
        {
            if (reply.kind == SC_CLOSED)
            {
                gui_shell_unwatch(g->shell, fd);
                break;
            }
            if (gr_event(&g->app, &reply))
            {
                drop_call(g);
            }
        }
    }
    else if (fd == g->call.fd)
    {
        while (g->call.fd >= 0 && sc_read(&g->call, &reply))
        {
            int last = sc_final(&g->call, &reply);
            if (last)
            {
                if (reply.kind == SC_ERROR || reply.kind == SC_CLOSED || reply.kind == SC_BAD || gui_reporting())
                {
                    gui_message(
                        "OK_GREETER reply=%s\n",
                        reply.kind == SC_ERROR                            ? "error"
                        : reply.kind == SC_CREATED                        ? "created"
                        : reply.kind == SC_CLOSED || reply.kind == SC_BAD ? "closed"
                                                                          : "ok"
                    );
                }
                STARTUP("greeter", "reply");
                gui_shell_unwatch(g->shell, fd);
                sc_stop(&g->call);
            }
            if (reply.kind != SC_OTHER || g->app.running == SC_USERS)
            {
                gr_reply(&g->app, &reply);
            }
            if (last)
            {
                break;
            }
        }
        if (g->call.fd >= 0 && g->call.request == SC_USERS)
        {
            return; /* Apply the snapshot only at END. */
        }
    }
    pump(g);
    /* The account list is read again every few seconds and is mostly the same. */
    if (g->app.ui.dirty)
    {
        gui_layer_redraw(g->layer);
    }
}

static void first_tick(struct greeter* g)
{
    tick(g);
    if (g->call.fd >= 0 && g->call.request == SC_USERS)
    {
        /* Both sockets are nonblocking. A partial snapshot keeps its watch
         * and the waiting screen. A queued mode change takes precedence. */
        if (g->watch.fd >= 0)
        {
            ready(g, g->watch.fd, 0);
        }
        if (g->call.fd >= 0 && g->call.request == SC_USERS)
        {
            ready(g, g->call.fd, 0);
        }
    }
}

#ifdef OK_GUI_NATIVE
static int text_state(void* user, gui_text_state* out)
{
    return !wizard(user) && gr_text_state(&((struct greeter*)user)->app, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct greeter* g = user;
    if (wizard(g))
    {
        return;
    }
    gr_text_edit(&g->app, edit);
    damage(g, gr_card_area(&g->app));
}
#endif

static void key(void* user, const gui_key* event)
{
    struct greeter* g = user;
    if (wizard(g))
    {
        setup_key(&g->first, event);
        setenv("OK_KEYBOARD", g->first.prefs.keyboard ? "gb" : "us", 1);
        setup_input(g);
        gui_layer_redraw(g->layer);
        return;
    }
    if (g->first.first && event->sym == GUI_KEY_F2 && event->pressed == 1 && !g->app.busy)
    {
        if (!gr_size(&g->app, !g->app.large))
        {
            g->first.prefs.large = g->app.large;
        }
        gui_layer_redraw(g->layer);
        return;
    }
    gui_widget* field = gui_focused(&g->app.ui);
    int editing = field && (field->kind == GUI_ENTRY || field->kind == GUI_SECRET) && event->sym != GUI_KEY_TAB
                  && event->sym != GUI_KEY_ENTER && event->sym != GUI_KEY_ESCAPE;
    gr_key(&g->app, event);
    pump(g);
    if (g->app.ui.dirty)
    {
        if (editing && field == gui_focused(&g->app.ui))
        {
            damage(g, gr_card_area(&g->app));
        }
        else
        {
            gui_layer_redraw(g->layer);
        }
    }
}

static void pointer_cancel(void* user)
{
    struct greeter* g = user;
    gui_ui_pointer_cancel(&g->app.ui);
    if (g->app.ui.dirty)
    {
        gui_layer_redraw(g->layer);
    }
}

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct greeter* g = user;
    if (wizard(g))
    {
        if (button == 0x110 && pressed == 1)
        {
            setup_click(&g->first, x, y);
            setenv("OK_KEYBOARD", g->first.prefs.keyboard ? "gb" : "us", 1);
            setup_input(g);
            gui_layer_redraw(g->layer);
        }
        return;
    }
    gr_pointer_button(&g->app, x, y, button, pressed);
    pump(g);
    if (g->app.ui.dirty)
    {
        gui_layer_redraw(g->layer);
    }
}

static void wheel(void* user, int x, int y, int steps)
{
    struct greeter* g = user;
    if (wizard(g))
    {
        return;
    }
    gr_wheel(&g->app, x, y, steps);
    if (g->app.ui.dirty)
    {
        gui_layer_redraw(g->layer);
    }
}

static void draw(void* user, gui_canvas* canvas)
{
    struct greeter* g = user;
    if (g->app.layout_failed
        || ((canvas->width != g->app.width || canvas->height != g->app.height)
            && gr_resize(&g->app, canvas->width, canvas->height)))
    {
        gui_shell_quit(g->shell, fail("resize"));
        return;
    }
    if (wizard(g))
    {
        int x = (canvas->width - WIDTH) / 2, y = (canvas->height - HEIGHT) / 2;
        gui_wallpaper_draw(canvas, g->first.prefs.look, g->app.data);
        gui_box_shadow(canvas, x, y, WIDTH, HEIGHT, 8, 5, OK_THEME_SHADOW);
        setup_draw(&g->first, canvas, x, y);
        snprintf(g->drawn, sizeof(g->drawn), "setup=%d", g->first.page);
        g->drawn_filled = g->app.secret.length || g->app.again.length;
    }
    else
    {
        gr_draw(&g->app, canvas);
        g->app.ui.dirty = 0;
        if (gui_reporting())
        {
            gr_describe(&g->app, g->drawn, sizeof(g->drawn));
        }
        g->drawn_filled = gr_filled(&g->app);
    }
    if (!g->reported_form && (OK_STARTUP_TRACE || gui_reporting()))
    {
        /* The current state can change before this picture is acknowledged. */
        const char* form = wizard(g)                  ? "setup"
                           : g->app.mode == GR_LOCK   ? "lock"
                           : g->app.mode == GR_LOGIN  ? "login"
                           : g->app.mode == GR_ENROLL ? "enroll"
                                                      : NULL;
        if (form && !g->drawn_form)
        {
            STARTUP_WAIT("greeter", "compositor");
        }
        g->drawn_form = form;
    }
}

static int secret(void* user)
{
    return ((struct greeter*)user)->drawn_filled;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct greeter* g = user;
    if (g->drawn_form && !g->reported_form)
    {
        g->reported_form = 1;
        startup_mark("greeter", "ready", g->drawn_form);
    }
    if (g->drawn_filled)
    {
        gui_report("OK_GREETER frame=%u secret=filled digest=- %s\n", frame, g->drawn);
    }
    else
    {
        gui_report("OK_GREETER frame=%u secret=empty digest=0x%08x %s\n", frame, digest, g->drawn);
    }
}

static void closed(void* user)
{
    struct greeter* g = user;
    gui_shell_quit(g->shell, 1);
}

static gui_locale login_language(unsigned uid, int last, gui_locale fallback)
{
    char path[64] = "/etc/okgui/login-last";
    if (!last)
    {
        snprintf(path, sizeof(path), "/etc/okgui/login-%u", uid);
    }
    char* word = NULL;
    size_t size;
    if (!gui_read_regular(path, 2, &word, &size) && size == 2)
    {
        if (!memcmp(word, "zh", 2))
        {
            fallback = GUI_LOCALE_ZH;
        }
        else if (!memcmp(word, "en", 2))
        {
            fallback = GUI_LOCALE_EN;
        }
    }
    free(word);
    return fallback;
}

int main(int argc, char** argv)
{
    STARTUP("greeter", "start");
    static struct greeter g;
    const char* font_dir = NULL;
    g.sessiond = SC_PATH;
    g.call.fd = g.watch.fd = -1;
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--sessiond") && index + 1 < argc)
        {
            g.sessiond = argv[++index];
        }
        else if (!strcmp(argv[index], "--font-dir") && index + 1 < argc)
        {
            font_dir = argv[++index];
        }
        else
        {
            fprintf(stderr, "usage: wlgreeter [--sessiond PATH] [--font-dir DIR]\n");
            return 2;
        }
    }
    /* Never look for settings under HOME, even when launched by hand. */
    if (setenv("OKGUI_SETTINGS", GUI_SETTINGS, 0))
    {
        return fail("settings");
    }
    if (pipe2(signal_pipe, O_CLOEXEC | O_NONBLOCK))
    {
        return fail("pipe");
    }
    struct sigaction action = {.sa_handler = on_signal};
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    signal(SIGPIPE, SIG_IGN);

    STARTUP("greeter", "fonts-start");
    gui_font_data* fonts = gui_font_data_load(font_dir);
    if (!fonts)
    {
        return fail("fonts");
    }
    STARTUP("greeter", "fonts");
    const gui_shell_handlers handlers = {.ready = ready, .timer = tick};
#ifdef OK_GUI_NATIVE
    STARTUP_WAIT("greeter", "sessiond");
#else
    STARTUP_WAIT("greeter", "compositor");
#endif
    g.shell = gui_shell_open(&handlers, &g);
    if (!g.shell)
    {
        int status = fail("connect");
        gui_font_data_free(fonts);
        return status;
    }
    STARTUP("greeter", "connected");
    int width, height;
    gui_shell_output(g.shell, &width, &height);
    const char* mode = getenv("OK_GREETER_MODE");
    int lock = mode && !strcmp(mode, "lock");
    struct stat marker;
    g.live = !lstat(SETUP_SESSION, &marker);
    int setup = !g.live && !lock && !lstat(SETUP_FIRST, &marker) && lstat("/etc/users.db", &marker) && errno == ENOENT;
    if (!g.live && !lock && !setup)
    {
        prefetch_users(&g);
    }
    char name[32] = "";
    gui_appearance_load(name, sizeof(name));
    int wallpaper = gui_wallpaper_find(name);
    if (width <= 0 || height <= 0 || gr_init(&g.app, fonts, width, height, wallpaper < 0 ? 0 : wallpaper))
    {
        return fail("init");
    }
    if (!g.live && !setup)
    {
        g.app.language = login_language;
    }
    const char* session = getenv("OK_SESSION_ID");
    gr_begin(
        &g.app,
        lock,
        session ? (unsigned)strtoul(session, NULL, 10) : 0,
        getenv("OK_GREETER_USER"),
        getenv("OK_GREETER_LOOK")
    );
    if (g.app.layout_failed)
    {
        return fail("layout");
    }
    if (setup)
    {
        char* checkpoint = NULL;
        size_t size = 0;
        gui_read_regular(SETUP_SETTINGS, 4096, &checkpoint, &size);
        setup_init(&g.first, 1, checkpoint);
        free(checkpoint);
        g.app.first_start = 1;
        g.first.network = !lstat("/bin/netd", &marker);
        if (!setup_fonts(&g.first, fonts) || gr_size(&g.app, g.first.prefs.large))
        {
            return fail("setup fonts");
        }
    }
    STARTUP("greeter", "config");
    const gui_layer_options options =
        {.layer = GUI_LAYER_LOCK, .anchor = GUI_ANCHOR_ALL, .keyboard = GUI_KEYBOARD_EXCLUSIVE, .paints_background = 1};
    const gui_layer_handlers layer = {
        .widgets = &g.app.ui,
        .draw = draw,
        .key = key,
#ifdef OK_GUI_NATIVE
        .text_state = text_state,
        .text_edit = text_edit,
#endif
        .pointer_button = pointer_button,
        .pointer_cancel = pointer_cancel,
        .wheel = wheel,
        .secret = secret,
        .presented = presented,
        .closed = closed
    };
    g.layer = gui_layer_open(g.shell, &options, &layer, &g);
    if (!g.layer || gui_shell_watch(g.shell, signal_pipe[0], POLLIN))
    {
        return fail("surface");
    }
    gui_report("OK_GREETER ready output=%dx%d\n", width, height);
    first_tick(&g);
    gui_shell_set_timer(g.shell, 1000);
    int status = gui_shell_run(g.shell);
    if (g.first.first)
    {
        setup_free(&g.first);
    }
    gr_free(&g.app);
    sc_stop(&g.call);
    sc_stop(&g.watch);
    gui_shell_close(g.shell);
    gui_font_data_free(fonts);
    if (status || gui_reporting())
    {
        gui_message("OK_GREETER exit=%d\n", status);
    }
    return status;
}
