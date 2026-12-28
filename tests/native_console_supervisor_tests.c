#define OK_NATIVE_CONSOLE_LEASE 1
#define main supervisor_without_console
#include "native_supervisor_tests.c"
#undef main

int main(void)
{
    const int errors[] = {EACCES, EPERM, ESRCH, EPIPE};
    for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i)
    {
        struct ns_runtime runtime = actor();
        gate_failure = errors[i];
        assert(!ns_step(&runtime) && runtime.graph.services[0].pid == 9);
        assert(runtime.graph.services[0].phase == SG_RETIRING && !runtime.graph.failed);
        assert(signals == 1 && signal_calls[0].pid == 9 && signal_calls[0].number == SIGTERM);
        reap(9, SIGKILL);
        assert(!ns_step(&runtime) && runtime.graph.services[0].phase == SG_WAIT);
        assert(!runtime.channels[0].console_epoch && !strstr(events, "simple-ready"));
        assert(closes == 4 && strstr(events, "event=console-gate-failed"));
    }
    return 0;
}
