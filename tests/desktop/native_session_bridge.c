/* Run an unmodified Wayland program through the real bridge. */
#define _GNU_SOURCE
#include "bridge.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static struct bridge bridge;
static struct bridge_peer* peer;
static pid_t client;

int __wrap_wl_os_socket_peercred(int fd, uid_t* uid, gid_t* gid, pid_t* pid)
{
    *uid = getuid();
    *gid = getgid();
    *pid = client;
    return 0;
}

void wayland_start(int fd, const char* xkb, const char* path)
{
    assert(!bridge_init(&bridge, xkb));
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    client = fork();
    assert(client >= 0);
    if (!client)
    {
        char number[24];
        snprintf(number, sizeof(number), "%d", pair[1]);
        assert(!fcntl(pair[1], F_SETFD, 0) && !setenv("WAYLAND_SOCKET", number, 1));
        execl(path, path, "--size", "16x16", (char*)NULL);
        _exit(1);
    }
    close(pair[1]);
    peer = bridge_add(&bridge, pair[0], fd);
    assert(peer);
}

void wayland_event(const struct ok_window_event* event)
{
    bridge_event(peer, event);
    wl_display_flush_clients(bridge.globals.display);
}

void wayland_dispatch(void)
{
    bridge_dispatch(&bridge, 25);
    assert(!wl_list_empty(&bridge.peers));
}

void wayland_finish(void)
{
    for (int i = 0; i < 200 && !wl_list_empty(&bridge.peers); ++i)
    {
        bridge_dispatch(&bridge, 25);
    }
    assert(!bridge.windows && wl_list_empty(&bridge.peers));
    int status;
    assert(waitpid(client, &status, 0) == client && WIFEXITED(status) && !WEXITSTATUS(status));
    bridge_finish(&bridge);
}
