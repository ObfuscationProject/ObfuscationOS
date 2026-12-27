/*
 * compositor: the ObfuscationOS Wayland compositor (static musl, Linux
 * personality). It holds the seat0 lease itself (backend_seat0.c).
 *
 *   compositor [--session-dir DIR] [--seatd PATH|none] [--control-uid U] [--idle-period SECONDS] [--trace]
 *              [COMMON OPTIONS]
 *   compositor [--runtime-dir DIR] [--socket NAME] [--exit-with-client] [COMMON OPTIONS] [-- CLIENT [ARGS...]]
 *   COMMON OPTIONS: --background 0xRRGGBB  --display NAME  --xkb-root DIR  --font-dir DIR
 *                   --repeat RATE,DELAY
 *
 * The first form, the default without arguments, is the graphical session's
 * display server (docs/plans/DESKTOP_CONTRACT.md): a PID1 notify service of
 * the unprivileged `display` user. It opens the control socket DIR/control
 * (default /run/wayland) for sessiond, asks seatd for the seat, writes one
 * byte to OK_SERVICE_READY_FD after the first presented frame and
 * opens the greeter's and the sessions' sockets when sessiond says so. It
 * starts no client. The hosted tests run it as their own user (--control-uid)
 * and may take the seat without a broker (--seatd none).
 *
 * The second form, chosen by any of its options or a client, is the gates':
 * it creates the Wayland socket DIR/NAME (default /run/wayland and
 * wayland-0), starts CLIENT with WAYLAND_DISPLAY and XDG_RUNTIME_DIR set, and
 * with --exit-with-client stops when that client disconnects, returning the
 * client's exit status. The seat lease is taken at once and ends with it.
 *
 * The keymap comes from the xkeyboard-config tree of --xkb-root (default
 * /usr/share/X11/xkb); clients repeat keys at RATE per second after DELAY ms
 * (default 25,400).
 *
 * Input and content traces require /etc/gui-reports in the guest. The
 * first form writes the ones marked * only with --trace, and never a key that
 * was typed into the greeter:
 *   OK_COMPOSITOR seat lease=pass generation=G display=NAME node=PATH mode=WxH pitch=P refresh_mhz=R inputs=N
 *   OK_COMPOSITOR keymap=xkb_v1 size=N digest=0x... keys=K root=DIR layout=L
 *   OK_COMPOSITOR input index=I device=NAME node=PATH capabilities=0xC
 *   OK_COMPOSITOR axis device=NAME code=0|1 minimum=A maximum=B | axis device=NAME code=C state=unknown errno=E
 *   OK_COMPOSITOR ready socket=PATH output=NAME mode=WxH devices=N
 *   OK_COMPOSITOR ready control=PATH output=NAME mode=WxH devices=N
 *   OK_COMPOSITOR seatd=opened id=N | seatd=unreachable path=P errno=E | seatd=disconnected reason=R
 *   OK_COMPOSITOR seat=enabled grant=G generation=N | seat=refused grant=G errno=E | seat=released reason=R
 *   OK_COMPOSITOR control=connected pid=P | control=refused-peer uid=U | control=disconnected reason=R
 *   OK_COMPOSITOR session=created|ready|ending|destroyed kind=greeter|user|local id=N
 *   OK_COMPOSITOR client=accepted session=K id=N pid=P | client=refused session=K id=N uid=U expected=E
 *   OK_COMPOSITOR shown=greeter|user|local|none id=N
 *   OK_COMPOSITOR locked id=N | lock=answered id=N after=frame|suspend frame=F | unlocked id=N
 *   OK_COMPOSITOR layer=mapped surface=S layer=L x=X y=Y width=W height=H zone=Z keyboard=K | layer=unmapped surface=S
 *   OK_COMPOSITOR usable=X,Y,WxH session=N
 *   OK_COMPOSITOR toplevel=minimized|restored|maximized|unmaximized surface=S
 *   OK_COMPOSITOR shell=refused code=C what="..."
 *   OK_COMPOSITOR client=spawned pid=P
 *   OK_COMPOSITOR toplevel=mapped surface=S title=T app_id=A x=X y=Y width=W height=H decoration=server|client
 * * OK_COMPOSITOR popup=mapped surface=S parent=P x=X y=Y width=W height=H abs_x=X abs_y=Y | popup=unmapped
 * * OK_COMPOSITOR subsurface=mapped surface=S parent=P x=X y=Y width=W height=H | subsurface=unmapped
 * * OK_COMPOSITOR decoration=server_side|client_side surface=S
 * * OK_COMPOSITOR cursor=default|surface|hidden surface=S size=WxH hotspot=X,Y digest=0x...
 * * OK_COMPOSITOR grab=move|resize surface=S x=X y=Y; toplevel=moved surface=S x=X y=Y
 * * OK_COMPOSITOR toplevel=resize-requested surface=S width=W height=H; toplevel=sized surface=S width=W height=H
 * * OK_COMPOSITOR focus=keyboard surface=S | focus=pointer surface=S x=X y=Y
 * * OK_COMPOSITOR input=key code=C state=0|1 focus=S sym=0x... mods=0x... | input=button code=C state=0|1 focus=S x=X
 * y=Y OK_COMPOSITOR selection=set|offered pid=P types=N | selection=receive pid=P
 * result=sent|dead-offer|type-not-offered OK_COMPOSITOR selection=refused pid=P reason=serial|withheld |
 * selection=cleared reason=R | selection=withheld|available OK_COMPOSITOR drag=refused pid=P
 * * OK_COMPOSITOR content surface=S frame=N rect=X,Y,WxH digest=0x...
 * * OK_COMPOSITOR frame=N sequence=Q damage=X,Y,WxH rects=K damage_digest=0x... frame_digest=0x... pointer=X,Y
 *   OK_COMPOSITOR sigchld=signalfd pid=P status=S
 *   OK_COMPOSITOR revoked=pass
 *   OK_COMPOSITOR release=pass|revoked presents=N
 *   OK_COMPOSITOR exit=E client_exit=C frames=N
 *   OK_COMPOSITOR fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "../../lib/gui/reports.h"
#include "../seat/seat_protocol.h"
#include "compositor.h"
#include "text_input.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int comp_tracing;
int comp_reports;

void comp_log(const char* format, ...)
{
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length < 0)
    {
        return;
    }
    if ((size_t)length >= sizeof(line))
    {
        length = (int)sizeof(line) - 1;
    }
    /* One write per line: the console interleaves whole writes only. */
    ssize_t written = 0;
    while (written < length)
    {
        ssize_t count = write(1, line + written, (size_t)(length - written));
        if (count <= 0)
        {
            return;
        }
        written += count;
    }
}

