/* Hosted actual-code checks of the seatd broker policy and wire protocol.
 * They never touch a kernel seat lease and are not guest evidence. */
#include "../apps/seat/seat_broker.h"
#include "../apps/seat/seat_protocol.h"

#include <errno.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int has(const struct sb_actions* a, enum sb_action_kind kind, uint32_t id)
{
    for (unsigned i = 0; i < a->count; ++i)
    {
        if (a->items[i].kind == kind && a->items[i].id == id)
        {
            return 1;
        }
    }
    return 0;
}

static uint64_t grant_of(const struct sb_actions* a, enum sb_action_kind kind, uint32_t id)
{
    for (unsigned i = 0; i < a->count; ++i)
    {
        if (a->items[i].kind == kind && a->items[i].id == id)
        {
            return a->items[i].grant;
        }
    }
    assert(!"missing action");
    return 0;
}

static void protocol(void)
{
    static const char* good[] = {
        "OKSEAT1 OPEN\n",
        "OKSEAT1 ACQUIRED grant=1 generation=7\n",
        "OKSEAT1 ACQUIRE-FAILED grant=3 errno=16\n",
        "OKSEAT1 DISABLED grant=18446744073709551615\n",
        "OKSEAT1 STATUS\n",
        "OKSEAT1 SWITCH id=4294967295\n",
        "OKSEAT1 REVOKE\n",
        "OKSEAT1 OPENED id=1\n",
        "OKSEAT1 ENABLE grant=2\n",
        "OKSEAT1 DISABLE grant=2\n",
        "OKSEAT1 OK\n",
        "OKSEAT1 ERROR code=no-client\n",
    };
    static const char* bad[] = {
        "OKSEAT1 OPEN",
        "OKSEAT1 OPEN \n",
        "OKSEAT1  OPEN\n",
        "OKSEAT2 OPEN\n",
        "okseat1 OPEN\n",
        "OKSEAT1 OPEN extra\n",
        "OKSEAT1 ACQUIRED grant=1\n",
        "OKSEAT1 ACQUIRED grant=1 generation=0\n",
        "OKSEAT1 ACQUIRED grant=01 generation=2\n",
        "OKSEAT1 ACQUIRED generation=2 grant=1\n",
        "OKSEAT1 ACQUIRE-FAILED grant=1 errno=0\n",
        "OKSEAT1 ACQUIRE-FAILED grant=1 errno=4096\n",
        "OKSEAT1 DISABLED grant=0\n",
        "OKSEAT1 DISABLED grant=18446744073709551616\n",
        "OKSEAT1 SWITCH id=0\n",
        "OKSEAT1 SWITCH id=4294967296\n",
        "OKSEAT1 SWITCH id=-1\n",
        "OKSEAT1 SWITCH id=1 \n",
        "OKSEAT1 ERROR code=\n",
        "OKSEAT1 ERROR code=Bad\n",
        "OKSEAT1 ERROR code=abcdefghijklmnopqrstuvwxyz\n",
        "OKSEAT1 OPEN\r\n",
        "OKSEAT1 UNKNOWN\n",
    };
    struct sp_message m;
    char out[SP_LINE + 1];
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); ++i)
    {
        assert(sp_parse(good[i], strlen(good[i]), &m) == 0);
        size_t size = sp_encode(&m, out, sizeof(out));
        assert(size == strlen(good[i]) && !memcmp(out, good[i], size)); /* canonical round trip */
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(sp_parse(bad[i], strlen(bad[i]), &m) < 0);
    }
    /* Framing: incomplete, complete, oversized, control bytes. */
    assert(sp_line("OKSEAT1 OP", 10) == 0);
    assert(sp_line("OKSEAT1 OPEN\nX", 14) == 13);
    char big[SP_LINE + 4];
    memset(big, 'A', sizeof(big));
    assert(sp_line(big, sizeof(big)) == -1);
    assert(sp_line("OK\001\n", 4) == -1);
    assert(sp_line("OK\0\n", 4) == -1);
    m = (struct sp_message){.kind = SP_ENABLE, .grant = 0};
    assert(sp_encode(&m, out, sizeof(out)) == 0); /* the encoder refuses what the parser refuses */
    assert(!strcmp(sp_errno_code(EPERM), "permission") && !strcmp(sp_errno_code(ENOENT), "no-client"));
}

