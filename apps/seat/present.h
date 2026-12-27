#ifndef OS_SEAT_PRESENT_H
#define OS_SEAT_PRESENT_H

#include <errno.h>

/* Neither delayed completion nor busy activation produces a vblank. */
static inline int present_retryable(int error)
{
    return error == EAGAIN || error == EBUSY;
}

static inline int present_delay(int previous)
{
    return previous >= 500 ? 1000 : previous ? 2 * previous : 25;
}

#endif
