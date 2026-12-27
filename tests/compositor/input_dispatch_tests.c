#include <ok/uapi/input.h>

#include <sys/ioctl.h>
#include <unistd.h>

#include <assert.h>

struct comp_server
{
    unsigned calls, events, resets;
};

static struct comp_server server;

static void comp_input_lost(struct comp_server* s, unsigned device, uint32_t driver, uint32_t seat)
{
    assert(s == &server && device == 2);
    assert(driver == (s->resets ? 9u : 0u) && seat == (s->resets < 2 ? 4u : 5u));
    ++s->resets;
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
    (void)code;
    (void)value;
    (void)ns;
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
    if (server.calls == 2)
    {
        events[3] = (struct ok_input_event){.type = OK_INPUT_TYPE_SYN, .code = 3, .value = 9};
    }
    return (ssize_t)bytes;
}

static int get_info(int fd, unsigned request, struct ok_input_device_info* out)
{
    assert(fd == 5 && request == OK_INPUT_IOC_GET_INFO);
    out->dropped = server.calls >= 3 ? 5 : 4;
    out->queued = server.calls == 3 ? 22 : 0;
    return 0;
}

#define read replenish
#define ioctl get_info
#include "../../apps/compositor/input_dispatch.h"

int main(void)
{
    struct input_losses lost = {0};
    dispatch_input(&server, 2, 5, &lost);
    assert(server.calls == 4 && server.events == 28 && server.resets == 3);
    dispatch_input(&server, 2, 5, &lost);
    assert(server.calls == 8 && server.events == 86 && server.resets == 3);
}
