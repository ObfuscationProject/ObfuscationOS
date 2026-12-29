/* Socket activation and standalone startup use the same admission path. */
#define _GNU_SOURCE
#include "bridge.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct session
{
    struct bridge bridge;
    uint32_t desktop;
    int reserve;
};

uint32_t bridge_number(const char* value)
{
    uint32_t number = 0;
    if (!value)
    {
        return 0;
    }
    for (; *value; ++value)
    {
        unsigned digit = (unsigned)(*value - '0');
        if (digit > 9 || number > (UINT32_MAX - digit) / 10)
        {
            return 0;
        }
        number = number * 10 + digit;
    }
    return number;
}

static int program(uint32_t desktop)
{
    struct ok_window_connect request = {
        .size = sizeof(request),
        .version = OK_WINDOW_UAPI_VERSION,
        .role = OK_WINDOW_ROLE_PROGRAM,
        .desktop = desktop
    };
    int fd = open("/dev/windows", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd >= 0 && ioctl(fd, OK_WINDOW_IOC_CONNECT, &request))
    {
        close(fd);
        return -1;
    }
    return fd;
}

static int accept_peer(int fd, uint32_t mask, void* data)
{
    struct session* session = data;
    int socket = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (socket < 0)
    {
        if (errno == EMFILE || errno == ENFILE)
        {
            close(session->reserve);
            socket = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
            if (socket >= 0)
            {
                close(socket);
            }
            session->reserve = open("/", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
        }
        return 0;
    }
    if (wl_list_length(&session->bridge.peers) >= 20 || session->bridge.globals.quit)
    {
        close(socket);
        return 0;
    }
    int native = program(session->desktop);
    if (native < 0)
    {
        close(socket);
        return 0;
    }
    struct bridge_peer* peer = bridge_add(&session->bridge, socket, native);
    if (peer)
    {
        peer->events = wl_event_loop_add_fd(peer->server.loop, native, WL_EVENT_READABLE, bridge_read, peer);
        if (!peer->events)
        {
            bridge_fail(peer);
        }
    }
    return 0;
}

static int output(struct bridge* bridge, int fd)
{
    struct ok_window_output info = {.size = sizeof(info)};
    int result;
    do
    {
        result = ioctl(fd, OK_WINDOW_IOC_GET_OUTPUT, &info);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
    {
        return -1;
    }
    comp_output_resize(&bridge->globals, info.width, info.height);
    return 0;
}

int bridge_monitor(int fd, uint32_t mask, void* data)
{
    struct bridge* bridge = data;
    if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR))
    {
        bridge->globals.quit = 1;
        return 0;
    }
    struct ok_window_event event;
    ssize_t n = read(fd, &event, sizeof(event));
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
    {
        return 0;
    }
    if (n != sizeof(event) || event.size != sizeof(event) || event.type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        bridge->globals.quit = 1;
    }
    else if (event.type == OK_WINDOW_EVENT_OUTPUT_CHANGED && output(bridge, fd))
    {
        bridge->globals.quit = 1;
    }
    return 0;
}

static int terminate(int number, void* data)
{
    struct session* session = data;
    session->bridge.globals.quit = 1;
    return 0;
}

static int listener(struct sockaddr_un* address)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }
    if (bind(fd, (struct sockaddr*)address, sizeof(*address)))
    {
        close(fd);
        return -1;
    }
    if (listen(fd, 16))
    {
        unlink(address->sun_path);
        close(fd);
        return -1;
    }
    return fd;
}

int bridge_run(struct bridge* bridge, unsigned idle_ms)
{
    int delay = -1, empty = 0;
    uint32_t since = 0;
    while (!bridge->globals.quit)
    {
        if (idle_ms && wl_list_empty(&bridge->peers))
        {
            uint32_t now = comp_now_ms();
            if (!empty)
            {
                since = now;
                empty = 1;
            }
            if (now - since >= idle_ms)
            {
                return 0;
            }
            delay = (int)(idle_ms - (now - since));
        }
        else
        {
            empty = 0;
        }
        delay = bridge_dispatch(bridge, delay);
        if (delay < -1)
        {
            return 1;
        }
    }
    return 0;
}

int bridge_main(int argc, char** argv)
{
    struct session session = {.desktop = bridge_number(getenv("OK_DESKTOP")), .reserve = -1};
    const char* dir = getenv("XDG_RUNTIME_DIR");
    uint32_t inherited = argc == 3 && !strcmp(argv[1], "--listen-fd") ? bridge_number(argv[2]) : 0;
    if (!session.desktop || !dir || *dir != '/' || !geteuid() || getuid() != geteuid()
        || (argc != 1 && (inherited < 3 || inherited > INT_MAX)))
    {
        return 2;
    }
    if (inherited)
    {
        int flags = fcntl((int)inherited, F_GETFL);
        if (flags < 0 || fcntl((int)inherited, F_SETFL, flags | O_NONBLOCK))
        {
            return 2;
        }
    }
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    int length = snprintf(address.sun_path, sizeof(address.sun_path), "%s/wayland-%u", dir, session.desktop);
    if (length < 0 || (size_t)length >= sizeof(address.sun_path))
    {
        return 2;
    }
    char path[sizeof(address.sun_path) + 6];
    snprintf(path, sizeof(path), "%s.lock", address.sun_path);
    umask(0077);
    signal(SIGPIPE, SIG_IGN);
    unsetenv("WAYLAND_DEBUG");
    int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB))
    {
        return 1;
    }
    /* Sessiond owns the activation socket even between bridge processes. */
    struct stat node;
    if (!inherited && !lstat(address.sun_path, &node))
    {
        if (!S_ISSOCK(node.st_mode) || node.st_uid != geteuid())
        {
            close(lock);
            return 2;
        }
        unlink(address.sun_path);
    }
    int monitor = program(session.desktop);
    if (monitor < 0 || bridge_init(&session.bridge, "/var/pkg/store/wayland-bridge/cur/files/share/X11/xkb"))
    {
        return 1;
    }
    if (output(&session.bridge, monitor))
    {
        bridge_finish(&session.bridge);
        close(monitor);
        return 1;
    }
    int fd = inherited ? (int)inherited : listener(&address);
    struct comp_server* server = &session.bridge.globals;
    struct wl_event_source* end =
        wl_event_loop_add_fd(server->loop, monitor, WL_EVENT_READABLE, bridge_monitor, &session.bridge);
    struct wl_event_source* stop = wl_event_loop_add_signal(server->loop, SIGTERM, terminate, &session);
    struct wl_event_source* listen_source =
        fd < 0 ? NULL : wl_event_loop_add_fd(server->loop, fd, WL_EVENT_READABLE, accept_peer, &session);
    session.reserve = open("/", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    int result = 1;
    if (end && stop && listen_source && session.reserve >= 0)
    {
        result = bridge_run(&session.bridge, inherited ? 10000 : 0);
    }
    if (listen_source)
    {
        wl_event_source_remove(listen_source);
    }
    if (end)
    {
        wl_event_source_remove(end);
    }
    if (stop)
    {
        wl_event_source_remove(stop);
    }
    if (fd >= 0)
    {
        close(fd);
        if (!inherited)
        {
            unlink(address.sun_path);
        }
    }
    bridge_finish(&session.bridge);
    close(monitor);
    close(session.reserve);
    close(lock);
    return result;
}

#ifndef OK_HOSTED_GUI_TEST
int main(int argc, char** argv)
{
    return bridge_main(argc, argv);
}
#endif
