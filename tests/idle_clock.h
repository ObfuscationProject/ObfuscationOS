#ifndef TEST_IDLE_CLOCK_H
#define TEST_IDLE_CLOCK_H

#include <assert.h>

enum
{
    IDLE_MS = 600000
};

struct idle_clock
{
    int elapsed, wakes;
};

/* No descriptor becomes ready in (0, 600 s]. A zero timeout would spin. */
static inline int idle_wait(struct idle_clock* clock, int timeout)
{
    assert(timeout == -1 || timeout > 0);
    if (timeout < 0 || timeout > IDLE_MS - clock->elapsed)
    {
        clock->elapsed = IDLE_MS;
        return 0;
    }
    clock->elapsed += timeout;
    ++clock->wakes;
    return 1;
}

/* Check the actual first poll of a quiescent, descriptor-only loop. */
static inline int idle_quiet(int timeout)
{
    struct idle_clock clock = {0, 0};
    idle_wait(&clock, timeout);
    assert(!clock.wakes && clock.elapsed == IDLE_MS && timeout == -1);
    return clock.elapsed;
}

#endif
