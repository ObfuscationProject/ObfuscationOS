#include "seat_broker.h"

#include <errno.h>

#include <string.h>

static void push(
    struct sb_actions* actions,
    enum sb_action_kind kind,
    const struct sb_client* client,
    const char* event
)
{
    /* Every event emits at most four actions; overflow is a broker bug. */
    if (!actions || actions->count >= SB_ACTIONS)
    {
        return;
    }
    actions->items[actions->count++] = (struct sb_action){kind, client->id, client->pid, client->grant, event};
}

void sb_init(struct sb_broker* broker)
{
    memset(broker, 0, sizeof(*broker));
}

struct sb_client* sb_find(struct sb_broker* broker, uint32_t id)
{
    for (int slot = 0; id && slot < SB_CLIENTS; ++slot)
    {
        if (broker->clients[slot].id == id)
        {
            return &broker->clients[slot];
        }
    }
    return 0;
}

const char* sb_state_name(enum sb_state state)
{
    switch (state)
    {
        case SB_FREE:
            return "free";
        case SB_IDLE:
            return "idle";
        case SB_ACTIVE:
            return "active";
        case SB_DISABLING:
            return "disabling";
        case SB_KILLING:
            return "killing";
    }
    return "invalid";
}

static void enable(
    struct sb_broker* broker,
    struct sb_client* client,
    uint64_t deadline,
    uint64_t handoff,
    struct sb_actions* actions
)
{
    client->state = SB_ACTIVE;
    client->grant = ++broker->next_grant;
    client->handoff = handoff;
    client->acquire_error = 0;
    client->retry_at = 0;
    client->deadline = deadline;
    broker->active = client->id;
    ++broker->enables;
    push(actions, SB_SEND_ENABLE, client, "enable");
}

static void disable(struct sb_client* client, uint64_t now, struct sb_actions* actions)
{
    client->state = SB_DISABLING;
    client->deadline = now + SB_DISABLE_MS;
    push(actions, SB_SEND_DISABLE, client, "disable");
}

static void kill_holder(
    struct sb_broker* broker,
    struct sb_client* client,
    uint64_t now,
    struct sb_actions* actions,
    const char* event
)
{
    client->state = SB_KILLING;
    client->deadline = now + SB_EXIT_MS;
    ++broker->forced;
    push(actions, SB_KILL, client, event);
}

/* Who gets a vacant seat at that time: the last confirmed client, else the oldest. */
static struct sb_client* waiting(struct sb_broker* broker, uint64_t now)
{
    struct sb_client* oldest = 0;
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        struct sb_client* client = &broker->clients[slot];
        if (client->state != SB_IDLE || now < client->retry_at)
        {
            continue;
        }
        if (client->id == broker->previous)
        {
            return client;
        }
        if (!oldest || client->id < oldest->id)
        {
            oldest = client;
        }
    }
    return oldest;
}

/* The one place that grants a vacant seat, whatever left it vacant. */
static void grant_vacant(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    if (broker->active || broker->hold)
    {
        return;
    }
    struct sb_client* next = sb_find(broker, broker->target);
    broker->target = 0;
    if (next && now < broker->target_deadline)
    {
        enable(broker, next, broker->target_deadline, broker->handoff, actions);
        return;
    }
    if (next)
    {
        next->acquire_error = ETIMEDOUT;
        next->retry_at = SB_NEVER;
    }
    next = waiting(broker, now);
    if (next)
    {
        enable(broker, next, now + SB_SWITCH_MS, 0, actions);
    }
}

/* The holder's process is gone, or given up on. */
static void retire(struct sb_broker* broker, struct sb_client* client, struct sb_actions* actions, const char* event)
{
    push(actions, SB_LOG, client, event);
    memset(client, 0, sizeof(*client));
    broker->active = 0;
}

uint32_t sb_open(struct sb_broker* broker, int32_t pid, uint32_t uid, uint32_t gid)
{
    if (pid <= 0)
    {
        errno = EINVAL;
        return 0;
    }
    if (broker->next_id == UINT32_MAX)
    {
        errno = ENOSPC;
        return 0;
    }
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        struct sb_client* client = &broker->clients[slot];
        if (client->state != SB_FREE)
        {
            continue;
        }
        *client = (struct sb_client){.state = SB_IDLE, .id = ++broker->next_id, .pid = pid, .uid = uid, .gid = gid};
        return client->id;
    }
    errno = EBUSY;
    return 0;
}

int sb_acquired(struct sb_broker* broker, uint32_t id, uint64_t grant, uint64_t generation, int error)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state != SB_ACTIVE || client->grant != grant || client->generation || client->acquire_error
        || (!error && !generation) || error < 0)
    {
        errno = ESTALE;
        return -1;
    }
    client->acquire_error = error;
    if (!error)
    {
        client->generation = generation;
        client->retry_ms = 0;
        broker->previous = id;
    }
    return 0;
}

