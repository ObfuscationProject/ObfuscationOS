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
    int automatic,
    struct sb_actions* actions
)
{
    /* The first automatic grant can also follow another holder's exit. */
    if (automatic && !client->grant)
    {
        broker->startup = client->id;
        broker->retry_ms = SB_RETRY_MS;
        for (int slot = 0; slot < SB_CLIENTS; ++slot)
        {
            if (broker->clients[slot].state != SB_FREE && broker->clients[slot].id != client->id)
            {
                broker->startup = 0;
            }
        }
    }
    broker->retry_at = 0;
    client->state = SB_ACTIVE;
    client->grant = ++broker->next_grant;
    client->generation = 0;
    client->acquire_error = 0;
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
    broker->startup = 0;
    client->state = SB_KILLING;
    client->deadline = now + SB_EXIT_MS;
    ++broker->forced;
    push(actions, SB_KILL, client, event);
}

/* A failed grant never wins its own handback. */
static void seat_free(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    broker->active = 0;
    if (broker->hold)
    {
        return;
    }
    struct sb_client* next = sb_find(broker, broker->target);
    broker->target = 0;
    if (next && now < broker->target_deadline)
    {
        enable(broker, next, broker->target_deadline, 0, actions);
        return;
    }
    if (next)
    {
        next->acquire_error = ETIMEDOUT;
    }
    next = sb_find(broker, broker->previous);
    if (!next || next->state != SB_IDLE || next->acquire_error)
    {
        next = 0;
        for (int slot = 0; slot < SB_CLIENTS; ++slot)
        {
            struct sb_client* client = &broker->clients[slot];
            if (client->state == SB_IDLE && !client->acquire_error && (!next || client->id < next->id))
            {
                next = client;
            }
        }
    }
    if (next)
    {
        enable(broker, next, now + SB_SWITCH_MS, 1, actions);
    }
}

/* The holder's process is gone, or given up on. */
static void retire(
    struct sb_broker* broker,
    struct sb_client* client,
    uint64_t now,
    struct sb_actions* actions,
    const char* event
)
{
    push(actions, SB_LOG, client, event);
    memset(client, 0, sizeof(*client));
    seat_free(broker, now, actions);
}

uint32_t sb_open(
    struct sb_broker* broker,
    int32_t pid,
    uint32_t uid,
    uint32_t gid,
    uint64_t now,
    struct sb_actions* actions
)
{
    if (pid <= 0)
    {
        errno = EINVAL;
        return 0;
    }
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        struct sb_client* client = &broker->clients[slot];
        if (client->state != SB_FREE)
        {
            continue;
        }
        broker->startup = 0;
        *client = (struct sb_client){.state = SB_IDLE, .id = ++broker->next_id, .pid = pid, .uid = uid, .gid = gid};
        if (!broker->active && !broker->hold)
        {
            enable(broker, client, now + SB_SWITCH_MS, 1, actions);
        }
        return client->id;
    }
    errno = EBUSY;
    return 0;
}

int sb_acquired(struct sb_broker* broker, uint32_t id, uint64_t grant, uint64_t generation, int error)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state != SB_ACTIVE || client->grant != grant || client->acquire_error
        || (!error && !generation) || error < 0)
    {
        errno = ESTALE;
        return -1;
    }
    if (!error)
    {
        broker->startup = 0;
        broker->previous = id;
    }
    else if (client->generation && error == EACCES)
    {
        /* The rescue chord leaves the console in charge. */
        broker->hold = 1;
        broker->previous = 0;
    }
    client->generation = error ? 0 : generation;
    client->acquire_error = error;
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
    broker->startup = 0;
    broker->hold = 1;
    broker->previous = 0;
    return 0;
}

int sb_disabled(struct sb_broker* broker, uint32_t id, uint64_t grant, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state != SB_DISABLING || client->grant != grant)
    {
        errno = ESTALE;
        return -1;
    }
    client->state = SB_IDLE;
    client->generation = 0;
    push(actions, SB_LOG, client, "released");
    seat_free(broker, now, actions);
    if (id == broker->startup && client->acquire_error && !broker->hold)
    {
        broker->retry_at = now + broker->retry_ms;
        if (broker->retry_ms < SB_RETRY_CAP_MS)
        {
            broker->retry_ms *= 2;
        }
    }
    return 0;
}

void sb_closed(struct sb_broker* broker, uint32_t id, int alive, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state == SB_KILLING)
    {
        return;
    }
    if (id == broker->startup)
    {
        broker->startup = 0;
        broker->retry_at = 0;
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
        retire(broker, client, now, actions, "holder-exited");
    }
}

void sb_gone(struct sb_broker* broker, uint32_t id, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (client && client->state == SB_KILLING)
    {
        retire(broker, client, now, actions, "holder-killed");
    }
}

uint64_t sb_switch(struct sb_broker* broker, uint32_t id, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = sb_find(broker, id);
    if (!client || client->state > SB_ACTIVE)
    {
        errno = ENOENT;
        return 0;
    }
    if (client->state == SB_ACTIVE)
    {
        return client->grant;
    }
    struct sb_client* holder = sb_find(broker, broker->active);
    const uint64_t grant = broker->next_grant + 1;
    broker->startup = 0;
    broker->hold = 0;
    ++broker->switches;
    broker->target = id;
    broker->target_deadline = now + SB_SWITCH_MS;
    if (holder && holder->state == SB_ACTIVE)
    {
        disable(holder, now, actions);
    }
    else if (!holder)
    {
        seat_free(broker, now, actions);
    }
    return grant;
}

int sb_switch_result(struct sb_broker* broker, uint32_t id, uint64_t grant)
{
    const struct sb_client* client = sb_find(broker, id);
    if (client && id == broker->target && grant == broker->next_grant + 1)
    {
        return 0;
    }
    if (!client || client->state != SB_ACTIVE || client->grant != grant || client->acquire_error)
    {
        return -1;
    }
    return client->generation != 0;
}

int sb_revoke(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* holder = sb_find(broker, broker->active);
    if (!holder && !broker->retry_at)
    {
        errno = ENOENT;
        return -1;
    }
    broker->hold = 1;
    broker->previous = 0;
    broker->target = 0;
    broker->startup = 0;
    broker->retry_at = 0;
    ++broker->revocations;
    if (holder && holder->state == SB_ACTIVE)
    {
        disable(holder, now, actions);
    }
    return 0;
}

void sb_tick(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* holder = sb_find(broker, broker->active);
    if (!holder)
    {
        struct sb_client* client = sb_find(broker, broker->startup);
        if (client && broker->retry_at && now >= broker->retry_at)
        {
            enable(broker, client, now + SB_SWITCH_MS, 1, actions);
        }
        return;
    }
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
        retire(broker, holder, now, actions, "exit-unconfirmed");
    }
}
