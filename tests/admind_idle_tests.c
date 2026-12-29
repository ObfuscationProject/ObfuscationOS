/* Stop the actual listener at its first wait. No worker or account I/O. */
#define _GNU_SOURCE
#include "../apps/lib/child_events.h"
#include "../apps/seat/seat_transport.h"
#include "idle_clock.h"

#include <poll.h>
#include <unistd.h>

#include <stdlib.h>

static int quiet_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(count == 2 && fds[0].fd == 8 && fds[1].fd == 9);
    assert(fds[0].events == POLLIN && fds[1].events == POLLIN);
    idle_quiet(timeout);
    exit(0);
}

#define main service_main
#define geteuid() 0
#define getegid() 0
#define st_listen_at(path) 8
#define child_events_open() 9
#define poll quiet_poll
#include "../apps/admind/main.c"
#undef main

int main(void)
{
    return service_main(1, NULL, NULL);
}
