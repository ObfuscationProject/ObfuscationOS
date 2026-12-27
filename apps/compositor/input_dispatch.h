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

struct input_losses
{
    uint32_t driver, seat, discard;
    int resnapshot, overflow;
};

/* The count at the start of a lease. Earlier losses were another holder's. */
static inline void input_baseline(int fd, struct input_losses* lost)
{
    struct ok_input_device_info info = {.size = sizeof(info)};
    lost->discard = 0;
    lost->resnapshot = ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0;
    lost->seat = info.dropped;
}

/* Zero skips the batch, a negative result ends this turn. */
static inline ssize_t read_input_batch(
    struct comp_server* server,
    unsigned device,
    int fd,
    struct input_losses* lost,
    struct ok_input_event* events,
    size_t size
)
{
    struct ok_input_device_info info = {.size = sizeof(info)};
    if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0)
    {
        lost->resnapshot = 1;
        comp_seat_input_lost(server, device, lost->driver, lost->seat);
        return -1;
    }
    if (lost->resnapshot || lost->seat != info.dropped)
    {
        lost->resnapshot = 0;
        lost->seat = info.dropped;
        lost->discard = info.queued;
        lost->overflow = info.queued == info.queue_capacity;
        comp_seat_input_lost(server, device, lost->driver, lost->seat);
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
    /* A seat overflow has no boundary. Retire its snapshot across reads. */
    size_t first = lost->discard < count ? lost->discard : count;
    lost->discard -= (uint32_t)first;
    size_t marker = 0;
    for (size_t index = 0; index < count; ++index)
    {
        if (events[index].type == OK_INPUT_TYPE_SYN && events[index].code == OS_INPUT_SYN_DROPPED)
        {
            marker = index + 1;
            lost->driver = (uint32_t)events[index].value;
        }
    }
    /* The loss can have come during the read, on either side of this batch. */
    if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0)
    {
        lost->resnapshot = 1;
        comp_seat_input_lost(server, device, lost->driver, lost->seat);
        return -1;
    }
    if (lost->seat != info.dropped)
    {
        lost->seat = info.dropped;
        /* Before the marker, unless the queue is full: then records after the batch are gone. */
        if (!marker || info.queued == info.queue_capacity)
        {
            lost->discard = info.queued;
            lost->overflow = info.queued == info.queue_capacity;
            comp_seat_input_lost(server, device, lost->driver, lost->seat);
            return 0;
        }
    }
    if (marker)
    {
        comp_seat_input_lost(server, device, lost->driver, lost->seat);
        /* Only a full snapshot can have lost records after its marker. */
        if (!lost->overflow || !first)
        {
            lost->discard = 0;
            first = marker;
        }
        else if (marker > first)
        {
            first = marker;
        }
    }
    if (first)
    {
        for (size_t i = first; i < count; ++i)
        {
            events[i - first] = events[i];
        }
    }
    return (ssize_t)(count - first);
}

#include "input_batch.h"
#endif