uint32_t comp_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u);
}

void comp_schedule_repaint(struct comp_server* server)
{
    server->repaint_needed = 1;
}

static int fail(const char* step, int error)
{
    comp_log("OK_COMPOSITOR fail=%s errno=%d\n", step, error);
    return 1;
}

void comp_revoked(struct comp_server* server)
{
    comp_log("OK_COMPOSITOR revoked=pass\n");
    if (server->seatd_path)
    {
        comp_seat_client_failed(server, EACCES); /* the sessions stay, the rescue console has the screen */
        return;
    }
    server->revoked = 1;
    server->quit = 1;
}

struct options
{
    /* The `-- CLIENT` form */
    int local;
    const char* runtime_dir;
    const char* socket_name;
    int exit_with_client;
    char** client_argv;
    /* The session form */
    int session;
    const char* session_dir;
    const char* seatd_path;
    uint32_t control_uid;
    uint32_t idle_period;
    int trace;
    /* Common */
    int background_set;
    uint32_t background;
    const char* display;
    const char* xkb_root;
    const char* font_dir;
    int repeat_rate, repeat_delay;
};

/* A canonical decimal up to `limit`. */
static int number(const char* text, uint32_t limit, uint32_t* value)
{
    uint64_t parsed;
    if (sp_unsigned(text, strlen(text), limit, &parsed) != 0)
    {
        return -1;
    }
    *value = (uint32_t)parsed;
    return 0;
}

