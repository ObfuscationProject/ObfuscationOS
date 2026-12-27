/* One turn of a level-triggered seat input descriptor. */
#ifndef OK_COMPOSITOR_INPUT_BATCH_H
#define OK_COMPOSITOR_INPUT_BATCH_H

#include <errno.h>
#include <unistd.h>

static inline void comp_read_input(struct comp_server* server, unsigned device, int fd)
{
    /* One seat queue and its empty read. A busy device gets another turn. */
    for (int batch = 0; batch < 9; ++batch)
    {
        struct ok_input_event events[64];
        ssize_t count = read(fd, events, sizeof(events));
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            return;
        }
        int active = 0;
        for (size_t index = 0; index < (size_t)count / sizeof(events[0]); ++index)
        {
            const struct ok_input_event* event = &events[index];
            if (!active && event->type != COMP_EV_SYN)
            {
                server->last_input_ms = comp_now_ms();
                active = 1;
            }
            comp_seat_input(server, device, event->type, event->code, event->value, event->timestamp_ns);
        }
    }
}

#endif
