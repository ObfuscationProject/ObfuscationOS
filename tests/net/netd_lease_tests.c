/* Drive the daemon through acquisition, two same-address renewals and a NAK. */
#include "../../apps/net/net.c"
#include "../../apps/net/netcfg.h"

#include <assert.h>
#include <stdlib.h>

static struct netcfg_view view = {.up = 1, .have_mac = 1, .mac = {2, 1, 2, 3, 4, 5}};
static struct np_dhcp_message request;
static unsigned sent, received, writes, gateway;
static uint64_t now;
static char state[NET_FILE_MAX], resolver[1024];

static int tick(uint64_t* time)
{
    *time = now;
    return 0;
}

static int wait_reply(struct pollfd* fd, nfds_t count, int timeout)
{
    assert(count == 1 && fd->fd == 99 && sent <= 5);
    if (sent > received)
    {
        return 1;
    }
    assert(timeout > 0);
    now += (unsigned)timeout;
    return 0;
}

static ssize_t transmit(const void* data, size_t size)
{
    assert(!np_dhcp_parse(data, size, &request));
    ++sent;
    return (ssize_t)size;
}

static ssize_t reply(int fd, void* data, size_t size, int flags)
{
    assert(fd == 99 && !flags && ++received == sent);
    struct np_dhcp_message m = {
        .type = sent == 1   ? NP_DHCP_OFFER
                : sent == 5 ? NP_DHCP_NAK
                            : NP_DHCP_ACK,
        .xid = request.xid,
        .yiaddr = {192, 0, 2, 50},
        .has_server_id = 1,
        .server_id = {192, 0, 2, 1},
        .has_lease = 1,
        .lease_s = 120,
        .has_mask = 1,
        .mask = {255, 255, 255, 0},
        .router_count = 1,
        .routers = {{192, 0, 2, 1}},
        .dns_count = 1,
        .dns = {{192, 0, 2, 2}},
        .ntp_count = 1,
        .ntp = {{192, 0, 2, 3}},
        .domain = "old.test"
    };
    memcpy(m.chaddr, request.chaddr, 6);
    if (sent == 3)
    {
        m.routers[0][3] = 4;
        m.dns[0][3] = 5;
        m.ntp[0][3] = 6;
        m.lease_s = 240;
        strcpy(m.domain, "new.test");
    }
    if (sent == 4)
    {
        assert(gateway == 4 && strstr(state, "gateway 192.0.2.4") && strstr(state, "lease 240"));
        assert(strstr(state, "ntp 192.0.2.6") && strstr(resolver, "nameserver 192.0.2.5"));
        assert(strstr(resolver, "search new.test") && !strstr(resolver, "old.test"));
        m.router_count = m.ntp_count = 0;
    }
    if (sent == 5)
    {
        assert(!gateway && !strstr(state, "gateway ") && !strstr(state, "ntp "));
    }
    return np_dhcp_build_reply(&m, data, size);
}

static int retry(void)
{
    assert(received == 5 && !view.have_address && writes == 8);
    assert(strstr(state, "method none") && !strstr(state, "192.0.2.") && !strstr(state, "domain "));
    assert(!strstr(resolver, "search ") && !strstr(resolver, "nameserver "));
    exit(0);
}

static int save_file(const char* path, const char* bytes, size_t size)
{
    char* out = !strcmp(path, NET_STATE_PATH) ? state : resolver;
    assert(size < (out == state ? sizeof(state) : sizeof(resolver)));
    memcpy(out, bytes, size);
    out[size] = 0;
    ++writes;
    return 0;
}

static int route(int add, const uint8_t* address)
{
    if (add)
    {
        assert(!gateway || gateway == address[3]);
        gateway = address[3];
    }
    else
    {
        assert(gateway == address[3]);
        gateway = 0;
    }
    return 0;
}

static int configure(const uint8_t* address, unsigned prefix)
{
    assert(!view.have_address);
    view.have_address = 1;
    memcpy(view.address, address, 4);
    view.prefix = prefix;
    return 0;
}

#define netcfg_read(name, out) ((void)(name), *(out) = view, 0)
#define netcfg_set_address(name, address, prefix, step) configure(address, prefix)
#define netcfg_set_up(name, up) 0
#define netcfg_clear_address(name) (view.have_address = 0)
#define netcfg_route(add, dst, prefix, address, metric, name) ((void)(dst), route(add, address))
#define net_write_file save_file
#define mkdir(path, mode) 0
#define symlink(target, path) 0
#define socket(domain, type, protocol) 99
#define net_set_nonblocking(fd) 0
#define setsockopt(fd, level, option, value, size) ((void)(value), 0)
#define bind(fd, address, size) 0
#define sendto(fd, data, size, flags, address, length) transmit(data, size)
#define recv reply
#define poll wait_reply
#define nanosleep(pause, left) ((void)(pause), retry())
#define net_clock_ms tick
#define net_now_ms() now_ms()

static uint64_t now_ms(void)
{
    return now;
}

#define main netd_main
#include "../../apps/net/netd.c"
#undef main

int main(int argc, char** argv)
{
    return netd_main(argc, argv);
}
