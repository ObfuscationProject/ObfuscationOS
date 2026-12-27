#ifndef OK_COMPOSITOR_INPUT_DISPATCH_H
#define OK_COMPOSITOR_INPUT_DISPATCH_H

#include <ok/uapi/input.h>
#include "../../drivers/input/loss.h"

#include <sys/ioctl.h>
#include <unistd.h>

struct input_losses
{
    uint32_t driver, seat;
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
            comp_input_lost(server, device, lost->driver, lost->seat);
            return;
        }
        if (info.dropped != lost->seat)
        {
            lost->seat = info.dropped;
            comp_input_lost(server, device, lost->driver, lost->seat);
        }
        struct ok_input_event events[16];
        ssize_t count = read(fd, events, sizeof(events));
        if (count <= 0)
        {
            return;
        }
        if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) || info.dropped != lost->seat)
        {
            lost->seat = info.dropped;
            comp_input_lost(server, device, lost->driver, lost->seat);
            continue;
        }
        size_t first = 0;
        const size_t total = (size_t)count / sizeof(events[0]);
        for (size_t index = 0; index < total; ++index)
        {
            const struct ok_input_event* event = &events[index];
            if (event->type == OK_INPUT_TYPE_SYN && event->code == OS_INPUT_SYN_DROPPED)
            {
                lost->driver = (uint32_t)event->value;
                first = index + 1;
            }
        }
        if (first)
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
