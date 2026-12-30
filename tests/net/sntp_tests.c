/* A preferred IPv6 host and its sibling are silent. IPv4 replies. */
#include "../../apps/net/net.c"

#include <assert.h>

static int questions;

static int resolve(const char* name, unsigned family, const struct np_address* server, struct net_resolution* r)
{
    assert(!strcmp(name, "clock.example.test") && !family && !server);
    *r = (struct net_resolution){
        .count = 3,
        .addresses = {{6, {32, 1, [15] = 1}}, {6, {32, 1, [15] = 2}}, {4, {192, 0, 2, 100}}}
    };
    return 0;
}

static long exchange(
    const struct np_address* server,
    uint16_t port,
    const uint8_t* request,
    size_t size,
    uint8_t* reply,
    size_t capacity,
    unsigned wait,
    unsigned attempts,
    net_accept_fn accept,
    void* context
)
{
    assert(port == 123 && size == 48 && capacity >= 48 && attempts == 1);
    if (!questions++)
    {
        assert(server->family == 6 && server->bytes[15] == 1 && wait == 250);
        errno = ETIMEDOUT;
        return -1;
    }
    assert(server->family == 4 && wait == 2000);
    memset(reply, 0, 48);
    reply[0] = 0x24;
    reply[1] = 2;
    for (int i = 24; i <= 40; i += 8)
    {
        memcpy(reply + i, request + 40, 8);
    }
    assert(accept(context, reply, 48) == 1);
    return 48;
}

#define net_resolve resolve
#define net_udp_exchange exchange
#define main sntp_main
#include "../../apps/net/sntp.c"
#undef main

int main(void)
{
    char* args[] = {"sntp", "-n", "-a", "2", "clock.example.test"};
    assert(!sntp_main(5, args) && questions == 2);
    return 0;
}
