/* A loss that comes while the reader is between its calls: the batch that
 * holds the driver's marker is whole after it, any other batch is void. */
#include <ok/uapi/input.h>

#include <errno.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <assert.h>
#include <string.h>

struct comp_server
{
    unsigned losses, events, after_loss, last_input_ms;
};

static struct comp_server server;

static uint32_t comp_now_ms(void)
{
    return server.last_input_ms + 1;
}

static void comp_seat_input_lost(struct comp_server* s, unsigned device, uint32_t driver, uint32_t seat)
{
    (void)driver;
    (void)seat;
    assert(device == 2);
    ++s->losses;
    s->after_loss = 0;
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
    (void)type, (void)code, (void)value, (void)ns;
    assert(device == 2);
    ++s->events;
    ++s->after_loss;
}

static struct ok_input_event batch[4];
static unsigned batch_events, interrupted;
static uint32_t dropped_after, dropped_now, queued_after;

static int get_info(int fd, unsigned long request, struct ok_input_device_info* info)
{
    assert(fd == 5 && request == OK_INPUT_IOC_GET_INFO);
    info->dropped = dropped_now;
    info->queued = queued_after;
    info->queue_capacity = 256;
    return 0;
}

static ssize_t get_batch(int fd, void* data, size_t bytes)
{
    const size_t size = batch_events * sizeof(batch[0]);
    assert(fd == 5 && size <= bytes);
    if (interrupted)
    {
        --interrupted;
        errno = EINTR;
        return -1;
    }
    memcpy(data, batch, size);
    batch_events = 0;
    dropped_now = dropped_after;
    return (ssize_t)size;
}

#define ioctl get_info
#define read get_batch
#include "../../apps/compositor/input_dispatch.h"

int main(void)
{
    const struct ok_input_event sync = {.type = OK_INPUT_TYPE_SYN};
    const struct ok_input_event marker = {.type = OK_INPUT_TYPE_SYN, .code = OS_INPUT_SYN_DROPPED};
    const struct ok_input_event motion = {.type = OK_INPUT_TYPE_REL};
    struct input_losses dropped = {0};
    dropped_now = dropped_after = 4;
    input_baseline(5, &dropped);

    batch[0] = motion, batch[1] = sync, batch_events = 2;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.losses == 0 && server.events == 2);

    /* The marker alone, as with a seat that keeps its queue. */
    batch[0] = motion, batch[1] = marker, batch[2] = sync, batch_events = 3;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.last_input_ms == 1);
    assert(server.losses == 1 && server.events == 3 && server.after_loss == 1);

    /* The count changes during the read that returns the marker. */
    batch[0] = marker, batch[1] = sync, batch[2] = motion, batch_events = 3, dropped_after = 9;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.losses == 2 && server.events == 5 && server.after_loss == 2 && dropped.seat == 9);

    /* The same with a full queue: more was lost behind the batch. */
    batch[0] = marker, batch[1] = sync, batch_events = 2, dropped_after = 10, queued_after = 256;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.losses == 3 && server.events == 5);

    /* No marker: nothing says which part is whole. */
    batch[0] = motion, batch[1] = sync, batch_events = 2, dropped_after = 11, queued_after = 0;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.last_input_ms == 2);
    assert(server.losses == 4 && server.events == 5);

    /* Only the last marker starts a usable suffix, even after a retry. */
    interrupted = 1;
    batch[0] = marker, batch[1] = motion, batch[2] = marker, batch[3] = sync, batch_events = 4;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.losses == 5 && server.events == 6 && server.last_input_ms == 2);
    /* The loss was already counted before the read on a replacement device. */
    dropped_now = dropped_after = 12;
    queued_after = 3;
    batch[0] = marker, batch[1] = sync, batch[2] = motion, batch_events = 3;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.after_loss == 2 && server.events == 8 && !dropped.discard);
    queued_after = 256;
    dropped_now = dropped_after = 13;
    batch[0] = marker, batch[1] = sync, batch_events = 2;
    dispatch_input(&server, 2, 5, &dropped);
    assert(server.after_loss == 0 && server.events == 8 && dropped.discard == 254);
    interrupted = 10;
    dispatch_input(&server, 2, 5, &dropped);
    assert(interrupted == 1 && server.last_input_ms == 3);
}
