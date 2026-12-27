#include <assert.h>
#define main seatd_main
#include "../apps/seatd/main.c"
#undef main

int main(void)
{
    struct connection c = {.fd = 103, .slot = -1, .target = 1, .deadline = 6000};
    sb_init(&broker);
    broker.active = 0;
    broker.clients[0] = (struct sb_client){.state = SB_ACTIVE, .id = 1, .connected = 1};
    finish_switch(&c, 5999);
    assert(!c.queued && !c.closing);
    broker.clients[0].generation = 2;
    assert(sb_switch_result(&broker, 1, c.grant) == 1);
    finish_switch(&c, 6000);
    assert(c.fd == 103 && c.closing && !c.target && c.queued && !strcmp(c.output, "OKSEAT1 ERROR code=timeout\n"));
    expire_connection(&c, 6050);
    assert(c.fd == 103);
}