static void handover(void)
{
    struct sb_broker b;
    struct sb_actions a = {0};
    sb_init(&b);
    /* The first client gets the seat at once; the second waits. */
    uint32_t one = sb_open(&b, 100, 1000, 1000, 0, &a);
    assert(one && has(&a, SB_SEND_ENABLE, one) && b.active == one);
    uint64_t g1 = grant_of(&a, SB_SEND_ENABLE, one);
    a.count = 0;
    assert(sb_acquired(&b, one, g1, 5, 0) == 0 && sb_find(&b, one)->generation == 5);
    assert(sb_acquired(&b, one, g1 + 1, 5, 0) < 0 && errno == ESTALE); /* stale grant */
    uint32_t two = sb_open(&b, 200, 1001, 1001, 1, &a);
    assert(two && a.count == 0 && sb_find(&b, two)->state == SB_IDLE);
    /* Switch: DISABLE the holder, nothing enabled before it acknowledged. */
    assert(sb_switch(&b, two, 10, &a));
    assert(has(&a, SB_SEND_DISABLE, one) && !has(&a, SB_SEND_ENABLE, two));
    assert(sb_find(&b, one)->state == SB_DISABLING && b.target == two);
    assert(!sb_switch_result(&b, two, g1 + 1));
    assert(sb_switch_result(&b, one, g1) < 0);
    a.count = 0;
    assert(sb_disabled(&b, one, g1 + 7, 20, &a) < 0 && errno == ESTALE && a.count == 0);
    assert(sb_disabled(&b, one, g1, 20, &a) == 0 && has(&a, SB_SEND_ENABLE, two));
    uint64_t g2 = grant_of(&a, SB_SEND_ENABLE, two);
    assert(g2 > g1 && b.active == two && sb_find(&b, one)->state == SB_IDLE && !b.target);
    a.count = 0;
    assert(!sb_switch_result(&b, two, g2));
    assert(sb_acquired(&b, two, g1, 7, 0) < 0 && !sb_switch_result(&b, two, g2));
    assert(sb_acquired(&b, two, g2, 7, 0) == 0 && sb_switch_result(&b, two, g2) == 1);
    assert(sb_switch_result(&b, two, g1) < 0);
    /* The active client answers with the grant it has; an unknown one is refused. */
    assert(sb_switch(&b, two, 30, &a) == g2 && a.count == 0 && b.switches == 1);
    assert(!sb_switch(&b, 999, 30, &a) && errno == ENOENT);
    /* Unresponsive holder: killed at the deadline, seat handed on only once it is gone. */
    assert(sb_switch(&b, one, 100, &a) && has(&a, SB_SEND_DISABLE, two));
    a.count = 0;
    sb_tick(&b, 100 + SB_DISABLE_MS - 1, &a);
    assert(a.count == 0);
    sb_tick(&b, 100 + SB_DISABLE_MS, &a);
    assert(has(&a, SB_KILL, two) && a.items[0].pid == 200 && sb_find(&b, two)->state == SB_KILLING && b.forced == 1);
    assert(!has(&a, SB_SEND_ENABLE, one));
    a.count = 0;
    /* Its socket closes as it dies: still no ENABLE until it is gone. */
    sb_closed(&b, two, 1, 2200, &a);
    assert(a.count == 0 && sb_find(&b, two)->state == SB_KILLING);
    sb_gone(&b, two, 2300, &a);
    assert(has(&a, SB_SEND_ENABLE, one) && b.active == one && !sb_find(&b, two));
    a.count = 0;
    /* REVOKE leaves the seat free, and no auto-enable until a SWITCH. */
    uint64_t g3 = sb_find(&b, one)->grant;
    assert(sb_revoke(&b, 3000, &a) == 0 && has(&a, SB_SEND_DISABLE, one));
    a.count = 0;
    assert(sb_disabled(&b, one, g3, 3100, &a) == 0 && !has(&a, SB_SEND_ENABLE, one) && !b.active);
    a.count = 0;
    uint32_t three = sb_open(&b, 300, 0, 0, 3200, &a);
    assert(three && a.count == 0);
    assert(sb_revoke(&b, 3300, &a) < 0 && errno == ENOENT);
    assert(sb_switch(&b, three, 3400, &a) && has(&a, SB_SEND_ENABLE, three));
    assert(b.switches == 3 && b.revocations == 1);
}

