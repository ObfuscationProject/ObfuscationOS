#ifndef OK_SESSION_H
#define OK_SESSION_H

/*
 * sessiond session table and wire protocol, version 1 (docs/SEAT_SESSION.md).
 * Pure functions over caller memory; apps/sessiond does the system calls.
 *
 * A session is bound to a kernel session ID: its leader registers itself
 * (SO_PEERCRED supplies pid and uid, getsid() the session), so a name or a
 * claim in the request never identifies it.
 *
 * Client to sessiond (one LF-terminated line, at most SS_LINE bytes):
 *   OKSESS1 CREATE tty=NAME        the peer registers as a session leader
 *   OKSESS1 LIST                   sessions, one per line, then END
 *   OKSESS1 ACTIVATE id=N          give seat0 to session N (root)
 *   OKSESS1 TERMINATE id=N         SIGTERM session N's processes (root)
 * sessiond to client:
 *   OKSESS1 CREATED id=N
 *   OKSESS1 OK
 *   OKSESS1 ERROR code=NAME
 *   OKSESS1 LIST sessions=N active=ID
 *   SESSION id=N uid=U leader=P sid=S tty=NAME seat=0|1
 *   END
 */

#include <stddef.h>
#include <stdint.h>

#define SS_PATH "/run/sessiond.sock"
#define SS_LINE 96u

enum { SS_SESSIONS = 4, SS_TTY = 16 };

enum ss_kind { SS_INVALID, SS_CREATE, SS_LIST, SS_ACTIVATE, SS_TERMINATE, SS_CREATED, SS_OK, SS_ERROR };

struct ss_message {
    enum ss_kind kind;
    uint64_t id;
    char text[SS_TTY + 8]; /* tty name, or the error code */
};

struct ss_session {
    uint32_t id;      /* 0: free slot */
    uint32_t uid, gid;
    int32_t leader, sid;
    char tty[SS_TTY];
};

struct ss_table {
    struct ss_session sessions[SS_SESSIONS];
    uint32_t next_id, active;
};

int ss_parse(const char *line, size_t size, struct ss_message *message);
size_t ss_encode(const struct ss_message *message, char *out, size_t capacity);

void ss_init(struct ss_table *table);
/* Returns the new session or 0 (EBUSY full, EEXIST the kernel session is already registered). */
struct ss_session *ss_create(struct ss_table *table, uint32_t uid, uint32_t gid, int32_t leader, int32_t sid,
                             const char *tty);
struct ss_session *ss_find(struct ss_table *table, uint32_t id);
struct ss_session *ss_find_sid(struct ss_table *table, int32_t sid);
/* Remove a session; returns 1 when no other session of the same uid remains
 * (its runtime directory may then be removed). */
int ss_remove(struct ss_table *table, struct ss_session *session);
unsigned ss_count(const struct ss_table *table);

#endif
