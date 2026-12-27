#ifndef OK_SEAT_BROKER_H
#define OK_SEAT_BROKER_H

/*
 * seat0 lease broker policy (docs/SEAT_SESSION.md).
 *
 * The kernel lease (/dev/seat0, OK_SEAT_IOC_ACQUIRE) belongs to the process
 * that acquired it; nobody can hand it to another process, and only the
 * holder's RELEASE, its exit or the kernel rescue chord end it. The broker
 * therefore arbitrates which registered client may hold the lease at a time:
 * it ENABLEs one client, which then acquires the lease itself, and before it
 * ENABLEs another it DISABLEs the current one and waits until that client
 * released the lease (it acknowledges DISABLED) or is gone. A client that
 * does not acknowledge within SB_DISABLE_MS is killed: its exit makes the
 * kernel release the lease. The broker never assumes a lease ended before
 * the acknowledgement or the holder's death.
 *
 * Pure state machine: no system calls. The transport (apps/seatd) feeds it
 * events and carries out the actions it returns.
 */

#include "seat_protocol.h"

#include <stdint.h>

enum
{
    SB_CLIENTS = 4,
    SB_DISABLE_MS = 2000, /* a DISABLEd client must acknowledge within this */
    SB_EXIT_MS = 3000,    /* a killed holder must be gone within this */
    SB_RETRY_MS = 1000,
    SB_RETRY_CAP_MS = 8000,
    SB_SWITCH_MS = SB_DISABLE_MS + SB_EXIT_MS + 1000,
    SB_ACTIONS = 8,
};

#define SB_NEVER UINT64_MAX

enum sb_state
{
    SB_FREE,      /* unused slot */
    SB_IDLE,      /* registered, not enabled */
    SB_ACTIVE,    /* enabled: may hold the lease */
    SB_DISABLING, /* DISABLE sent, acknowledgement pending */
    SB_KILLING,   /* SIGKILL sent; the slot stays until the process is gone */
};

enum sb_action_kind
{
    SB_SEND_ENABLE,  /* send "ENABLE grant=G" to the client */
    SB_SEND_DISABLE, /* send "DISABLE grant=G" to the client */
    SB_KILL,         /* kill(pid, SIGKILL) */
    SB_LOG,          /* log an event (text is static) */
};

struct sb_action
{
    enum sb_action_kind kind;
    uint32_t id;
    int32_t pid;
    uint64_t grant;
    const char* event;
};

struct sb_actions
{
    unsigned count;
    struct sb_action items[SB_ACTIONS];
};

struct sb_client
{
    enum sb_state state;
    uint32_t id; /* nonzero, unique for the broker's lifetime */
    int32_t pid; /* SO_PEERCRED at connect */
    uint32_t uid, gid;
    uint64_t handoff;    /* the handoff its grant answers, 0: no SWITCH asked for it */
    uint64_t grant;      /* the ENABLE this client holds or held last */
    uint64_t generation; /* kernel lease generation it reported, 0 if none */
    int acquire_error;   /* errno it reported for a failed ACQUIRE */
    uint64_t deadline;   /* grant, disable or exit deadline in milliseconds */
    unsigned retry_ms;   /* backoff after its last failed grant */
    uint64_t retry_at;   /* no automatic grant before this, SB_NEVER: wait for a SWITCH */
};

/* Clients are named by id throughout. A slot is reused, so a late report or a
 * closing connection could otherwise reach its next occupant. */
struct sb_broker
{
    struct sb_client clients[SB_CLIENTS];
    uint32_t active;   /* the client holding the seat (ACTIVE, DISABLING or KILLING), 0 if none */
    uint32_t target;   /* the client a SWITCH asked for, until its grant */
    uint32_t previous; /* last confirmed client */
    int hold;          /* after REVOKE or the chord: enable nobody until a SWITCH */
    uint64_t handoff;  /* the last one a SWITCH began; never used twice */
    uint64_t target_deadline;
    uint32_t next_id;
    uint64_t next_grant;
    uint64_t enables, switches, revocations, forced;
};

void sb_init(struct sb_broker* broker);

/* The calls below take what has happened; only sb_tick grants the seat, so the
 * caller hands in all that a pass has read before anybody is enabled. */

/* Registration of a connected client. Returns its id, or 0 (EBUSY: table full, ENOSPC: no id left). */
uint32_t sb_open(struct sb_broker* broker, int32_t pid, uint32_t uid, uint32_t gid);
/* The client has shown a picture under the lease of that generation, or it failed with `error`. */
int sb_acquired(
    struct sb_broker* broker,
    uint32_t id,
    uint64_t grant,
    uint64_t generation,
    int error,
    uint64_t now,
    struct sb_actions* actions
);
/* The kernel took the lease, possibly before the first presentation. */
int sb_revoked(struct sb_broker* broker, uint32_t id, uint64_t grant);
/* The client released the lease after DISABLE (grant must match). */
int sb_disabled(struct sb_broker* broker, uint32_t id, uint64_t grant, struct sb_actions* actions);
/* The client's socket closed. alive: its process still exists and may have acted on its grant. */
void sb_closed(struct sb_broker* broker, uint32_t id, int alive, uint64_t now, struct sb_actions* actions);
/* A killed client's process is gone. */
void sb_gone(struct sb_broker* broker, uint32_t id, struct sb_actions* actions);
/* Control: give the seat to client `id`. Returns the handoff that will answer,
 * shared with an earlier SWITCH to the same client that is still under way, or
 * 0 (ENOENT, EALREADY: it has shown its picture, EBUSY: suspended by the chord). */
uint64_t sb_switch(struct sb_broker* broker, uint32_t id, uint64_t now, struct sb_actions* actions);
/* 1 once its client has shown a picture, 0 while pending, -1 after failure, cancellation or supersession. */
int sb_switch_result(const struct sb_broker* broker, uint64_t handoff);
/* Control: take the seat from the active client and keep it free. */
int sb_revoke(struct sb_broker* broker, uint64_t now, struct sb_actions* actions);
/* Time to the next deadline or exit probe, -1 if only input can change the seat. */
int sb_timeout(const struct sb_broker* broker, uint64_t now);
/* Deadlines, then the one place that grants a vacant seat. */
void sb_tick(struct sb_broker* broker, uint64_t now, struct sb_actions* actions);

const char* sb_state_name(enum sb_state state);
struct sb_client* sb_find(struct sb_broker* broker, uint32_t id);

#endif
