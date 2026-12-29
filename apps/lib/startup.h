#ifndef OK_STARTUP_H
#define OK_STARTUP_H

#ifndef OK_STARTUP_TRACE
#define OK_STARTUP_TRACE 0
#endif

#if OK_STARTUP_TRACE || defined(OK_GUI_STARTUP_REPORTS)
#include "../seat/seat_text.h"

#include <errno.h>
#include <time.h>

/* Single write, including on okcrt. Never record arguments or account data. */
static inline void startup_mark(const char* task, const char* step, const char* peer)
{
    int saved = errno;
    struct timespec ts;
    if (!clock_gettime(CLOCK_MONOTONIC, &ts) && ts.tv_sec >= 0 && ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000L)
    {
        struct text_line line;
        text_reset(&line);
        text_add(&line, "OK_STARTUP");
        text_kv(&line, "us", (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
        text_kv(&line, "pid", (uint64_t)getpid());
        text_ks(&line, "task", task);
        text_ks(&line, "step", step);
        text_ks(&line, "peer", peer);
        text_add(&line, "\n");
        if (!line.overflow)
        {
            (void)!write(STDOUT_FILENO, line.bytes, line.size);
        }
    }
    errno = saved;
}
#endif

#if OK_STARTUP_TRACE
#define STARTUP(task, step) startup_mark(task, step, "-")
#define STARTUP_WAIT(task, peer) startup_mark(task, "wait", peer)
#define STARTUP_ONCE(task, step)                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        static int marked;                                                                                             \
        if (!marked)                                                                                                   \
        {                                                                                                              \
            marked = 1;                                                                                                \
            STARTUP(task, step);                                                                                       \
        }                                                                                                              \
    } while (0)
#else
#define STARTUP(task, step) ((void)0)
#define STARTUP_WAIT(task, peer) ((void)0)
#define STARTUP_ONCE(task, step) ((void)0)
#endif
#endif