static void departures(void)
{
    struct sb_broker b;
    struct sb_actions a = {0};
    sb_init(&b);
    uint32_t one = sb_open(&b, 10, 0, 0, 0, &a);
    uint32_t two = sb_open(&b, 20, 0, 0, 0, &a);
    uint32_t three = sb_open(&b, 30, 0, 0, 0, &a);
    a.count = 0;
    /* The active client exits: its lease ended with it; the oldest waiting client follows. */
    sb_closed(&b, one, 0, 5, &a);
    assert(has(&a, SB_SEND_ENABLE, two) && b.active == two && !sb_find(&b, one));
    a.count = 0;
    /* An enabled client that only closes its connection is killed (it may hold the lease). */
    sb_closed(&b, two, 1, 6, &a);
    assert(has(&a, SB_KILL, two) && !has(&a, SB_SEND_ENABLE, three));
    a.count = 0;
    /* A killed process that never disappears (an unreaped zombie) is given up on. */
    sb_tick(&b, 6 + SB_EXIT_MS, &a);
    assert(has(&a, SB_SEND_ENABLE, three) && !sb_find(&b, two));
    a.count = 0;
    /* A pending switch target that leaves before the handover is dropped. */
    uint32_t four = sb_open(&b, 40, 0, 0, 10, &a);
    assert(sb_switch(&b, four, 20, &a) && b.target == four);
    uint64_t g = sb_find(&b, three)->grant;
    sb_closed(&b, four, 0, 25, &a);
    assert(sb_switch_result(&b, four, g + 1) < 0);
    a.count = 0;
    assert(sb_disabled(&b, three, g, 30, &a) == 0);
    /* No target and the only idle client is the one that just released: it gets it back. */
    assert(has(&a, SB_SEND_ENABLE, three));
    /* A confirmed client reporting rescue stays suspended until REVOKE. */
    g = sb_find(&b, three)->grant;
    assert(!sb_acquired(&b, three, g, 7, 0));
    assert(sb_acquired(&b, three, g, 0, EACCES) < 0); /* one answer to a grant */
    assert(!sb_revoked(&b, three, g));
    a.count = 0;
    sb_tick(&b, 10000, &a);
    assert(!a.count && b.hold && sb_switch_result(&b, three, g) < 0);
    assert(!sb_revoke(&b, 10001, &a) && has(&a, SB_SEND_DISABLE, three));
    assert(!sb_disabled(&b, three, g, 10002, &a) && !b.active);
    /* Table limit. */
    sb_init(&b);
    for (int i = 0; i < SB_CLIENTS; ++i)
    {
        assert(sb_open(&b, 100 + i, 0, 0, 0, &a));
    }
    assert(!sb_open(&b, 999, 0, 0, 0, &a) && errno == EBUSY);
    assert(!sb_open(&b, 0, 0, 0, 0, &a));
    /* Failed ACQUIRE is recorded, not treated as a lease. */
    sb_init(&b);
    a.count = 0;
    one = sb_open(&b, 7, 0, 0, 0, &a);
    uint64_t g1 = grant_of(&a, SB_SEND_ENABLE, one);
    assert(
        sb_acquired(&b, one, g1, 0, 16) == 0 && sb_find(&b, one)->acquire_error == 16 && !sb_find(&b, one)->generation
    );
    assert(sb_acquired(&b, one, g1, 0, 0) < 0);
}

