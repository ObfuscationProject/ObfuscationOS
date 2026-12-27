#ifndef OK_CHILD_EVENTS_H
#define OK_CHILD_EVENTS_H

#include <ok/syscall.h>

_Static_assert(OK_NATIVE_CHILD_EVENTS_VERSION == 1, "native child event contract");

static inline int child_events_open(void)
{
    /* The short syscall stubs leave reserved words untouched. */
    return (int)ok_syscall_ret(ok_syscall6(OK_SYS_CHILD_EVENTS, 0, 0, 0, 0, 0, 0));
}

#endif
