/* Real hosted fork, wait and pipe boundaries. No guest signal assumptions. */
#define _GNU_SOURCE
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>

/* Model a level-triggered exit with a pipe while the real status is waitable. */
static int events[2];

static int child_events_open(void)
{
    assert(!pipe(events));
    return events[0];
}

static pid_t unexpected_fork(void)
{
    abort();
}

/* Keep the supervisor's hardware records out of hosted output. */
static ssize_t record_event(int fd, const void* record, size_t size)
{
    assert(fd == STDOUT_FILENO && record);
    return (ssize_t)size;
}

#define write record_event
#define NS_HOSTED 1
#define OK_SDK_MAX_PROCESSES 17
#define fork unexpected_fork
#include "../apps/init/native_supervisor.c"
#undef fork
#undef write

static void mixed_wait(void)
{
    int gate[2], channel[2];
    assert(!pipe(gate) && !pipe2(channel, O_NONBLOCK));
    pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        assert(!close(gate[1]));
        char byte;
        _Exit(read(gate[0], &byte, 1) == 1 ? 37 : 1);
    }
    struct ns_runtime runtime;
    struct service_manifest manifest;
    assert(!ns_manifest_fallback(&manifest) && !ns_init(&runtime, &manifest));
    struct sg_action launch = sg_next(&runtime.graph, runtime.now);
    assert(!sg_launched(&runtime.graph, launch.token, child, runtime.now));
    runtime.channels[0].exec_fd = channel[0];
    assert(!ns_collect(&runtime) && runtime.lifecycle.children == NC_CHILDREN_LIVE);
    assert(write(gate[1], "x", 1) == 1);
    siginfo_t info;
    assert(!waitid(P_PID, child, &info, WEXITED | WNOWAIT));
    assert(write(events[1], "x", 1) == 1);
    assert(!ns_wait_events(&runtime) && !ns_wait_events(&runtime));
    assert(!waitid(P_PID, child, &info, WEXITED | WNOWAIT) && info.si_status == 37);
    assert(!close(channel[1]) && !ns_collect(&runtime));
    assert(runtime.lifecycle.children == NC_CHILDREN_EMPTY && runtime.graph.other_exits == 0);
    assert(runtime.graph.services[0].phase == SG_WAIT && !runtime.channels[0].ready);
    assert(!close(gate[0]) && !close(gate[1]));
    assert(!close(events[0]) && !close(events[1]));
}

static void descriptor_and_timer(void)
{
    int gate[2];
    assert(!pipe(gate));
    pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        assert(!close(gate[1]));
        char byte;
        _Exit(read(gate[0], &byte, 1) == 1 ? 0 : 1);
    }
    struct ns_runtime runtime;
    struct service_manifest manifest;
    assert(!ns_manifest_fallback(&manifest) && !ns_init(&runtime, &manifest));
    assert(!ns_collect(&runtime));
    int channel[2];
    assert(!pipe2(channel, O_NONBLOCK));
    runtime.channels[0].exec_fd = channel[0];
    runtime.graph.services[0].next_ms = runtime.now + 30000;
    assert(!kill(child, SIGSTOP));
    siginfo_t info;
    assert(!waitid(P_PID, child, &info, WSTOPPED));
    assert(write(channel[1], "R", 1) == 1);
    assert(!ns_wait_events(&runtime));
    char byte;
    assert(read(channel[0], &byte, 1) == 1 && byte == 'R');
    assert(!close(channel[1]) && !ns_close_channel(&runtime.channels[0]));
    assert(!ns_now(&runtime));
    runtime.graph.services[0].next_ms = runtime.now + 25;
    assert(!ns_wait_events(&runtime));
    assert(!ns_now(&runtime) && runtime.now >= runtime.graph.services[0].next_ms);
    assert(!kill(child, SIGCONT));
    assert(write(gate[1], "x", 1) == 1 && waitpid(child, 0, 0) == child);
    assert(waitpid(-1, 0, WNOHANG) == -1 && errno == ECHILD);
    assert(!close(gate[0]) && !close(gate[1]));
    assert(!close(events[0]) && !close(events[1]));
}

int main(void)
{
    alarm(5);
    mixed_wait();
    descriptor_and_timer();
    puts("native supervisor hosted blocking waits passed");
    return 0;
}
