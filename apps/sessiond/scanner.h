#ifndef OK_SESSIOND_SCANNER_H
#define OK_SESSIOND_SCANNER_H

/* Private to the procfs implementation. */
#include "sessiond.h"

/* "/run/user/UID" */
enum
{
    PR_RUNTIME_PATH = 24
};

void pr_runtime_path(char out[PR_RUNTIME_PATH], uint32_t uid);

/* A new kernel session led by program as uid, registered with the guard.
 * Optional exec_fd receives a nonblocking channel, see pr_start(). */
pid_t pr_spawn(const struct pr_launch* launch, int guard, int* exec_fd);

/* Ending every process of a kernel session: SIGTERM, then SIGKILL after
 * PR_TERM_MS. While members remain, check /proc for new ones every
 * PR_PROBE_MS. Only a complete scan can establish emptiness.
 * The leader (wldesktop) gives its programs 2 s of
 * their own before it exits: this is longer, or both would end at once and the
 * leader be killed on its way out. */
enum
{
    PR_TERM_MS = 3500,
    PR_KILL_MS = 5000,
    PR_PROBE_MS = 500,
    PR_MEMBERS = OK_SDK_MAX_PROCESSES
};

struct pr_kill
{
    int32_t sid; /* 0: idle */
    int32_t member[PR_MEMBERS];
    unsigned count;
    uint64_t started, probed;
    int retry, reported;
    off_t cursor;
    uint32_t through;
    int validating;
};

int pr_scan_count(struct pr_kill* state, uint64_t now);
void pr_kill_begin(struct pr_kill* kill, int32_t sid, uint64_t now);
/* Only an empty session returns 1. Report survivors once via *left after
 * PR_KILL_MS and keep sending KILL until they disappear. */
int pr_kill_step(struct pr_kill* kill, uint64_t now, unsigned* left);

/* The guard outlives sessiond by as long as it takes to end the sessions it
 * knows: without sessiond nobody could lock, unlock or end them, and PID1's
 * power-off waits for every process. Returns its pipe's write end. */
int pr_guard_start(pid_t* pid);
int pr_guard_record(int guard, int32_t sid, int add);

#endif
