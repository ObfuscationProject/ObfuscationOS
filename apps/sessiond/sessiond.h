#ifndef OK_SESSIOND_H
#define OK_SESSIOND_H

/* Parts of sessiond (main.c): account workers, processes of a session. */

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
};

struct ac_failure
{
    const char* code;
    uint64_t wait_ms;
};

/* 1 for configured, 0 for empty, -1 with errno. Only the greeter gets names. */
int ac_state(int (*report)(void* context, uint32_t uid, const char* name), void* context, struct ac_failure* failure);
/* AUTHENTICATE, UNLOCK (name is the session's account) or enrollment in a child,
 * because PBKDF2 takes seconds on an emulated CPU. The child writes one
 * ac_result into the returned pipe; an end without one is a failure. A denial
 * is reported a second after the check. */
pid_t ac_start(enum ss_kind kind, const char* name, const unsigned char* secret, size_t size, int* descriptor);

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
 * Optional exec_fd receives a nonblocking pipe: errno on failure, EOF at exec. */
pid_t pr_spawn(const struct pr_launch* launch, int guard, int* exec_fd);
/* The runtime directory /run/user/UID (0700, the user's). */
int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step);
/* With everything in it. */
int pr_runtime_remove(uint32_t uid);
/* The compositor's directory (display, 0711). */
int pr_display_directory(void);

/* Ending every process of a kernel session: SIGTERM, then SIGKILL after
 * PR_TERM_MS. Processes are found by their session ID, since the kernel lists
 * none; process IDs only grow within a boot, so a look every PR_PROBE_MS covers
 * the ones issued since the last. The leader (wldesktop) gives its programs 2 s of
 * their own before it exits: this is longer, or both would end at once and the
 * leader be killed on its way out. */
enum
{
    PR_TERM_MS = 3500,
    PR_KILL_MS = 5000,
    PR_PROBE_MS = 500,
    PR_MEMBERS = 64
};

struct pr_kill
{
    int32_t sid; /* 0: idle */
    int32_t member[PR_MEMBERS];
    unsigned count;
    int32_t scanned;
    uint64_t started, probed;
    int termed;
};

void pr_kill_begin(struct pr_kill* kill, int32_t sid, uint64_t now);
/* 1 when no process of the session is left (or PR_KILL_MS passed since
 * SIGKILL: *left then says how many), and the state is idle again. */
int pr_kill_step(struct pr_kill* kill, uint64_t now, unsigned* left);

/* The guard outlives sessiond by as long as it takes to end the sessions it
 * knows: without sessiond nobody could lock, unlock or end them, and PID1's
 * power-off waits for every process. Returns its pipe's write end. */
int pr_guard_start(pid_t* pid);
int pr_guard_record(int guard, int32_t sid, int add);

/* Close every descriptor from 3 up except keep. */
void pr_close_from(int keep);

#endif
