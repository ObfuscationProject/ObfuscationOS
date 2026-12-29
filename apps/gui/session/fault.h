#ifndef OK_SESSION_FAULT_H
#define OK_SESSION_FAULT_H

#include <signal.h>
#include <sys/wait.h>

/* Kernel wait numbers for ILL, TRAP, ABRT, BUS, FPE and SEGV. */
static inline int fault_signal(unsigned number)
{
    return number == 4 || number == 5 || number == 6 || number == 7 || number == 8 || number == 11;
}

static inline unsigned program_fault(int status)
{
    if (!WIFSIGNALED(status))
    {
        return 0;
    }
    unsigned number = WTERMSIG(status);
#ifdef SIGBUS
    /* Use the same log number when musl assigns BUS a different one. */
    if (number == SIGBUS)
    {
        return 7;
    }
#endif
    return fault_signal(number) ? number : 0;
}

#endif