int sb_revoked(struct sb_broker* broker, uint32_t id, uint64_t grant)
{
    struct sb_client* client = sb_find(broker, id);
    /* The chord can beat every step of the retirement. */
    if (!client || client->state < SB_ACTIVE || client->grant != grant)
    {
        errno = ESTALE;
        return -1;
    }
    client->generation = 0;
    client->acquire_error = EACCES;
    broker->target = 0;
    broker->hold = 1;
    broker->previous = 0;
    return 0;
}

int sb_disabled(struct sb_broker* broker, uint32_t id, uint64_t grant, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state != SB_DISABLING || client->grant != grant)
    {
        errno = ESTALE;
        return -1;
    }
    client->state = SB_IDLE;
    client->generation = 0;
    broker->active = 0;
    push(actions, SB_LOG, client, "released");
    return 0;
}

void sb_closed(struct sb_broker* broker, uint32_t id, int alive, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state == SB_KILLING)
    {
        return;
    }
    if (broker->target == id)
    {
        broker->target = 0;
    }
    if (client->state == SB_IDLE)
    {
        memset(client, 0, sizeof(*client));
    }
    else if (alive)
    {
        /* An enabled client that drops the broker may still hold the lease. */
        kill_holder(broker, client, now, actions, "forced-revoke-disconnected");
    }
    else
    {
        retire(broker, client, actions, "holder-exited");
    }
}

void sb_gone(struct sb_broker* broker, uint32_t id, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (client && client->state == SB_KILLING)
    {
        retire(broker, client, actions, "holder-killed");
    }
}

uint64_t sb_switch(struct sb_broker* broker, uint32_t id, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state == SB_KILLING)
    {
        errno = ENOENT;
        return 0;
    }
    if (client->state == SB_ACTIVE)
    {
        if (client->generation || client->acquire_error)
        {
            errno = client->generation ? EALREADY : EBUSY;
            return 0;
        }
        /* It is no automatic grant any more. */
        client->handoff = client->handoff ? client->handoff : ++broker->handoff;
        return client->handoff;
    }
    struct sb_client* holder = sb_find(broker, broker->active);
    broker->hold = 0;
    ++broker->switches;
    broker->handoff += broker->target != id;
    broker->target = id;
    broker->target_deadline = now + SB_SWITCH_MS;
    if (holder && holder->state == SB_ACTIVE)
    {
        disable(holder, now, actions);
    }
    return broker->handoff;
}

int sb_switch_result(const struct sb_broker* broker, uint64_t handoff)
{
    if (broker->target && handoff == broker->handoff)
    {
        return 0;
    }
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        const struct sb_client* client = &broker->clients[slot];
        if (client->state == SB_ACTIVE && client->handoff == handoff && !client->acquire_error)
        {
            return client->generation != 0;
        }
    }
    return -1;
}

int sb_revoke(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* holder = sb_find(broker, broker->active);
    if (!holder && !broker->target && (broker->hold || !waiting(broker, SB_NEVER - 1)))
    {
        errno = ENOENT;
        return -1;
    }
    broker->hold = 1;
    broker->previous = 0;
    broker->target = 0;
    ++broker->revocations;
    if (holder && holder->state == SB_ACTIVE)
    {
        disable(holder, now, actions);
    }
    return 0;
}

/* What the holder's deadline means. */
static void check_holder(struct sb_broker* broker, struct sb_client* holder, uint64_t now, struct sb_actions* actions)
{
    if (holder->state == SB_ACTIVE)
    {
        /* A confirmed grant has no end, and neither has one suspended by the chord. */
        if (holder->generation || broker->hold || (!holder->acquire_error && now < holder->deadline))
        {
            return;
        }
        if (!holder->acquire_error)
        {
            holder->acquire_error = ETIMEDOUT;
        }
        if (holder->retry_ms < SB_RETRY_CAP_MS)
        {
            holder->retry_ms = holder->retry_ms ? 2 * holder->retry_ms : SB_RETRY_MS;
        }
        holder->retry_at = holder->handoff ? SB_NEVER : now + holder->retry_ms;
        disable(holder, now, actions);
    }
    else if (now < holder->deadline)
    {
        return;
    }
    else if (holder->state == SB_DISABLING)
    {
        kill_holder(broker, holder, now, actions, "forced-revoke-timeout");
    }
    else
    {
        /* The process did not disappear (it may be an unreaped zombie, whose
         * lease the kernel already ended). Hand the seat on; the next
         * holder's ACQUIRE reports EBUSY if the lease is still held. */
        retire(broker, holder, actions, "exit-unconfirmed");
    }
}

void sb_tick(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* holder = sb_find(broker, broker->active);
    if (holder)
    {
        check_holder(broker, holder, now, actions);
    }
    grant_vacant(broker, now, actions);
}
