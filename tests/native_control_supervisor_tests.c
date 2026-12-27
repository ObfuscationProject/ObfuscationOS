#define _GNU_SOURCE
#include <stdint.h>
struct native_control;
struct service_graph;
struct nc_lifecycle;
static void actor_control_reset(struct native_control* control);
static int actor_control_open(struct native_control* control);
static int actor_control_close(struct native_control* control);
static int actor_control_commit(const struct nc_lifecycle* lifecycle);
static int actor_control_step(
    struct native_control* control,
    struct service_graph* graph,
    struct nc_lifecycle* lifecycle,
    uint64_t now
);
#define OK_NATIVE_INIT_CONTROL 1
#define nc_reset actor_control_reset
#define nc_open actor_control_open
#define nc_close actor_control_close
#define nc_step actor_control_step
#define nc_commit_power actor_control_commit
#define main previous_actor_controls
#include "native_supervisor_tests.c"
#undef main
#undef nc_reset
#undef nc_open
#undef nc_close
#undef nc_step
#undef nc_commit_power

/* The transport has its own real-source fault suite. These actor seams verify
 * ordering and failure containment with the feature compiled into PID1. */
static unsigned control_steps, control_closes, control_commits;
static int control_restart, control_failure, control_quiesce, control_halt;
static int control_close_error, control_commit_error;
static unsigned control_close_advance_ms;
static uint32_t committed_token;
static enum nc_operation control_power_operation = NC_HALT, committed_operation;
static struct ns_runtime* commit_runtime;

static void actor_control_reset(struct native_control* control)
{
    *control = (struct native_control){.listener = -1};
    for (unsigned i = 0; i < NC_CLIENTS; ++i)
    {
        control->clients[i].fd = -1;
    }
}

static int actor_control_open(struct native_control* control)
{
    control->listener = 30;
    return 0;
}

static int actor_control_close(struct native_control* control)
{
    ++control_closes;
    actor_control_reset(control);
    time_ms((unsigned)((uint64_t)clock_value.tv_sec * 1000 + (uint64_t)clock_value.tv_nsec / 1000000
                       + control_close_advance_ms));
    if (control_close_error)
    {
        errno = control_close_error;
        return -1;
    }
    return 0;
}

static int actor_control_commit(const struct nc_lifecycle* lifecycle)
{
    ++control_commits;
    assert(
        lifecycle->power_requested && lifecycle->completed && !lifecycle->failed
        && lifecycle->children == NC_CHILDREN_EMPTY && lifecycle->power_token
        && (lifecycle->power_operation == NC_HALT || lifecycle->power_operation == NC_REBOOT
            || lifecycle->power_operation == NC_POWEROFF)
    );
    committed_token = lifecycle->power_token;
    committed_operation = lifecycle->power_operation;
    if (commit_runtime)
    {
        assert(commit_runtime->control.listener < 0 && commit_runtime->child_fd < 0);
        for (unsigned i = 0; i < NC_CLIENTS; ++i)
        {
            assert(commit_runtime->control.clients[i].fd < 0);
        }
        for (unsigned i = 0; i < SG_CAPACITY; ++i)
        {
            assert(commit_runtime->channels[i].exec_fd < 0 && commit_runtime->channels[i].ready_fd < 0);
        }
    }
    if (control_commit_error)
    {
        errno = control_commit_error;
        return -1;
    }
    return 0;
}

static int actor_control_step(
    struct native_control* control,
    struct service_graph* graph,
    struct nc_lifecycle* lifecycle,
    uint64_t now
)
{
    if (control->listener < 0)
    {
        return 0;
    }
    ++control_steps;
    if (control_failure)
    {
        errno = EIO;
        return -1;
    }
    if (control_halt)
    {
        control_halt = 0;
        assert(!nc_begin_quiesce(graph, lifecycle, now));
        lifecycle->power_requested = 1;
        lifecycle->power_operation = control_power_operation;
        lifecycle->power_token = 0x2abc1234u;
    }
    if (control_quiesce)
    {
        control_quiesce = 0;
        assert(!nc_begin_quiesce(graph, lifecycle, now));
    }
    if (control_restart)
    {
        control_restart = 0;
        assert(graph->services[1].phase == SG_READY && graph->services[2].phase == SG_READY);
        sg_retire(&graph->services[1], SG_CRASH, now);
        sg_settle(graph, now);
    }
    return 0;
}

