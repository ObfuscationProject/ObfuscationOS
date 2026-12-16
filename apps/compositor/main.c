/*
 * compositor: the ObfuscationOS Wayland compositor (static musl, Linux
 * personality). It holds the seat0 lease itself (backend_seat0.c).
 *
 *   compositor [--runtime-dir DIR] [--socket NAME] [--background 0xRRGGBB] [--display NAME]
 *              [--exit-with-client] [-- CLIENT [ARGS...]]
 *
 * It creates the Wayland socket DIR/NAME (default /tmp/wayland-runtime and
 * wayland-0), starts CLIENT with WAYLAND_DISPLAY and XDG_RUNTIME_DIR set, and
 * with --exit-with-client stops when that client disconnects, returning the
 * client's exit status. The seat lease ends with it.
 *
 * Markers (scripts/test_compositor.py and tests/compositor read them):
 *   OK_COMPOSITOR seat lease=pass generation=G display=NAME node=PATH mode=WxH pitch=P refresh_mhz=R inputs=N
 *   OK_COMPOSITOR input index=I device=NAME node=PATH capabilities=0xC
 *   OK_COMPOSITOR ready socket=PATH output=NAME mode=WxH devices=N
 *   OK_COMPOSITOR client=spawned pid=P
 *   OK_COMPOSITOR toplevel=mapped surface=S title=T app_id=A x=X y=Y width=W height=H
 *   OK_COMPOSITOR focus=keyboard surface=S | focus=pointer surface=S x=X y=Y
 *   OK_COMPOSITOR input=key code=C state=0|1 focus=S | input=button code=C state=0|1 focus=S x=X y=Y
 *   OK_COMPOSITOR frame=N sequence=Q rect=X,Y,WxH rect_digest=0x... frame_digest=0x...
 *   OK_COMPOSITOR revoked=pass
 *   OK_COMPOSITOR release=pass|revoked presents=N
 *   OK_COMPOSITOR exit=E client_exit=C frames=N
 *   OK_COMPOSITOR fail=STEP errno=E
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

/* wl_output, version 3: one output, the seat's display mode. */

static void output_release(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_output_interface output_implementation = {
    .release = output_release,
};

static void bind_output(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct comp_server *server = data;
    struct wl_resource *resource = wl_resource_create(client, &wl_output_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &output_implementation, server, NULL);
    wl_output_send_geometry(resource, 0, 0, 0, 0, WL_OUTPUT_SUBPIXEL_UNKNOWN, "ObfuscationOS", server->output_name,
                            WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, (int32_t)server->width,
                        (int32_t)server->height, (int32_t)server->refresh_mhz);
    if (version >= WL_OUTPUT_SCALE_SINCE_VERSION)
        wl_output_send_scale(resource, 1);
    if (version >= WL_OUTPUT_DONE_SINCE_VERSION)
        wl_output_send_done(resource);
}

void comp_revoked(struct comp_server *server)
{
    comp_log("OK_COMPOSITOR revoked=pass\n");
    server->revoked = 1;
    server->quit = 1;
}

/* Session */

static void client_destroyed(struct wl_listener *listener, void *data)
{
    (void)data;
    struct comp_server *server = wl_container_of(listener, server, client_destroy);
    comp_log("OK_COMPOSITOR client=disconnected pid=%d\n", (int)server->client_pid);
    server->client = NULL;
    if (server->exit_with_client)
        server->quit = 1;
}

static void client_created(struct wl_listener *listener, void *data)
{
    struct comp_server *server = wl_container_of(listener, server, client_destroy);
    struct wl_client *client = data;
    pid_t pid = 0;
    wl_client_get_credentials(client, &pid, NULL, NULL);
    if (server->client || pid != server->client_pid)
        return;
    server->client = client;
    wl_list_remove(&listener->link);
    server->client_destroy.notify = client_destroyed;
    wl_client_add_destroy_listener(client, &server->client_destroy);
    comp_log("OK_COMPOSITOR client=connected pid=%d\n", (int)pid);
}

static pid_t spawn_client(char **argv)
{
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGPIPE, SIG_DFL);
        execv(argv[0], argv);
        comp_log("OK_COMPOSITOR fail=client-exec errno=%d\n", errno);
        _exit(127);
    }
    return pid;
}

struct options {
    const char *runtime_dir;
    const char *socket_name;
    uint32_t background;
    const char *display;
    int exit_with_client;
    char **client_argv;
};

static int parse(int argc, char **argv, struct options *options)
{
    options->runtime_dir = "/tmp/wayland-runtime";
    options->socket_name = "wayland-0";
    options->background = 0x00203040u;
    options->exit_with_client = 0;
    options->display = NULL;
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
        } else if (!strcmp(argument, "--exit-with-client")) {
            options->exit_with_client = 1;
        } else {
            fprintf(stderr, "usage: compositor [--runtime-dir DIR] [--socket NAME] [--background 0xRRGGBB] "
                            "[--display NAME] [--exit-with-client] [-- CLIENT [ARGS...]]\n");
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
    /* The seat before any global: wl_output and wl_seat describe it. */
    if (backend_open(&server) != 0)
        return 1;
    server.frame = pixman_image_create_bits(PIXMAN_x8r8g8b8, (int)server.width, (int)server.height,
                                            server.frame_pixels, (int)server.pitch);
    if (!server.frame)
        return fail("frame-image", ENOMEM);
    if (wl_display_init_shm(server.display) != 0)
        return fail("shm-init", errno);
    if (comp_surface_init(&server) || comp_xdg_init(&server) || comp_seat_init(&server) ||
        !wl_global_create(server.display, &wl_output_interface, 3, &server, bind_output))
        return fail("globals", ENOMEM);
    if (wl_display_add_socket(server.display, options.socket_name) != 0)
        return fail("add-socket", errno);
    comp_log("OK_COMPOSITOR ready socket=%s/%s output=%s mode=%ux%u devices=%u\n", options.runtime_dir,
             options.socket_name, server.output_name, server.width, server.height, server.device_count);
    if (options.client_argv) {
        server.client_destroy.notify = client_created;
        wl_display_add_client_created_listener(server.display, &server.client_destroy);
        server.client_pid = spawn_client(options.client_argv);
        if (server.client_pid < 0)
            return fail("client-fork", errno);
        comp_log("OK_COMPOSITOR client=spawned pid=%d\n", (int)server.client_pid);
    }
    /* The first frame: the background, before any client maps. */
    comp_schedule_repaint(&server);
    while (!server.quit) {
        if (server.repaint_needed && !server.present_pending)
            comp_repaint(&server);
        wl_display_flush_clients(server.display);
        if (server.quit)
            break;
        if (wl_event_loop_dispatch(server.loop, -1) < 0 && errno != EINTR) {
            fail("dispatch", errno);
            break;
        }
    }
    int client_exit = -1;
    if (server.client_pid > 0) {
        if (server.client)
            wl_client_destroy(server.client);
        int status = 0;
        pid_t reaped;
        do {
            reaped = waitpid(server.client_pid, &status, 0);
        } while (reaped < 0 && errno == EINTR);
        client_exit = reaped == server.client_pid && WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    }
    wl_display_destroy_clients(server.display);
    pixman_image_unref(server.frame);
    backend_close(&server);
    wl_display_destroy(server.display);
    int exit_code = server.revoked ? 3 : client_exit > 0 ? client_exit : 0;
    comp_log("OK_COMPOSITOR exit=%d client_exit=%d frames=%u\n", exit_code, client_exit, server.frame_serial);
    return exit_code;
}
