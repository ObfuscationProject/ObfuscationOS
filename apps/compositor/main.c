/*
 * compositor: the ObfuscationOS Wayland compositor (static musl, Linux
 * personality). It holds the seat0 lease itself (backend_seat0.c).
 *
 *   compositor [--runtime-dir DIR] [--socket NAME] [--background 0xRRGGBB] [--display NAME]
 *              [--xkb-root DIR] [--repeat RATE,DELAY] [--exit-with-client] [-- CLIENT [ARGS...]]
 *
 * It creates the Wayland socket DIR/NAME (default /run/wayland and
 * wayland-0), starts CLIENT with WAYLAND_DISPLAY and XDG_RUNTIME_DIR set, and
 * with --exit-with-client stops when that client disconnects, returning the
 * client's exit status. The seat lease ends with it. The keymap comes from
 * the xkeyboard-config tree DIR (default /usr/share/X11/xkb); clients repeat
 * keys at RATE per second after DELAY ms (default 25,400). libwayland's event
 * loop reaps the client through a signalfd SIGCHLD source and runs the
 * present watchdog on a timerfd.
 *
 * Markers (scripts/test_compositor.py and tests/compositor read them):
 *   OK_COMPOSITOR seat lease=pass generation=G display=NAME node=PATH mode=WxH pitch=P refresh_mhz=R inputs=N
 *   OK_COMPOSITOR keymap=xkb_v1 size=N digest=0x... keys=K root=DIR layout=L
 *   OK_COMPOSITOR input index=I device=NAME node=PATH capabilities=0xC
 *   OK_COMPOSITOR axis device=NAME code=0|1 minimum=A maximum=B | axis device=NAME code=C state=unknown errno=E
 *   OK_COMPOSITOR ready socket=PATH output=NAME mode=WxH devices=N
 *   OK_COMPOSITOR client=spawned pid=P
 *   OK_COMPOSITOR toplevel=mapped surface=S title=T app_id=A x=X y=Y width=W height=H decoration=server|client
 *   OK_COMPOSITOR popup=mapped surface=S parent=P x=X y=Y width=W height=H abs_x=X abs_y=Y | popup=unmapped
 *   OK_COMPOSITOR subsurface=mapped surface=S parent=P x=X y=Y width=W height=H | subsurface=unmapped
 *   OK_COMPOSITOR decoration=server_side|client_side surface=S
 *   OK_COMPOSITOR cursor=default|surface|hidden surface=S size=WxH hotspot=X,Y digest=0x...
 *   OK_COMPOSITOR grab=move|resize surface=S x=X y=Y; toplevel=moved surface=S x=X y=Y
 *   OK_COMPOSITOR toplevel=resize-requested surface=S width=W height=H; toplevel=sized surface=S width=W height=H
 *   OK_COMPOSITOR focus=keyboard surface=S | focus=pointer surface=S x=X y=Y
 *   OK_COMPOSITOR input=key code=C state=0|1 focus=S sym=0x... mods=0x... | input=button code=C state=0|1 focus=S x=X y=Y
 *   OK_COMPOSITOR content surface=S frame=N rect=X,Y,WxH digest=0x...
 *   OK_COMPOSITOR frame=N sequence=Q damage=X,Y,WxH rects=K damage_digest=0x... frame_digest=0x... pointer=X,Y
 *   OK_COMPOSITOR sigchld=signalfd pid=P status=S
 *   OK_COMPOSITOR revoked=pass
 *   OK_COMPOSITOR release=pass|revoked presents=N
 *   OK_COMPOSITOR exit=E client_exit=C frames=N
 *   OK_COMPOSITOR fail=STEP errno=E
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "compositor.h"

void comp_log(const char *format, ...)
{
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length < 0)
        return;
    if ((size_t)length >= sizeof(line))
        length = (int)sizeof(line) - 1;
    /* One write per line: the console interleaves whole writes only. */
    ssize_t written = 0;
    while (written < length) {
        ssize_t count = write(1, line + written, (size_t)(length - written));
        if (count <= 0)
            return;
        written += count;
    }
}

uint32_t comp_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u);
}

void comp_schedule_repaint(struct comp_server *server)
{
    server->repaint_needed = 1;
}

static int fail(const char *step, int error)
{
    comp_log("OK_COMPOSITOR fail=%s errno=%d\n", step, error);
    return 1;
}

void comp_revoked(struct comp_server *server)
{
    comp_log("OK_COMPOSITOR revoked=pass\n");
    server->revoked = 1;
    server->quit = 1;
}

struct options {
    const char *runtime_dir;
    const char *socket_name;
    uint32_t background;
    const char *display;
    const char *xkb_root;
    int repeat_rate, repeat_delay;
    int exit_with_client;
    char **client_argv;
};