static void handback(void)
{
    for (int path = 0; path < 5; ++path)
    {
        struct sb_broker b;
        struct sb_actions a = {0};
        sb_init(&b);
        uint32_t oldest = sb_open(&b, 10, 0, 0, 0, &a);
        uint32_t owner = sb_open(&b, 20, 0, 0, 0, &a);
        uint32_t target = sb_open(&b, 30, 0, 0, 0, &a);
        assert(sb_switch(&b, owner, 1, &a));
        assert(!sb_disabled(&b, oldest, 1, 2, &a));
        assert(!sb_acquired(&b, owner, 2, 9, 0));
        assert(sb_switch(&b, target, 3, &a));
        a.count = 0;
        if (path == 4)
        {
            sb_closed(&b, target, 0, 4, &a);
        }
        assert(!sb_disabled(&b, owner, 2, 5, &a));
        if (path == 4)
        {
            assert(b.active == owner);
            continue;
        }
        uint64_t now = 3 + SB_SWITCH_MS;
        if (path != 1)
        {
            assert(!sb_acquired(&b, target, 3, 0, EBUSY));
            now = 6;
        }
        a.count = 0;
        sb_tick(&b, now, &a);
        assert(has(&a, SB_SEND_DISABLE, target) && !has(&a, SB_SEND_ENABLE, owner));
        assert(sb_acquired(&b, target, 3, 10, 0) < 0);
        if (path == 2)
        {
            assert(sb_switch(&b, oldest, now, &a));
        }
        if (path == 3)
        {
            assert(!sb_revoke(&b, now, &a));
        }
        assert(!sb_disabled(&b, target, 3, now + 1, &a));
        assert(b.active == (path == 3 ? 0 : path == 2 ? oldest : owner));
        if (path == 3)
        {
            continue;
        }
        assert(sb_find(&b, b.active)->grant == 4 && !sb_find(&b, b.active)->generation);
        assert(sb_switch_result(&b, target, 3) < 0);
    }
}

/* The client's grant fails at `now`; it releases a millisecond later. */
static void fail_grant(struct sb_broker* b, uint32_t client, uint64_t now, struct sb_actions* a)
{
    uint64_t grant = sb_find(b, client)->grant;
    assert(b->active == client && !sb_acquired(b, client, grant, 0, EBUSY));
    a->count = 0;
    sb_tick(b, now, a);
    assert(a->count == 1 && has(a, SB_SEND_DISABLE, client));
    a->count = 0;
    assert(!sb_disabled(b, client, grant, now + 1, a));
}