static void bounded_collection(void)
{
    struct ns_runtime runtime = actor_config(
        "OK_SERVICE_MANIFEST 1\n"
        "service dead simple /dead -\n"
        "service live notify /live -\n"
        "service next simple /next live\n"
    );
    actor_control_open(&runtime.control);
    assert(!launch_next(&runtime, 0) && !launch_next(&runtime, 1));
    descriptors[runtime.channels[1].ready_fd] = (struct test_pipe){.bytes = {'R'}, .size = 1};
    for (int i = 0; i < 15; ++i)
    {
        reap(100 + i, 0);
    }
    reap(9, 0);
    control_steps = 0;
    assert(!ns_step(&runtime) && control_steps == 1 && runtime.graph.other_exits < 15);
    assert(runtime.graph.services[0].phase == SG_WAIT && !strstr(events, "simple-ready service=dead"));
    assert(runtime.channels[1].ready && runtime.graph.services[2].pid && forks == 3);
    assert(runtime.lifecycle.children == NC_CHILDREN_UNKNOWN && !ns_wait_events(&runtime) && !polls);
    assert(!ns_step(&runtime) && runtime.graph.other_exits == 15 && control_steps == 2);
    assert(runtime.lifecycle.children == NC_CHILDREN_LIVE);
}

#ifndef NATIVE_CONTROL_ACTOR_TEST_ENTRY
#define NATIVE_CONTROL_ACTOR_TEST_ENTRY main
#endif
int NATIVE_CONTROL_ACTOR_TEST_ENTRY(void)
{
    bounded_collection();
    assert(!previous_actor_controls());
    struct ns_runtime runtime = live_graph();
    actor_control_open(&runtime.control);
    struct ns_wait wait;
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 2 && wait.fds[0].fd == 30 && wait.fds[0].events == POLLIN && !wait.timed);
    runtime.control.clients[0] = (struct nc_client){.fd = 31, .deadline = 1900};
    runtime.control.clients[1] = (struct nc_client){.fd = 32, .deadline = 1700, .reply.size = 9};
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 3 && wait.fds[0].fd == 31 && wait.fds[0].events == POLLIN);
    assert(wait.fds[1].fd == 32 && wait.fds[1].events == POLLOUT && wait.deadline == 1700);
    runtime.channels[1].ready_fd = 33;
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 4 && wait.fds[0].fd == 33 && wait.fds[3].fd == CHILD_FD);
    assert(!ns_wait_events(&runtime) && polls == 1 && poll_timeout == 700 && forks == 3);
    poll_broken_fd = 31;
    assert(!ns_wait_events(&runtime) && !runtime.control.clients[0].deadline);
    assert(runtime.control.clients[1].deadline == 1700);
    poll_broken_fd = -1;
    runtime.control.clients[0].deadline = 1900;
    runtime.channels[1].ready_fd = -1;
    runtime.control.clients[1].fd = -1;
    runtime.control.retry_ms = 1050;
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 2 && wait.deadline == 1050);
    actor_control_reset(&runtime.control);
    actor_control_open(&runtime.control);
    control_steps = control_closes = 0;
    control_restart = 1;
    assert(!ns_step(&runtime) && control_steps == 1);
    assert(runtime.graph.services[1].phase == SG_RETIRING && runtime.graph.services[2].phase == SG_RETIRING);
    assert(signals == 1 && signal_calls[0].pid == 11 && signal_calls[0].number == SIGTERM);
    reap(11, SIGTERM);
    assert(!ns_step(&runtime));
    assert(signals == 2 && signal_calls[1].pid == 10 && signal_calls[1].number == SIGTERM);
    runtime = live_graph();
    actor_control_open(&runtime.control);
    control_failure = 1;
    assert(!ns_step(&runtime) && control_closes == 1 && runtime.control.listener == -1);
    assert(strstr(events, "event=control-disabled") && runtime.graph.services[1].phase == SG_READY);
    control_failure = 0;
    unsigned before = control_steps;
    assert(!ns_step(&runtime) && control_steps == before && control_closes == 1);
    puts("native control PID1 actor ordering and failure containment controls passed");
    return 0;
}
