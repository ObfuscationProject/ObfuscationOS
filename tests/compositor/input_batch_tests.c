/* An already queued burst and a device that never goes idle. */
#include <unistd.h>

#include <assert.h>
#include <stdint.h>

#define OK_INPUT_TYPE_SYN 0

struct comp_server
{
    uint32_t last_input_ms;
};

struct ok_input_event
{
    uint64_t timestamp_ns;
    uint16_t type, code;
    int32_t value;
};

static unsigned reads, clocks, sent, delivered, limit;

static uint32_t comp_now_ms(void)
{
    return ++clocks;
}

static ssize_t packed(int fd, void* data, size_t bytes)
{
    assert(fd == 3);
    ++reads;
    struct ok_input_event* events = data;
    unsigned count = 0;
    while (count < bytes / sizeof(*events) && sent < limit)
    {
        events[count++] = (struct ok_input_event){sent, sent % 2 == 0, sent / 2, 1};
        ++sent;
    }
    return (ssize_t)(count * sizeof(*events));
}

static void comp_seat_input(
    struct comp_server* server,
    unsigned device,
    uint32_t type,
    uint32_t code,
    int32_t value,
    uint64_t time
)
{
    assert(device == 2 && server->last_input_ms && time == delivered);
    assert(type == (delivered % 2 == 0) && code == delivered / 2 && value == 1);
    ++delivered;
}

struct input_losses
{
    uint32_t seat;
};

static ssize_t read_input_batch(
    struct comp_server* server,
    unsigned device,
    int fd,
    struct input_losses* dropped,
    struct ok_input_event* events,
    size_t size
)
{
    assert(server && device == 2 && !dropped->seat);
    ssize_t bytes = packed(fd, events, size);
    return bytes ? bytes / (ssize_t)sizeof(*events) : -1;
}

#include "apps/compositor/input_batch.h"

int main(void)
{
    struct comp_server server = {0};
    struct input_losses dropped = {0};
    limit = 200;
    dispatch_input(&server, 2, 3, &dropped);
    assert(delivered == 200 && reads == 5 && clocks == 4);
    limit += 1024;
    dispatch_input(&server, 2, 3, &dropped);
    assert(delivered == 776 && reads == 14 && clocks == 13);
    dispatch_input(&server, 2, 3, &dropped);
    assert(delivered == limit && reads == 22 && clocks == 20);
    return 0;
}
