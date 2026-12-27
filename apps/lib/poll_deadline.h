#ifndef OK_POLL_DEADLINE_H
#define OK_POLL_DEADLINE_H

#include <stdint.h>

/* poll takes a signed millisecond count, with -1 for no deadline. */
static inline int poll_until(int timeout, uint64_t now, uint64_t deadline)
{
    uint64_t left = deadline > now ? deadline - now : 0;
    int ms = left > INT32_MAX ? INT32_MAX : (int)left;
    return timeout < 0 || ms < timeout ? ms : timeout;
}

#endif
