#include "seat_broker.h"

#include <errno.h>

#include <string.h>

static void push(
    struct sb_actions* actions,
    enum sb_action_kind kind,
    int slot,
    const struct sb_client* client,
    const char* event
)
{
    /* Every event emits at most four actions; overflow is a broker bug. */
    if (!actions || actions->count >= SB_ACTIONS)
    {
        return;
    }
    actions->items[actions->count++] = (struct sb_action){kind, slot, client->id, client->pid, client->grant, event};
}

static void clear(struct sb_client* client)
{
    memset(client, 0, sizeof(*client));
}

void sb_init(struct sb_broker* broker)
{
    memset(broker, 0, sizeof(*broker));
    broker->active = -1;
    broker->target = -1;
}

int sb_find(const struct sb_broker* broker, uint32_t id)
{
    if (!id)
    {
        return -1;
    }
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        if (broker->clients[slot].state != SB_FREE && broker->clients[slot].id == id)
        {
            return slot;
        }
    }
    return -1;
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

static void enable(struct sb_broker* broker, int slot, uint64_t deadline, int automatic, struct sb_actions* actions)
{
    struct sb_client* client = &broker->clients[slot];
    /* The first automatic grant can also follow another holder's exit. */
    if (automatic && !client->grant)
    {
        broker->startup = client->id;
        broker->retry_ms = SB_RETRY_MS;
        for (int i = 0; i < SB_CLIENTS; ++i)
        {
            if (i != slot && broker->clients[i].state != SB_FREE)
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
    broker->active = slot;
    ++broker->enables;
    push(actions, SB_SEND_ENABLE, slot, &broker->clients[slot], "enable");
}

static void disable(struct sb_broker* broker, int slot, uint64_t now, struct sb_actions* actions)
{
    struct sb_client* client = &broker->clients[slot];
    client->state = SB_DISABLING;
    client->deadline = now + SB_DISABLE_MS;
    push(actions, SB_SEND_DISABLE, slot, &broker->clients[slot], "disable");
}

static void kill_holder(struct sb_broker* broker, int slot, uint64_t now, struct sb_actions* actions, const char* event)
{
    struct sb_client* client = &broker->clients[slot];
    broker->startup = 0;
    client->state = SB_KILLING;
    client->deadline = now + SB_EXIT_MS;
    ++broker->forced;
    push(actions, SB_KILL, slot, &broker->clients[slot], event);
}

static int usable(const struct sb_client* client)
{
    return client->state == SB_IDLE && client->connected;
}

/* A failed grant never wins its own handback. */
static void seat_free(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    int next = -1;
    uint64_t deadline = now + SB_SWITCH_MS;
    broker->active = -1;
    if (broker->hold)
    {
        return;
    }
    if (broker->target >= 0 && now >= broker->target_deadline)
    {
        broker->clients[broker->target].acquire_error = ETIMEDOUT;
    }
    else if (broker->target >= 0 && usable(&broker->clients[broker->target]))
    {
        next = broker->target;
        deadline = broker->target_deadline;
    }
    int automatic = next < 0;
    broker->target = -1;
    int previous = sb_find(broker, broker->previous);
    if (next < 0 && previous >= 0 && usable(&broker->clients[previous]) && !broker->clients[previous].acquire_error)
    {
        next = previous;
    }
    if (next < 0)
    {
        for (int slot = 0; slot < SB_CLIENTS; ++slot)
        {
            if (usable(&broker->clients[slot]) && !broker->clients[slot].acquire_error
                && (next < 0 || broker->clients[slot].id < broker->clients[next].id))
            {
                next = slot;
            }
        }
    }
    if (next >= 0)
    {
        enable(broker, next, deadline, automatic, actions);
    }
}

int sb_open(struct sb_broker* broker, int32_t pid, uint32_t uid, uint32_t gid, uint64_t now, struct sb_actions* actions)
{
    if (pid <= 0)
    {
        errno = EINVAL;
        return -1;
    }
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        struct sb_client* client = &broker->clients[slot];
        if (client->state != SB_FREE)
        {
            continue;
        }
        broker->startup = 0;
        clear(client);
        client->state = SB_IDLE;
        client->id = ++broker->next_id;
        client->pid = pid;
        client->uid = uid;
        client->gid = gid;
        client->connected = 1;
        if (broker->active < 0 && broker->target < 0 && !broker->hold)
        {
            enable(broker, slot, now + SB_SWITCH_MS, 1, actions);
        }
        return slot;
    }
    errno = EBUSY;
    return -1;
}

int sb_acquired(struct sb_broker* broker, int slot, uint64_t grant, uint64_t generation, int error)
{
    if (slot < 0 || slot >= SB_CLIENTS)
    {
        errno = EINVAL;
        return -1;
    }
    struct sb_client* client = &broker->clients[slot];
    if (client->state != SB_ACTIVE || client->grant != grant || client->acquire_error || (!error && !generation)
        || error < 0)
    {
        errno = ESTALE;
        return -1;
    }
    if (!error)
    {
        broker->startup = 0;
        broker->previous = client->id;
        client->deadline = 0;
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

int sb_revoked(struct sb_broker* broker, int slot, uint64_t grant)
{
    if (slot < 0 || slot >= SB_CLIENTS || slot != broker->active)
    {
        errno = ESTALE;
        return -1;
    }
    struct sb_client* client = &broker->clients[slot];
    /* A timeout can advance retirement before the socket is drained. */
    if (client->grant != grant || !client->connected)
    {
        errno = ESTALE;
        return -1;
    }
    client->generation = 0;
    client->acquire_error = EACCES;
    broker->target = -1;
    broker->startup = 0;
    broker->hold = 1;
    broker->previous = 0;
    return 0;
}

int sb_disabled(struct sb_broker* broker, int slot, uint64_t grant, uint64_t now, struct sb_actions* actions)
{
    if (slot < 0 || slot >= SB_CLIENTS)
    {
        errno = EINVAL;
        return -1;
    }
    struct sb_client* client = &broker->clients[slot];
    if (client->state != SB_DISABLING || client->grant != grant)
    {
        errno = ESTALE;
        return -1;
    }
    client->state = SB_IDLE;
    client->deadline = 0;
    client->generation = 0;
    push(actions, SB_LOG, slot, client, "released");
    if (broker->active == slot)
    {
        seat_free(broker, now, actions);
        if (client->id == broker->startup && client->acquire_error && !broker->hold)
        {
            broker->retry_at = now + broker->retry_ms;
            if (broker->retry_ms < SB_RETRY_CAP_MS)
            {
                broker->retry_ms *= 2;
            }
        }
    }
    return 0;
}

void sb_closed(struct sb_broker* broker, int slot, int alive, uint64_t now, struct sb_actions* actions)
{
    if (slot < 0 || slot >= SB_CLIENTS)
    {
        return;
    }
    struct sb_client* client = &broker->clients[slot];
    if (client->id == broker->startup)
    {
        broker->startup = 0;
        broker->retry_at = 0;
    }
    client->connected = 0;
    switch (client->state)
    {
        case SB_FREE:
        case SB_KILLING:
            return;
        case SB_IDLE:
            if (broker->target == slot)
            {
                broker->target = -1;
            }
            clear(client);
            return;
        case SB_ACTIVE:
        case SB_DISABLING:
            /* An enabled client that drops the broker may still hold the lease. */
            if (alive)
            {
                kill_holder(broker, slot, now, actions, "forced-revoke-disconnected");
                return;
            }
            push(actions, SB_LOG, slot, &broker->clients[slot], "holder-exited");
            clear(client);
            if (broker->active == slot)
            {
                seat_free(broker, now, actions);
            }
            return;
    }
}

void sb_gone(struct sb_broker* broker, int slot, uint64_t now, struct sb_actions* actions)
{
    if (slot < 0 || slot >= SB_CLIENTS || broker->clients[slot].state != SB_KILLING)
    {
        return;
    }
    push(actions, SB_LOG, slot, &broker->clients[slot], "holder-killed");
    clear(&broker->clients[slot]);
    if (broker->active == slot)
    {
        seat_free(broker, now, actions);
    }
}

int sb_switch(struct sb_broker* broker, uint32_t id, uint64_t now, struct sb_actions* actions, int* error)
{
    int slot = sb_find(broker, id);
    if (slot < 0 || !broker->clients[slot].connected
        || (broker->clients[slot].state != SB_IDLE && broker->clients[slot].state != SB_ACTIVE))
    {
        *error = ENOENT;
        return -1;
    }
    if (slot == broker->active && broker->clients[slot].state == SB_ACTIVE)
    {
        *error = EALREADY;
        return -1;
    }
    broker->startup = 0;
    broker->hold = 0;
    ++broker->switches;
    if (broker->active < 0)
    {
        broker->target = -1;
        enable(broker, slot, now + SB_SWITCH_MS, 0, actions);
        return 0;
    }
    broker->target = slot;
    broker->target_deadline = now + SB_SWITCH_MS;
    if (broker->clients[broker->active].state == SB_ACTIVE)
    {
        disable(broker, broker->active, now, actions);
    }
    return 0;
}

int sb_switch_result(const struct sb_broker* broker, uint32_t id, uint64_t grant)
{
    int slot = sb_find(broker, id);
    if (slot < 0 || !broker->clients[slot].connected)
    {
        return -1;
    }
    const struct sb_client* client = &broker->clients[slot];
    if (slot == broker->target && grant == broker->next_grant + 1)
    {
        return 0;
    }
    if (slot != broker->active || client->state != SB_ACTIVE || client->grant != grant || client->acquire_error)
    {
        return -1;
    }
    return client->generation != 0;
}

int sb_revoke(struct sb_broker* broker, uint64_t now, struct sb_actions* actions, int* error)
{
    if (broker->active < 0 && !broker->retry_at)
    {
        *error = ENOENT;
        return -1;
    }
    broker->hold = 1;
    broker->previous = 0;
    broker->target = -1;
    broker->startup = 0;
    broker->retry_at = 0;
    ++broker->revocations;
    if (broker->active >= 0 && broker->clients[broker->active].state == SB_ACTIVE)
    {
        disable(broker, broker->active, now, actions);
    }
    return 0;
}

void sb_tick(struct sb_broker* broker, uint64_t now, struct sb_actions* actions)
{
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        struct sb_client* client = &broker->clients[slot];
        if (broker->retry_at && now >= broker->retry_at && client->id == broker->startup && usable(client)
            && !broker->hold && broker->target < 0 && broker->active < 0)
        {
            enable(broker, slot, now + SB_SWITCH_MS, 1, actions);
        }
        else if (
            client->state == SB_ACTIVE && !client->generation && !broker->hold
            && (client->acquire_error || now >= client->deadline)
        )
        {
            if (!client->acquire_error)
            {
                client->acquire_error = ETIMEDOUT;
            }
            disable(broker, slot, now, actions);
        }
        else if (client->state == SB_DISABLING && now >= client->deadline)
        {
            kill_holder(broker, slot, now, actions, "forced-revoke-timeout");
        }
        else if (client->state == SB_KILLING && now >= client->deadline)
        {
            /* The process did not disappear (it may be an unreaped zombie,
             * whose lease the kernel already ended). Hand the seat on; the
             * next holder's ACQUIRE reports EBUSY if the lease is still held. */
            push(actions, SB_LOG, slot, &broker->clients[slot], "exit-unconfirmed");
            clear(client);
            if (broker->active == slot)
            {
                seat_free(broker, now, actions);
            }
        }
    }
}
