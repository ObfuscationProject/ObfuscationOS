#include "idle_clock.h"

#include <assert.h>
#define main seatd_main
#include "../apps/seatd/main.c"
#undef main

static char sent[64];

ssize_t st_receive(int fd, void* bytes, size_t size)
{
    (void)fd;
    (void)bytes;
    (void)size;
    errno = EAGAIN;
    return -1;
}

ssize_t st_send(int fd, const void* bytes, size_t size)
{
    assert(fd == 103 && strlen(sent) + size < sizeof(sent));
    memcpy(sent + strlen(sent), bytes, size);
    return (ssize_t)size;
}

static void rescue_before_presentation(void)
{
    for (int rescue = 0; rescue <= 4; ++rescue)
    {
        struct sb_actions actions = {0};
        sb_init(&broker);
        uint32_t first = sb_open(&broker, 101, 71, 71);
        sb_tick(&broker, 0, &actions);
        assert(!sb_acquired(&broker, first, 1, 8, 0, 0, &actions));
        idle_quiet(wait_timeout(0));
        uint32_t second = sb_open(&broker, 102, 71, 71);
        uint64_t handoff = sb_switch(&broker, second, 2, &actions);
        assert(handoff);
        assert(!sb_disabled(&broker, first, 1, &actions));
        sb_tick(&broker, 3, &actions);
        assert(!sb_find(&broker, second)->generation);
        struct connection c = {.fd = 103, .client = second};
        const char* line = rescue ? "OKSEAT1 REVOKED grant=2\n" : "OKSEAT1 ACQUIRE-FAILED grant=2 errno=13\n";
        struct sp_message m;
        assert(!sp_parse(line, strlen(line), &m));
        char encoded[SP_LINE + 1];
        assert(sp_encode(&m, encoded, sizeof(encoded)) == strlen(line) && !memcmp(encoded, line, strlen(line)));
        --m.grant;
        handle(&c, &m, 4);
        assert(!broker.hold && !sb_find(&broker, second)->acquire_error);
        ++m.grant;
        /* The grant has expired in an earlier pass. */
        if (rescue >= 2)
        {
            sb_tick(&broker, 2 + SB_SWITCH_MS, &actions);
            assert(sb_find(&broker, second)->state == SB_DISABLING);
        }
        uint64_t now = 2 + SB_SWITCH_MS;
        if (rescue == 3)
        {
            assert(sb_switch(&broker, first, now, &actions));
        }
        if (rescue == 4)
        {
            now += SB_DISABLE_MS;
            sb_tick(&broker, now, &actions);
            assert(sb_find(&broker, second)->state == SB_KILLING);
        }
        handle(&c, &m, now);
        assert(broker.hold == !!rescue && sb_switch_result(&broker, handoff) < 0);
        if (rescue == 4)
        {
            sb_gone(&broker, second, &actions);
            sb_tick(&broker, now, &actions);
            assert(!broker.active && broker.hold);
            continue;
        }
        actions.count = 0;
        sb_tick(&broker, 6003, &actions);
        if (rescue == 1)
        {
            assert(!actions.count);
            assert(!sb_revoke(&broker, 6004, &actions));
        }
        assert(!sb_disabled(&broker, second, 2, &actions));
        sb_tick(&broker, 20000, &actions);
        assert(broker.active == (rescue ? 0 : first));
    }
}

int main(void)
{
    rescue_before_presentation();
    /* The reply of a pending SWITCH leaves in the pass that settles it. */
    struct connection* c = &connections[0];
    *c = (struct connection){.fd = 103, .handoff = 1, .deadline = 6000};
    broker.clients[0] = (struct sb_client){.state = SB_IDLE, .id = 1};
    broker.target = 1;
    broker.handoff = 1;
    settle(c, 5999);
    assert(c->fd == 103 && c->handoff && !sent[0]);
    settle(c, 6000);
    assert(c->fd < 0 && !strcmp(sent, "OKSEAT1 ERROR code=timeout\n"));
    /* So does the end of a peer that never asked. */
    *c = (struct connection){.fd = 103, .deadline = 1000};
    settle(c, 999);
    assert(c->fd == 103);
    settle(c, 1000);
    assert(c->fd < 0);
}
