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
    const char* locale,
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
    const char* look; /* the locked session's appearance, or 0 */
    /* Native windows: `display` is the number of a desktop. */
    char* const* arguments; /* 0: the program alone */
    int audio_fd;           /* sealed login capability, never for a greeter */
    int shot_fd;            /* private compositor grant, zero for other programs */
    const char* channel;    /* the variable that names the inherited channel; 0: it closes at exec */
    const char* wayland;    /* optional socket name on a native desktop */
    int listen_fd;          /* only the bridge inherits the listener */
};

/* Sessiond owns these independently of the program it starts in each. */
enum pr_session
{
    PR_DESKTOP,
    PR_GREETER,
    PR_SESSIONS
};

/* On the optional nonblocking channel only 'R' confirms the new image. It then
 * waits there for pr_permit() and shows nothing before; EOF ends it. */
pid_t pr_start(enum pr_session session, const struct pr_launch* launch, int* exec_fd);
/* One more program in a running session. EBUSY once the session ends. */
pid_t pr_add(enum pr_session session, const struct pr_launch* launch, int* exec_fd);
int pr_permit(int exec_fd);
/* KILL, and the session is ending. */
void pr_cancel_start(enum pr_session session, uint64_t now);
/* TERM for every process of the session. Waiting escalates to KILL. */
void pr_signal_all(enum pr_session session, uint64_t now);
int pr_ending(enum pr_session session);
int pr_count_live(enum pr_session session);
/* Nonblocking. Release ownership only after emptiness and collection. */
int pr_wait_empty(enum pr_session session, uint64_t now, int leader_alive, unsigned* left);
/* Readable when an ending session has no process left. -1: nothing to watch. */
int pr_empty_descriptor(enum pr_session session);

/* Externally registered consoles retain their process-group semantics. */
int pr_console_term(int32_t sid);
int pr_exited(pid_t pid);

/* The runtime directory /run/user/UID (0700, the user's). */
int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step);
/* Takes it away at once, the next session gets a new one. What was in it is
 * deleted in small steps, the next one when it is due. */
int pr_runtime_remove(uint32_t uid);
/* Take up what an earlier sessiond left. */
void pr_runtime_resume(void);
void pr_runtime_step(uint64_t now);
uint64_t pr_runtime_due(void);
/* What a successor of this process has to know: which runtime directories
 * belong to whom, and a shutdown that was promised. /run/sessiond, root's.
 * A record without a leader is a graphical session's, which ends with us. */
int pr_keep_session(uint32_t id, uint32_t uid, uint32_t gid, int32_t leader, const char* tty);
void pr_forget_session(uint32_t id);
/* An operation of ours, 0: none. */
int pr_keep_power(uint32_t operation);
/* Puts the console sessions that still run back into the table and takes away
 * the directories of the others. Returns the kept operation. */
uint32_t pr_restore(struct ss_table* table);
/* The compositor's directory (display, 0711). */
int pr_display_directory(void);

/* Close every descriptor from 3 up except keep and other. */
void pr_close_from(int keep, int other);

#endif
