#ifndef OS_SEAT_PRESENT_H
#define OS_SEAT_PRESENT_H

#include <errno.h>

#include <stdint.h>

/* Neither delayed completion nor busy activation produces a vblank. */
static inline int present_retryable(int error)
{
    return error == EAGAIN || error == EBUSY;
}

static inline int present_delay(int previous)
{
    return previous >= 500 ? 1000 : previous ? 2 * previous : 25;
}

struct activation
{
    uint32_t start;
    int busy;
};

static inline int activation_expired(const struct activation* state, uint32_t now)
{
    return state->busy && now - state->start >= 1000;
}

/* Bound a busy activation grant, never the time a GPU may take to answer. */
static inline int display_retry_delay(struct activation* state, int error, uint32_t now, int delay)
{
    if (error != EBUSY)
    {
        state->busy = 0;
        return delay;
    }
    if (!state->busy)
    {
        state->busy = 1;
        state->start = now;
    }
    uint32_t elapsed = now - state->start;
    return elapsed >= 1000 ? 1 : delay < (int)(1000 - elapsed) ? delay : (int)(1000 - elapsed);
}

#endif
