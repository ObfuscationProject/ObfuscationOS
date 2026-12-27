/* Drive one poll turn with client requests ahead of compositor replies. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdlib.h>
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main

static int launches, exchanges, cancelled;

void ok_password_clear(void* memory, size_t size)
{
    memset(memory, 0, size);
}

ssize_t st_send(int fd, const void* data, size_t size)
{
    if (fd == 101 && memmem(data, size, "code=shutdown", 13))
    {
        ++cancelled;
    }
    return (ssize_t)size;
}

int nc_exchange(const char* request, size_t size, struct nc_buffer* reply)
{
    (void)request;
    (void)size;
    (void)reply;
    ++exchanges;
    return 0;
}

pid_t pr_spawn(const struct pr_launch* launch, int fd, int* exec_fd)
{
    (void)exec_fd;
    (void)launch;
    (void)fd;
    ++launches;
    return 451;
}

int pr_runtime_remove(uint32_t uid)
{
    (void)uid;
    abort();
}

int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step)
{
    (void)uid;
    (void)gid;
    (void)step;
    return 0;
}

void pr_kill_begin(struct pr_kill* state, int32_t sid, uint64_t start)
{
    (void)state;
    (void)sid;
    (void)start;
    abort();
}

int main(void)
{
    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
    control.fd = 100;
    clients[0] = (struct client){.fd = 101, .state = WAIT_START};
    clients[1].fd = 102;
    login.phase = LAUNCH_REQUESTED;
    login.id = ss_reserve(&table);
    strcpy(login.name, "alice");
    assert(!control_send(CP_START, login.id, 0));
    request_power(&clients[1], NC_POWEROFF);
    power_step();
    assert(!exchanges);
    compositor_line(&(struct cp_message){.kind = CP_OK, .display = "wayland-1"});
    assert(!launches && !login.id && !ss_find_graphical(&table));
    assert(cancelled == 1 && clients[0].fd == -1);
    assert(control.count == 1 && control.queue[0].request == CP_END && control.queue[0].id == 1);
    compositor_line(&(struct cp_message){.kind = CP_OK});
    power_step();
    power_step();
    assert(exchanges == 1);
    return 0;
}