static int parse(int argc, char** argv, struct options* options)
{
    *options = (struct options){
        .runtime_dir = "/run/wayland",
        .socket_name = "wayland-0",
        .session_dir = "/run/wayland",
        .seatd_path = SP_PATH,
        .idle_period = 60,
        .xkb_root = "/usr/share/X11/xkb",
        .font_dir = "/usr/share/fonts/okgui",
        .repeat_rate = 25,
        .repeat_delay = 400
    };
    for (int index = 1; index < argc; ++index)
    {
        const char *argument = argv[index], *value = index + 1 < argc ? argv[index + 1] : NULL;
        if (!strcmp(argument, "--") && value)
        {
            options->local = 1;
            options->client_argv = argv + index + 1;
            break;
        }
        int taken = 1; /* the option used the next argument */
        if (!strcmp(argument, "--exit-with-client"))
        {
            options->local = options->exit_with_client = 1;
            taken = 0;
        }
        else if (!strcmp(argument, "--trace"))
        {
            options->trace = 1;
            taken = 0;
        }
        else if (!value)
        {
            return -1;
        }
        else if (!strcmp(argument, "--runtime-dir"))
        {
            options->local = 1;
            options->runtime_dir = value;
        }
        else if (!strcmp(argument, "--socket"))
        {
            options->local = 1;
            options->socket_name = value;
        }
        else if (!strcmp(argument, "--session-dir"))
        {
            options->session = 1;
            options->session_dir = value;
        }
        else if (!strcmp(argument, "--seatd"))
        {
            options->session = 1;
            options->seatd_path = strcmp(value, "none") ? value : NULL;
        }
        else if (!strcmp(argument, "--control-uid") && !number(value, UINT32_MAX - 1u, &options->control_uid))
        {
            options->session = 1;
        }
        else if (!strcmp(argument, "--idle-period") && !number(value, 86400, &options->idle_period))
        {
            options->session = 1;
        }
        else if (!strcmp(argument, "--background"))
        {
            options->background_set = 1;
            options->background = (uint32_t)strtoul(value, NULL, 0) & 0x00ffffffu;
        }
        else if (!strcmp(argument, "--display"))
        {
            options->display = value;
        }
        else if (!strcmp(argument, "--xkb-root"))
        {
            options->xkb_root = value;
        }
        else if (!strcmp(argument, "--font-dir"))
        {
            options->font_dir = value;
        }
        else if (
            strcmp(argument, "--repeat") || sscanf(value, "%d,%d", &options->repeat_rate, &options->repeat_delay) != 2
            || options->repeat_rate < 0 || options->repeat_delay < 0
        )
        {
            return -1;
        }
        index += taken;
    }
    if (!options->background_set)
    {
        options->background = options->local ? 0x00203040u : OK_THEME_INK;
    }
    return options->local && options->session ? -1 : 0;
}

/* PID1's readiness descriptor: -1 without one, -2 when it is not valid. */
static int ready_descriptor(void)
{
    const char* value = getenv("OK_SERVICE_READY_FD");
    uint32_t descriptor;
    if (!value)
    {
        return -1;
    }
    if (number(value, 31, &descriptor) != 0 || descriptor < 3)
    {
        return -2;
    }
    unsetenv("OK_SERVICE_READY_FD");
    return (int)descriptor;
}

static int notify_ready(int descriptor)
{
    if (descriptor < 0)
    {
        return 0;
    }
    ssize_t count;
    do
    {
        count = write(descriptor, "R", 1);
    } while (count < 0 && errno == EINTR);
    close(descriptor);
    return count == 1 ? 0 : -1;
}