static void vacant_seat(void)
{
    enum
    {
        START,
        HANDBACK,
        HOLD,
        SWITCH,
        LEAVE,
        NEWCOMER,
        PATHS
    };

    for (int path = 0; path < PATHS; ++path)
    {
        struct sb_broker b;
        struct sb_actions a = {0};
        sb_init(&b);
        uint32_t client = sb_open(&b, 10, 71, 71, 0, &a);
        if (path == HANDBACK)
        {
            /* It has shown its picture before; another client came and went. */
            assert(!sb_acquired(&b, client, 1, 7, 0));
            uint32_t other = sb_open(&b, 11, 71, 71, 0, &a);
            assert(sb_switch(&b, other, 0, &a) == 2 && !sb_disabled(&b, client, 1, 0, &a));
            sb_closed(&b, other, 0, 0, &a);
        }
        fail_grant(&b, client, 1, &a);
        sb_tick(&b, SB_RETRY_MS, &a);
        assert(!b.active && a.count == 1);
        uint32_t other = 0;
        if (path == HOLD)
        {
            assert(!sb_revoke(&b, SB_RETRY_MS, &a));
        }
        if (path == SWITCH)
        {
            assert(sb_switch(&b, client, SB_RETRY_MS, &a));
            fail_grant(&b, client, SB_RETRY_MS, &a);
        }
        if (path == LEAVE)
        {
            sb_closed(&b, client, 0, SB_RETRY_MS, &a);
        }
        if (path == NEWCOMER)
        {
            other = sb_open(&b, 11, 71, 71, SB_RETRY_MS, &a);
            fail_grant(&b, other, SB_RETRY_MS - 1, &a);
        }
        if (path == HOLD || path == SWITCH || path == LEAVE)
        {
            sb_tick(&b, 60000, &a);
            assert(!b.active);
            continue;
        }
        /* A conflict can outlast several grants. Every client waits its own time. */
        uint64_t now = 1;
        const unsigned delays[] = {1000, 2000, 4000, 8000, 8000};
        for (unsigned i = 0; i < sizeof(delays) / sizeof(delays[0]); ++i)
        {
            assert(sb_find(&b, client)->retry_at == now + delays[i]);
            now += delays[i];
            sb_tick(&b, now - 2, &a);
            if (b.active)
            {
                assert(b.active == other);
                fail_grant(&b, other, now - 2, &a);
            }
            assert(!b.active);
            sb_tick(&b, now, &a);
            fail_grant(&b, client, now, &a);
        }
        /* The first picture ends it, and the next failure starts afresh. */
        now += SB_RETRY_CAP_MS;
        a.count = 0;
        sb_tick(&b, now, &a);
        uint64_t grant = grant_of(&a, SB_SEND_ENABLE, client);
        assert(!sb_acquired(&b, client, grant, 42, 0));
        sb_tick(&b, now + 60000, &a);
        assert(b.active == client && !sb_find(&b, client)->retry_ms);
    }
}

/* A chord is no failure: once a SWITCH has ended the hold, the client waits like any other. */
static void after_hold(void)
{
    struct sb_broker b;
    struct sb_actions a = {0};
    sb_init(&b);
    uint32_t one = sb_open(&b, 10, 71, 71, 0, &a);
    uint32_t two = sb_open(&b, 11, 71, 71, 0, &a);
    assert(!sb_revoked(&b, one, 1) && b.hold);
    assert(sb_switch(&b, two, 1, &a) == 2 && !b.hold);
    assert(!sb_revoked(&b, one, 1) && b.hold && sb_switch_result(&b, two, 2) < 0);
    /* The recovery the documents name: the client may still be releasing. */
    assert(sb_switch(&b, one, 2, &a) == 2 && !sb_disabled(&b, one, 1, 3, &a));
    assert(b.active == one && sb_switch(&b, two, 4, &a) == 3 && !sb_disabled(&b, one, 2, 5, &a));
    sb_closed(&b, two, 0, 6, &a);
    assert(b.active == one);
}

/* A slot is reused; its new client owes nothing to the old one. */
static void reused_slot(void)
{
    struct sb_broker b;
    struct sb_actions a = {0};
    sb_init(&b);
    uint32_t one = sb_open(&b, 10, 71, 71, 0, &a);
    sb_closed(&b, one, 1, 1, &a);
    sb_tick(&b, 1 + SB_EXIT_MS, &a);
    uint32_t two = sb_open(&b, 11, 71, 71, 5000, &a);
    assert(b.clients[0].id == two && b.active == two);
    sb_closed(&b, one, 0, 5001, &a);
    sb_gone(&b, one, 5001, &a);
    assert(sb_acquired(&b, one, 2, 1, 0) < 0 && sb_revoked(&b, one, 2) < 0 && sb_disabled(&b, one, 2, 5001, &a) < 0);
    assert(b.active == two && !b.hold);
}

int main(void)
{
    vacant_seat();
    after_hold();
    reused_slot();
    handback();
    protocol();
    handover();
    departures();
    puts("seat broker policy and protocol controls passed");
    return 0;
}