static int parse(int argc, char **argv, struct options *options)
{
    options->runtime_dir = "/run/wayland";
    options->socket_name = "wayland-0";
    options->background = 0x00203040u;
    options->exit_with_client = 0;
    options->display = NULL;
    options->xkb_root = "/usr/share/X11/xkb";
    options->repeat_rate = 25;
    options->repeat_delay = 400;
    options->client_argv = NULL;
    for (int index = 1; index < argc; ++index) {
        const char *argument = argv[index];
        if (!strcmp(argument, "--") && index + 1 < argc) {
            options->client_argv = argv + index + 1;
            return 0;
        }
        if (!strcmp(argument, "--runtime-dir") && index + 1 < argc) {
            options->runtime_dir = argv[++index];
        } else if (!strcmp(argument, "--socket") && index + 1 < argc) {
            options->socket_name = argv[++index];
        } else if (!strcmp(argument, "--background") && index + 1 < argc) {
            options->background = (uint32_t)strtoul(argv[++index], NULL, 0) & 0x00ffffffu;
        } else if (!strcmp(argument, "--display") && index + 1 < argc) {
            options->display = argv[++index];
        } else if (!strcmp(argument, "--xkb-root") && index + 1 < argc) {
            options->xkb_root = argv[++index];
        } else if (!strcmp(argument, "--repeat") && index + 1 < argc &&
                   sscanf(argv[index + 1], "%d,%d", &options->repeat_rate, &options->repeat_delay) == 2 &&
                   options->repeat_rate >= 0 && options->repeat_delay >= 0) {
            ++index;
        } else if (!strcmp(argument, "--exit-with-client")) {
            options->exit_with_client = 1;
        } else {
            fprintf(stderr, "usage: compositor [--runtime-dir DIR] [--socket NAME] [--background 0xRRGGBB] "
                            "[--display NAME] [--xkb-root DIR] [--repeat RATE,DELAY] [--exit-with-client] "
                            "[-- CLIENT [ARGS...]]\n");
            return -1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    struct options options;
    if (parse(argc, argv, &options) != 0)
        return 2;
    if (options.exit_with_client && !options.client_argv)
        return fail("exit-with-client-needs-client", EINVAL);
    signal(SIGPIPE, SIG_IGN);
    static struct comp_server server;
    server.background = options.background;
    server.exit_with_client = options.exit_with_client;
    server.requested_display = options.display;
    server.xkb_root = options.xkb_root;
    server.seat.repeat_rate = options.repeat_rate;
    server.seat.repeat_delay = options.repeat_delay;
    pixman_region32_init(&server.damage);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.stack);
    wl_list_init(&server.presenting);
    if (mkdir(options.runtime_dir, 0700) != 0 && errno != EEXIST)
        return fail("runtime-dir", errno);
    if (setenv("XDG_RUNTIME_DIR", options.runtime_dir, 1) != 0 ||
        setenv("WAYLAND_DISPLAY", options.socket_name, 1) != 0)
        return fail("environment", errno);
    server.display = wl_display_create();
    if (!server.display)
        return fail("display-create", errno);
    server.loop = wl_display_get_event_loop(server.display);
    /* The keymap first (no lease is taken when it cannot be built), then the
     * seat before any global: wl_output and wl_seat describe it. */
    if (comp_seat_keymap_init(&server) != 0)
        return 1;
    if (backend_open(&server) != 0)
        return 1;
    server.frame = pixman_image_create_bits(PIXMAN_x8r8g8b8, (int)server.width, (int)server.height,
                                            server.frame_pixels, (int)server.pitch);
    server.scene_pixels = calloc((size_t)server.width * server.height, 4);
    server.scene = server.scene_pixels ? pixman_image_create_bits(PIXMAN_x8r8g8b8, (int)server.width,
                                                                  (int)server.height, server.scene_pixels,
                                                                  (int)server.width * 4)
                                       : NULL;
    if (!server.frame || !server.scene)
        return fail("frame-image", ENOMEM);
    if (comp_cursor_init(&server) != 0)
        return 1;
    if (wl_display_init_shm(server.display) != 0)
        return fail("shm-init", errno);
    if (comp_surface_init(&server) || comp_subcompositor_init(&server) || comp_xdg_init(&server) ||
        comp_seat_init(&server) || comp_output_init(&server))
        return fail("globals", ENOMEM);
    if (comp_launch_init(&server) != 0)
        return fail("child-sources", errno);
    if (wl_display_add_socket(server.display, options.socket_name) != 0)
        return fail("add-socket", errno);
    comp_log("OK_COMPOSITOR ready socket=%s/%s output=%s mode=%ux%u devices=%u\n", options.runtime_dir,
             options.socket_name, server.output_name, server.width, server.height, server.device_count);
    if (options.client_argv) {
        if (comp_launch_client(&server, options.client_argv) != 0)
            return fail("client-fork", errno);
    }
    /* The first frame: the background, before any client maps. */
    comp_damage_rect(&server, 0, 0, (int)server.width, (int)server.height);
    while (!server.quit) {
        if (server.repaint_needed && !server.present_pending) {
            comp_repaint(&server);
            if (server.present_pending)
                wl_event_source_timer_update(server.present_watchdog, 1000);
        }
        wl_display_flush_clients(server.display);
        if (server.quit)
            break;
        if (wl_event_loop_dispatch(server.loop, -1) < 0 && errno != EINTR) {
            fail("dispatch", errno);
            break;
        }
    }
    int client_exit = comp_launch_finish(&server);
    wl_display_destroy_clients(server.display);
    wl_event_source_remove(server.present_watchdog);
    wl_event_source_remove(server.reap_timeout);
    wl_event_source_remove(server.sigchld_source);
    pixman_image_unref(server.frame);
    pixman_image_unref(server.scene);
    free(server.scene_pixels);
    if (server.default_cursor)
        pixman_image_unref(server.default_cursor);
    pixman_region32_fini(&server.damage);
    comp_seat_keymap_fini(&server);
    backend_close(&server);
    wl_display_destroy(server.display);
    int exit_code = server.revoked ? 3 : client_exit > 0 ? client_exit : 0;
    comp_log("OK_COMPOSITOR exit=%d client_exit=%d frames=%u\n", exit_code, client_exit, server.frame_serial);
    return exit_code;
}
