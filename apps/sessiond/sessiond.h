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

/* Sessiond owns these independently of the program it starts in each. */
enum pr_session
{
    PR_DESKTOP,
    PR_GREETER,
    PR_SESSIONS
};

/* Only 'R' on the optional nonblocking exec pipe confirms the new image. */
pid_t pr_start(enum pr_session session, const struct pr_launch* launch, int* exec_fd);
void pr_cancel_start(enum pr_session session);
/* Start TERM for the whole session. Waiting escalates to KILL. */
void pr_signal_all(enum pr_session session, uint64_t now);
int pr_ending(enum pr_session session);
/* A negative count means that membership is still uncertain. */
int pr_count_live(enum pr_session session, uint64_t now);
/* Nonblocking. Release ownership only after emptiness and collection. */
int pr_wait_empty(enum pr_session session, uint64_t now, int leader_alive, unsigned* left);

/* Arrange cleanup on service death. Pass each collected PID, or 0 on a timer.
 * A nonzero retry deadline suspends new starts. */
int pr_watch_service(pid_t reaped, uint64_t now);
uint64_t pr_service_retry(void);

/* Externally registered consoles retain their process-group semantics. */
int pr_console_term(int32_t sid);
int pr_exited(pid_t pid);

/* The runtime directory /run/user/UID (0700, the user's). */
int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step);
/* Stop recursive cleanup at the shutdown drain deadline, if set. */
int pr_runtime_remove(uint32_t uid, uint64_t deadline);
/* The compositor's directory (display, 0711). */
int pr_display_directory(void);

/* Close every descriptor from 3 up except keep and other. */
void pr_close_from(int keep, int other);

#endif
