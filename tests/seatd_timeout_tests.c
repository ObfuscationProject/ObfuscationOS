#include <assert.h>
#define main seatd_main
#include "../apps/seatd/main.c"
#undef main

static void rescue_before_presentation(void)
{
    for (int rescue = 0; rescue <= 4; ++rescue)
    {
        struct sb_actions actions = {0};
        sb_init(&broker);
        uint32_t first = sb_open(&broker, 101, 71, 71, 0, &actions);
        assert(!sb_acquired(&broker, first, 1, 8, 0));
        uint32_t second = sb_open(&broker, 102, 71, 71, 1, &actions);
        assert(sb_switch(&broker, second, 2, &actions));
        assert(!sb_disabled(&broker, first, 1, 3, &actions));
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
        /* seatd ticks before reading reports from the same poll. */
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
        assert(broker.hold == !!rescue && sb_switch_result(&broker, second, 2) < 0);
        if (rescue == 4)
        {
            sb_gone(&broker, second, now, &actions);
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
        assert(!sb_disabled(&broker, second, 2, 6005, &actions));
        sb_tick(&broker, 20000, &actions);
        assert(broker.active == (rescue ? 0 : first));
    }
}

int main(void)
{
    rescue_before_presentation();
    struct connection c = {.fd = 103, .target = 1, .deadline = 6000};
    expire_connection(&c, 5999);
    assert(!c.queued && !c.closing);
    expire_connection(&c, 6000);
    assert(c.fd == 103 && c.closing && !c.target && c.queued && !strcmp(c.output, "OKSEAT1 ERROR code=timeout\n"));
    expire_connection(&c, 6050);
    assert(c.fd == 103);
}
