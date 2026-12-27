/*
 * Reads one input device and tells the seat of its losses, apart from the
 * seat0 backend so that tests/compositor/input_marker_tests.c can drive it.
 *
 * Two signs report a loss. The seat's `dropped` count says that records are
 * gone, not where. EV_SYN/SYN_DROPPED from the driver says where: what follows
 * it in the queue is whole. Reading takes three calls, so the count can change
 * for a batch that already holds the marker of that same loss.
 */
#ifndef OK_COMPOSITOR_INPUT_DISPATCH_H
#define OK_COMPOSITOR_INPUT_DISPATCH_H

#include <ok/uapi/input.h>
#include "../../drivers/input/loss.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* The count at the start of a lease. Earlier losses were another holder's. */
static inline void input_baseline(int fd, uint32_t* dropped)
{
    struct ok_input_device_info info = {.size = sizeof(info)};
    if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) == 0)
    {
        *dropped = info.dropped;
    }
}

/* Zero skips the batch, a negative result ends this turn. */
static inline ssize_t read_input_batch(
    struct comp_server* server,
    unsigned device,
    int fd,
    uint32_t* dropped,
    struct ok_input_event* events,
    size_t size
)
{
    struct ok_input_device_info info = {.size = sizeof(info)};
    if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0)
    {
        comp_seat_input_lost(server, device);
        return -1;
    }
    if (*dropped != info.dropped)
    {
        *dropped = info.dropped;
        comp_seat_input_lost(server, device);
    }
    ssize_t bytes = read(fd, events, size);
    if (bytes < 0 && errno == EINTR)
    {
        return 0;
    }
    if (bytes <= 0)
    {
        return -1;
    }
    const size_t count = (size_t)bytes / sizeof(events[0]);
    size_t first = 0;
    for (size_t index = 0; index < count; ++index)
    {
        if (events[index].type == OK_INPUT_TYPE_SYN && events[index].code == OS_INPUT_SYN_DROPPED)
        {
            first = index + 1;
        }
    }
    /* The loss can have come during the read, on either side of this batch. */
    if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0)
    {
        comp_seat_input_lost(server, device);
        return -1;
    }
    if (*dropped != info.dropped)
    {
        *dropped = info.dropped;
        /* Before the marker, unless the queue is full: then records after the batch are gone. */
        if (!first || info.queued == info.queue_capacity)
        {
            comp_seat_input_lost(server, device);
            return 0;
        }
    }
    if (first)
    {
        comp_seat_input_lost(server, device);
        for (size_t i = first; i < count; ++i)
        {
            events[i - first] = events[i];
        }
    }
    return (ssize_t)(count - first);
}

#include "input_batch.h"
#endif