static int start_local(struct comp_server* server, const struct options* options)
{
    if (wl_display_add_socket(server->display, options->socket_name) != 0)
    {
        return fail("add-socket", errno);
    }
    comp_log(
        "OK_COMPOSITOR ready socket=%s/%s output=%s mode=%ux%u devices=%u\n",
        options->runtime_dir,
        options->socket_name,
        server->output_name,
        server->width,
        server->height,
        server->device_count
    );
    if (options->client_argv && comp_launch_client(server, options->client_argv) != 0)
    {
        return fail("client-fork", errno);
    }
    return 0;
}

int main(int argc, char** argv)
{
    struct options options;
    if (parse(argc, argv, &options) != 0)
    {
        fprintf(
            stderr,
            "usage: compositor [--session-dir DIR] [--seatd PATH|none] [--control-uid U] "
            "[--idle-period SECONDS] [--trace] [COMMON]\n"
            "       compositor [--runtime-dir DIR] [--socket NAME] [--exit-with-client] [COMMON] "
            "[-- CLIENT [ARGS...]]\n"
            "COMMON: [--background 0xRRGGBB] [--display NAME] [--xkb-root DIR] [--font-dir DIR] "
            "[--repeat RATE,DELAY]\n"
        );
        return 2;
    }
    if (options.exit_with_client && !options.client_argv)
    {
        return fail("exit-with-client-needs-client", EINVAL);
    }
    const int ready = options.local ? -1 : ready_descriptor();
    if (ready == -2)
    {
        return fail("ready-descriptor", EINVAL);
    }
    if (ready >= 0)
    {
        fcntl(ready, F_SETFD, FD_CLOEXEC);
    }
    signal(SIGPIPE, SIG_IGN);
    static struct comp_server server;
    comp_reports = gui_reports_enabled();
    if (!comp_reports && options.local && geteuid() == 0)
    {
        /* The compositor fixture's root-owned boot archive has no Linux stat. */
        struct stat marker;
        if (lstat("/etc/gui-reports", &marker) < 0 && errno == EOPNOTSUPP)
        {
            int fd = open("/etc/gui-reports", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (fd >= 0)
            {
                comp_reports = 1;
                close(fd);
            }
        }
    }
    comp_tracing = comp_reports && (options.local || options.trace);
    server.ready_fd = ready;
    server.background = options.background;
    server.exit_with_client = options.exit_with_client;
    server.requested_display = options.display;
    server.xkb_root = options.xkb_root;
    server.font_dir = options.font_dir;
    server.seat.repeat_rate = options.repeat_rate;
    server.seat.repeat_delay = options.repeat_delay;
    server.session_dir = options.session_dir;
    server.seatd_path = options.local ? NULL : options.seatd_path;
    server.control_uid = options.control_uid;
    server.idle_period_ms = options.local ? 0 : options.idle_period * 1000u;
    pixman_region32_init(&server.damage);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.presenting);
    if (options.local)
    {
        if (mkdir(options.runtime_dir, 0700) != 0 && errno != EEXIST)
        {
            return fail("runtime-dir", errno);
        }
        if (setenv("XDG_RUNTIME_DIR", options.runtime_dir, 1) != 0
            || setenv("WAYLAND_DISPLAY", options.socket_name, 1) != 0)
        {
            return fail("environment", errno);
        }
    }
    server.display = wl_display_create();
    if (!server.display)
    {
        return fail("display-create", errno);
    }
    server.loop = wl_display_get_event_loop(server.display);
    /* The keymap first (nothing is opened when it cannot be built), then the
     * devices before any global: wl_output and wl_seat describe them. */
    if (comp_seat_keymap_init(&server) != 0)
    {
        return 1;
    }
    if (backend_open(&server) != 0)
    {
        return 1;
    }
    server.frame = pixman_image_create_bits(
        PIXMAN_x8r8g8b8,
        (int)server.width,
        (int)server.height,
        server.frame_pixels,
        (int)server.pitch
    );
    server.scene_pixels = calloc((size_t)server.width * server.height, 4);
    server.scene = server.scene_pixels ? pixman_image_create_bits(
                                             PIXMAN_x8r8g8b8,
                                             (int)server.width,
                                             (int)server.height,
                                             server.scene_pixels,
                                             (int)server.width * 4
                                         )
                                       : NULL;
    if (!server.frame || !server.scene)
    {
        return fail("frame-image", ENOMEM);
    }
    if (comp_cursor_init(&server) != 0)
    {
        return fail("cursor-image", ENOMEM);
    }
    if (wl_display_init_shm(server.display) != 0)
    {
        return fail("shm-init", errno);
    }
    if (comp_surface_init(&server) || comp_subcompositor_init(&server) || comp_xdg_init(&server)
        || comp_shell_init(&server) || comp_seat_init(&server) || comp_data_device_init(&server)
        || comp_text_input_init(&server) || comp_input_method_init(&server) || comp_output_init(&server))
    {
        return fail("globals", ENOMEM);
    }
    if (comp_launch_init(&server, options.local) != 0 || comp_session_init(&server) != 0)
    {
        return fail("event-sources", errno);
    }
    if (options.local)
    {
        server.local = comp_session_create(&server, COMP_SESSION_LOCAL, 0, geteuid(), NULL);
        if (!server.local)
        {
            return fail("session", errno);
        }
    }
    else if (comp_control_init(&server) != 0)
    {
        return fail("control-socket", errno);
    }
    /* The seat; the first frame is the background, before any client maps. */
    if (comp_seat_client_init(&server) != 0)
    {
        return 1;
    }
    if (options.local)
    {
        if (start_local(&server, &options) != 0)
        {
            return 1;
        }
    }
    int announced = options.local;
    while (!server.quit)
    {
        if (!announced && server.lease_held && server.lease_generation && server.lease_presented)
        {
            if (notify_ready(ready) != 0)
            {
                return fail("ready-notify", errno);
            }
            server.ready_fd = -1;
            announced = 1;
            comp_log(
                "OK_COMPOSITOR ready control=%s/control output=%s mode=%ux%u devices=%u\n",
                server.session_dir,
                server.output_name,
                server.width,
                server.height,
                server.device_count
            );
        }
        int timeout = -1;
        /* Let clients handle input while the synchronous present runs. */
        wl_display_flush_clients(server.display);
        if (server.lease_held && server.repaint_needed && !server.present_pending && !server.retry_waiting)
        {
            timeout = comp_repaint(&server);
            if (server.present_pending)
            {
                wl_event_source_timer_update(server.present_watchdog, 1000);
            }
        }
        if (server.quit)
        {
            break;
        }
        if (wl_event_loop_dispatch(server.loop, timeout) < 0 && errno != EINTR)
        {
            fail("dispatch", errno);
            break;
        }
    }
    int client_exit = comp_launch_finish(&server);
    comp_control_fini(&server);
    wl_display_destroy_clients(server.display);
    comp_session_fini(&server);
    comp_seat_client_fini(&server);
    wl_event_source_remove(server.present_watchdog);
    wl_event_source_remove(server.reap_timeout);
    wl_event_source_remove(server.signal_source);
    pixman_image_unref(server.frame);
    pixman_image_unref(server.scene);
    free(server.scene_pixels);
    if (server.default_cursor)
    {
        pixman_image_unref(server.default_cursor);
    }
    pixman_region32_fini(&server.damage);
    comp_title_fini();
    comp_seat_keymap_fini(&server);
    backend_close(&server);
    wl_display_destroy(server.display);
    int exit_code = server.revoked ? 3 : server.present_failed ? 1 : client_exit > 0 ? client_exit : 0;
    comp_log("OK_COMPOSITOR exit=%d client_exit=%d frames=%u\n", exit_code, client_exit, server.frame_serial);
    return exit_code;
}
