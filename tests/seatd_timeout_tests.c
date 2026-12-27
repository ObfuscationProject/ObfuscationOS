#include <assert.h>
#define main seatd_main
#include "../apps/seatd/main.c"
#undef main

int main(void)
{
    struct connection c = {.fd = 103, .slot = -1, .target = 1, .deadline = 6000};
    expire_connection(&c, 5999);
    assert(!c.queued && !c.closing);
    expire_connection(&c, 6000);
    assert(c.fd == 103 && c.closing && !c.target && c.queued && !strcmp(c.output, "OKSEAT1 ERROR code=timeout\n"));
    expire_connection(&c, 6050);
    assert(c.fd == 103);
}
