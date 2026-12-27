#ifndef OK_SESSIOND_H
#define OK_SESSIOND_H

/* Parts of sessiond (main.c): account workers, processes of a session. */

#include "../login/users.h"
#include "../session/session.h"

#include <sys/types.h>

#include <stdint.h>

/* accounts.c: the account stores of apps/login, opened under their lock. */

enum ac_verdict
{
    AC_FAILED = -1,
    AC_DENIED = 0,
    AC_GRANTED = 1,
    AC_CONFIGURED = 2,
    AC_UNCONFIGURED = 3,
    AC_NAME = 4
};

struct ac_result
{
    int32_t verdict;
    uint32_t uid, gid;
    char name[SS_NAME];
    uint32_t count;
    int error;
    uint64_t wait_ms;
    char reason[16];

    struct
    {
        uint32_t uid;
        char name[SS_NAME];
    } users[OK_USERS_MAX + 1];
};

/* Before mutation the child sends 'C' and waits for 'C' on permit. EOF without it is a failure. */
pid_t ac_start(
    enum ss_kind kind,
    const char* name,
    const unsigned char* secret,
    size_t size,
    int* descriptor,
    int* permit
);

/* process.c */

struct pr_launch
{
    const char *program, *name, *home, *display;
    uint32_t uid, gid;
    uint32_t session; /* the session's id: a session's own, or the locked one */
    const char* mode; /* the greeter's: "login" or "lock"; 0 for a session */
    const char* user; /* the greeter's: whose session is locked, or 0 */
};

/* A new kernel session led by program as uid, registered with the guard.
 * Optional exec_fd receives a nonblocking pipe: only 'R' from the new image succeeds. */
pid_t pr_spawn(const struct pr_launch* launch, int guard, int* exec_fd);
/* The runtime directory /run/user/UID (0700, the user's). */
int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step);
/* Stop recursive cleanup at the shutdown drain deadline, if set. */
int pr_runtime_remove(uint32_t uid, uint64_t deadline);
/* The compositor's directory (display, 0711). */
int pr_display_directory(void);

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

/* A failed state lookup cannot prove death. */
int pr_zombie(pid_t pid);
void pr_kill_begin(struct pr_kill* kill, int32_t sid, uint64_t now);
/* Only an empty session returns 1. Report survivors once via *left after
 * PR_KILL_MS and keep sending KILL until they disappear. */
int pr_kill_step(struct pr_kill* kill, uint64_t now, unsigned* left);

/* The guard outlives sessiond by as long as it takes to end the sessions it
 * knows: without sessiond nobody could lock, unlock or end them, and PID1's
 * power-off waits for every process. Returns its pipe's write end. */
int pr_guard_start(pid_t* pid);
int pr_guard_record(int guard, int32_t sid, int add);

/* Close every descriptor from 3 up except keep and other. */
void pr_close_from(int keep, int other);

#endif
