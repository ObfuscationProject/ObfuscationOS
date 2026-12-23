/* Threads on dynamic musl: per-thread TLS, joins, and deferred cancellation
 * of a thread blocked in a cancellation point (read on an empty pipe), with
 * its cleanup handler. A timed join bounds a cancellation that never acts. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>

static __thread intptr_t per_thread = -1;
static int pipe_fds[2];
static volatile int cleaned, blocked;

static void fail(const char* what, int code)
{
    printf("OK_SHARED_MUSL_FAIL program=dyn-pthread check=%s code=%d\n", what, code);
    fflush(stdout);
    _Exit(1);
}

static void* worker(void* argument)
{
    per_thread = (intptr_t)argument;
    sched_yield();
    return (void*)(per_thread * 2);
}

static void cleanup(void* unused)
{
    (void)unused;
    cleaned = 1;
}

static void* blocker(void* unused)
{
    (void)unused;
    char byte;
    pthread_cleanup_push(cleanup, 0);
    blocked = 1;
    for (;;)
    {
        if (read(pipe_fds[0], &byte, 1) == 1)
        {
            break;
        }
    }
    pthread_cleanup_pop(0);
    return (void*)1;
}

int main(void)
{
    alarm(60);
    per_thread = 100;
    pthread_t threads[3];
    for (intptr_t i = 0; i < 3; ++i)
    {
        if (pthread_create(&threads[i], 0, worker, (void*)(i + 1)))
        {
            fail("create", (int)i);
        }
    }
    for (intptr_t i = 0; i < 3; ++i)
    {
        void* result = 0;
        int code = pthread_join(threads[i], &result);
        if (code || (intptr_t)result != 2 * (i + 1))
        {
            fail("join", code);
        }
    }
    if (per_thread != 100)
    {
        fail("tls", (int)per_thread);
    }
    if (pipe(pipe_fds))
    {
        fail("pipe", errno);
    }
    pthread_t victim;
    if (pthread_create(&victim, 0, blocker, 0))
    {
        fail("create-blocker", 0);
    }
    while (!blocked)
    {
        sched_yield();
    }
    struct timespec pause = {0, 50 * 1000 * 1000};
    nanosleep(&pause, 0);
    int code = pthread_cancel(victim);
    if (code)
    {
        fail("cancel", code);
    }
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 20;
    void* result = 0;
    code = pthread_timedjoin_np(victim, &result, &deadline);
    if (code)
    {
        fail("cancel-join", code);
    }
    if (result != PTHREAD_CANCELED)
    {
        fail("canceled", (int)(intptr_t)result);
    }
    if (!cleaned)
    {
        fail("cleanup", 0);
    }
    printf("OK_SHARED_MUSL_PTHREAD threads=pass join=pass tls=pass cancel=pass cleanup=pass\n");
    return 0;
}
