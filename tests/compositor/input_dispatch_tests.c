/* A device that never stops sending: a dispatch leaves the rest for the next
 * one. Losses are in input_marker_tests.c. */
#include <ok/uapi/input.h>

#include <sys/ioctl.h>
#include <unistd.h>

#include <assert.h>

struct comp_server
{
    unsigned calls, events;
};

static struct comp_server server;

static void comp_seat_input_lost(struct comp_server* s, unsigned device)
{
    (void)s, (void)device;
    assert(!"nothing is lost");
}

static void comp_seat_input(
    struct comp_server* s,
    unsigned device,
    uint32_t type,
    uint32_t code,
    int value,
    uint64_t ns
)
{
    (void)code, (void)value, (void)ns;
    assert(device == 2 && type == OK_INPUT_TYPE_KEY);
    ++s->events;
}

static ssize_t replenish(int fd, void* data, size_t bytes)
{
    assert(fd == 5 && ++server.calls <= 8);
    struct ok_input_event* events = data;
    for (size_t i = 0; i < bytes / sizeof(*events); ++i)
    {
        events[i] = (struct ok_input_event){.type = OK_INPUT_TYPE_KEY};
    }
    return (ssize_t)bytes;
}

static int get_info(int fd, unsigned long request, struct ok_input_device_info* out)
{
    assert(fd == 5 && request == OK_INPUT_IOC_GET_INFO);
    out->dropped = 4;
    return 0;
}

#define read replenish
#define ioctl get_info
#include "../../apps/compositor/input_dispatch.h"

int main(void)
{
    uint32_t dropped = 0;
    input_baseline(5, &dropped);
    assert(dropped == 4);
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.calls == 4 && server.events == 64);
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.calls == 8 && server.events == 128);
}
