/* A child still waiting for disk after SIGKILL cannot delay the desktop. */
#include "../../apps/gui/desktop/programs.h"

#include <signal.h>
#include <sys/wait.h>

#include <assert.h>

static int killed, checked;

int __wrap_kill(pid_t pid, int sig)
{
    assert(pid == 42);
    killed = sig == SIGKILL;
    return 0;
}

pid_t __wrap_waitpid(pid_t pid, int* status, int options)
{
    assert(options & WNOHANG);
    if (killed)
    {
        assert(pid == 42);
        ++checked;
    }
    return 0;
}

int main(void)
{
    pg_table table = {.children = {{.pid = 42}}, .count = 1};
    pg_stop_all(&table, 0);
    assert(checked == 1 && table.count == 1);
    return 0;
}
