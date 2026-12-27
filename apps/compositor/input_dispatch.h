#ifndef OK_COMPOSITOR_INPUT_DISPATCH_H
#define OK_COMPOSITOR_INPUT_DISPATCH_H

#include <ok/uapi/input.h>
#include "../../drivers/input/loss.h"

#include <sys/ioctl.h>
#include <unistd.h>

struct input_losses
{
    uint32_t driver, seat, discard;
    int resnapshot;
};

/* Level-triggered descriptors stay readable for the next dispatch. */
static inline void dispatch_input(struct comp_server* server, unsigned device, int fd, struct input_losses* lost)
{
    for (unsigned batch = 0; batch < 4; ++batch)
    {
        /* read itself can harvest events and evict a release. */
        struct ok_input_device_info info = {.size = sizeof(info)};
        if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info))
        {
            lost->resnapshot = 1;
            comp_input_lost(server, device, lost->driver, lost->seat);
            return;
        }
        if (lost->resnapshot || info.dropped != lost->seat)
        {
            lost->resnapshot = 0;
            lost->discard = info.queued;
            lost->seat = info.dropped;
            comp_input_lost(server, device, lost->driver, lost->seat);
        }
        struct ok_input_event events[16];
        ssize_t count = read(fd, events, sizeof(events));
        if (count <= 0)
        {
            return;
        }
        lost->resnapshot = ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0;
        if (lost->resnapshot || info.dropped != lost->seat)
        {
            lost->discard = info.queued;
            lost->seat = info.dropped;
            comp_input_lost(server, device, lost->driver, lost->seat);
            continue;
        }
        /* A seat overflow has no in-band boundary. Retire the snapshot
         * across callbacks without exceeding the read budget. */
        const size_t total = (size_t)count / sizeof(events[0]);
        size_t first = lost->discard < total ? lost->discard : total;
        lost->discard -= (uint32_t)first;
        int marker = 0;
        for (size_t index = 0; index < total; ++index)
        {
            const struct ok_input_event* event = &events[index];
            if (event->type == OK_INPUT_TYPE_SYN && event->code == OS_INPUT_SYN_DROPPED)
            {
                lost->driver = (uint32_t)event->value;
                marker = 1;
                if (index >= first)
                {
                    first = index + 1;
                }
            }
        }
        if (marker)
        {
            comp_input_lost(server, device, lost->driver, lost->seat);
        }
        for (size_t index = first; index < total; ++index)
        {
            const struct ok_input_event* event = &events[index];
            comp_seat_input(server, device, event->type, event->code, event->value, event->timestamp_ns);
        }
    }
}

#endif
