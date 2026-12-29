#ifndef OK_SESSION_H
#define OK_SESSION_H

/*
 * sessiond session table and wire protocol, version 1 (docs/SEAT_SESSION.md).
 * Pure functions over caller memory; apps/sessiond does the system calls.
 *
 * A session is bound to a kernel session ID. A console session's leader
 * registers itself (SO_PEERCRED supplies pid and uid, getsid() the session),
 * so a name or a claim in the request never identifies it; a graphical
 * session's leader is a child sessiond started for an authenticated user.
 *
 * Client to sessiond (one LF-terminated line, at most SS_LINE bytes, with a
 * secret at most SS_SECRET_LINE; one request per connection):
 *   OKSESS1 CREATE tty=NAME        the peer registers as a session leader
 *   OKSESS1 LIST                   sessions, one per line, then END
 *   OKSESS1 ACTIVATE id=N          give seat0 to session N (root)
 *   OKSESS1 TERMINATE id=N         SIGTERM session N's processes (root)
 *   OKSESS1 STATE                  whether an account exists, what is shown
 *   OKSESS1 USERS                  account names (greeter), then END
 *   OKSESS1 ENROLL user=NAME secret=HEX [locale=en|zh]
 *                                  root and the first user (greeter); the language
 *                                  becomes the system's, unless it has one
 *   OKSESS1 ENROLL_LOGIN user=NAME secret=HEX [locale=en|zh]
 *                                  also starts the user's session, or finishes
 *                                  root-only setup with root's password
 *   OKSESS1 AUTHENTICATE user=NAME secret=HEX   start a graphical session (greeter)
 *   OKSESS1 APPEARANCE id=N look=LSW   lock screen choices (graphical leader)
 *   OKSESS1 LOCK id=N              (the session's user, root)
 *   OKSESS1 UNLOCK id=N secret=HEX (greeter)
 *   OKSESS1 LOGOUT id=N            (the graphical leader, root)
 *   OKSESS1 SHUTDOWN | REBOOT      (root, login greeter, graphical leader)
 *   OKSESS1 FAULT app=ID signal=N (Wayland graphical leader)
 *   OKSESS1 WATCH                  OK, then EVENT lines until either side closes
 * sessiond to client:
 *   OKSESS1 CREATED id=N
 *   OKSESS1 OK
 *   OKSESS1 ERROR code=NAME
 *   OKSESS1 LIST sessions=N active=ID
 *   SESSION id=N uid=U leader=P sid=S tty=NAME seat=0|1
 *   OKSESS1 STATE accounts=unconfigured|ready greeter=0|1 active=N
 *   USER uid=U name=NAME
 *   OKSESS1 EVENT created|locked|unlocked|ended id=N | shutdown
 *     locked may include look=LSW for the greeter only
 *   END
 */

#include "appearance.h"

#include <stddef.h>
#include <stdint.h>

#ifndef SS_PATH
#define SS_PATH "/run/sessiond.sock"
#endif
#define SS_LINE 96u
#define SS_SECRET_LINE 512u

enum
{
    SS_QUERY_MS = 5000,
    SS_SESSIONS = 8,
    SS_CONSOLES_PER_USER = 2,
    SS_TTY = 16,
    SS_NAME = 32,
    SS_SECRET = 128
};

enum ss_kind
{
    SS_INVALID,
    SS_CREATE,
    SS_LIST,
    SS_ACTIVATE,
    SS_TERMINATE,
    SS_STATE,
    SS_USERS,
    SS_ENROLL,
    SS_ENROLL_LOGIN,
    SS_AUTHENTICATE,
    SS_APPEARANCE,
    SS_LOCK,
    SS_UNLOCK,
    SS_LOGOUT,
    SS_SHUTDOWN,
    SS_REBOOT,
    SS_WATCH,
    SS_FAULT,
    SS_CREATED,
    SS_OK,
    SS_ERROR
};

struct ss_message
{
    enum ss_kind kind;
    uint64_t id;
    unsigned signal;
    char text[SS_NAME]; /* tty, account, launcher ID, appearance or error code */
    /* Raw bytes decoded from the line's hex. Whoever parsed the message clears
     * it (and the line) after use. */
    size_t secret_size;
    unsigned char secret[SS_SECRET];
    char locale[3]; /* enrollment: "en", "zh" or empty */
};

enum ss_phase
{
    SS_CONSOLE, /* registered by its leader; sessiond only watches it */
    SS_RUNNING, /* graphical, shown and unlocked */
    SS_LOCKING, /* graphical, the compositor has not confirmed the lock */
    SS_LOCKED,
    SS_UNLOCKING, /* verified, the compositor has not confirmed */
    SS_ENDING     /* graphical, being closed */
};

struct ss_session
{
    uint32_t id; /* 0: free slot */
    uint32_t uid, gid;
    int32_t leader, sid;
    enum ss_phase phase;
    char tty[SS_TTY];
    char name[SS_NAME];      /* a graphical session's account */
    char look[SS_LOOK_SIZE]; /* empty until the leader reports */
};

static inline int ss_can_end(const struct ss_session* graphical, uint32_t uid, int32_t pid, int login)
{
    if (!uid)
    {
        return 1;
    }
    if (!graphical)
    {
        return login;
    }
    return graphical->uid == uid && graphical->leader == pid && graphical->phase != SS_ENDING;
}

struct ss_table
{
    struct ss_session sessions[SS_SESSIONS];
    uint32_t next_id;
};

int ss_parse(const char* line, size_t size, struct ss_message* message);
/* Never encodes a request with a secret: only the greeter sends those. */
size_t ss_encode(const struct ss_message* message, char* out, size_t capacity);
/* The length of the first line in buffer including its LF; 0 when there is
 * none yet; -1 when it is longer than its kind of request allows. */
int ss_line(const char* buffer, size_t used);
/* The account name rule of apps/login/accounts.h. */
int ss_name_valid(const char* name, size_t size);

void ss_init(struct ss_table* table);
/* Reserve the next session number: a graphical session's socket is named by
 * it before its leader exists. */
uint32_t ss_reserve(struct ss_table* table);
/* Returns the new session or 0 (EBUSY at a console limit, EEXIST for a registered sid). */
struct ss_session* ss_create(
    struct ss_table* table,
    uint32_t uid,
    uint32_t gid,
    int32_t leader,
    int32_t sid,
    const char* tty
);
/* The graphical session of a reserved id. Only one exists at a time (EBUSY). */
struct ss_session* ss_create_graphical(
    struct ss_table* table,
    uint32_t id,
    uint32_t uid,
    uint32_t gid,
    int32_t leader,
    const char* name
);
struct ss_session* ss_find(struct ss_table* table, uint32_t id);
struct ss_session* ss_find_sid(struct ss_table* table, int32_t sid);
struct ss_session* ss_find_graphical(struct ss_table* table);
/* Remove a session; returns 1 when no other session of the same uid remains
 * (its runtime directory may then be removed). */
int ss_remove(struct ss_table* table, struct ss_session* session);
unsigned ss_count(const struct ss_table* table);

#endif
