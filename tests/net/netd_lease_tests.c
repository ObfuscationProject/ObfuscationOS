/* Drive the daemon through acquisition, two same-address renewals and a NAK. */
#include "../../apps/net/net.c"
#include "../../apps/net/netcfg.h"
#include "../idle_clock.h"

#include <assert.h>
#include <stdlib.h>

static struct netcfg_view view = {.up = 1, .running = 1, .have_mac = 1, .mac = {2, 1, 2, 3, 4, 5}};
static struct np_dhcp_message request;
static unsigned sent, received, writes, gateway, probes, installed, down;
static int retry(void);
static uint64_t now;
static char state[NET_FILE_MAX], resolver[1024];

/* Scenes: one server or cable that misbehaves, over a simulated minute or more. */
static const char* scene;
static unsigned discovers, assigned, host_route, last_type;
static uint64_t discover_at, request_at;
static struct idle_clock idle;
static int snapshots;

static int is(const char* name)
{
    return !strcmp(scene, name);
}

static void finish(void)
{
    const int leased = strstr(state, "address 192.0.2.50/") != NULL;
    if (is("bad-router") || is("bad-route"))
    {
        assert(leased && assigned == 1 && discovers == 1 && strstr(state, "applied yes"));
        assert(strstr(resolver, "nameserver 192.0.2.2") && !strstr(state, "route "));
        assert((strstr(state, "gateway 192.0.2.1\n") != NULL) == is("bad-route"));
    }
    else if (is("refused") || is("ignored"))
    {
        assert(strstr(state, "method static") && strstr(state, "address 192.0.2.9/24") && assigned == 1);
        assert(strstr(state, "refused attempts=3") && sent <= 12);
    }
    else if (is("host"))
    {
        assert(leased && strstr(state, "address 192.0.2.50/32\n") && host_route && gateway == 1);
    }
    else if (is("static"))
    {
        assert(assigned == 2 && strstr(state, "applied yes") && !sent);
    }
    exit(0);
}

static void cable(void)
{
    if (is("boot"))
    {
        /* Plugged in well after the retry pauses have grown. */
        view.running = now >= 100000;
        if (now >= 104000)
        {
            assert(discover_at >= 100000 && discover_at <= 102000 && strstr(state, "address 192.0.2.50/24"));
            exit(0);
        }
        return;
    }
    if (!is("replug"))
    {
        return;
    }
    view.running = !((now >= 10000 && now < 20000) || (now >= 40000 && now < 50000));
    if ((now >= 12000 && now < 20000) || (now >= 42000 && now < 50000))
    {
        assert(strstr(state, "link unplugged") && strstr(state, "address 192.0.2.50/24") && discovers == 1);
    }
    if (now >= 22000 && now < 40000)
    {
        /* The same network: the lease is confirmed and its name server renewed. */
        assert(request_at >= 20000 && request_at <= 21000 && discovers == 1 && assigned == 1);
        assert(strstr(state, "link up") && strstr(resolver, "nameserver 192.0.2.7"));
    }
    if (now >= 53000)
    {
        /* Another network: refused, then a new lease without a pause. */
        assert(discovers == 2 && discover_at <= 51000 && assigned == 2 && strstr(state, "link up"));
        exit(0);
    }
}

static int scene_wait(struct pollfd* fd, nfds_t count, int timeout)
{
    if (is("idle") || is("watch"))
    {
        assert(count == (is("watch") ? 3u : 0u));
        if (idle.elapsed == IDLE_MS)
        {
            assert(idle.wakes == (is("watch") ? 120 : 600));
            assert(snapshots == 121 && assigned == 1 && !sent);
            exit(0);
        }
        assert(idle_wait(&idle, timeout));
        now = (unsigned)idle.elapsed;
        return 0;
    }
    cable();
    if (now >= 120000)
    {
        finish();
    }
    if (count && fd->fd == 99 && sent > received && view.running)
    {
        if (!is("ignored") || last_type == NP_DHCP_DISCOVER)
        {
            return 1;
        }
    }
    received = sent;
    assert(timeout >= 0);
    now += (unsigned)timeout;
    return 0;
}

static void scene_answer(struct np_dhcp_message* m)
{
    m->type = request.type == NP_DHCP_DISCOVER ? NP_DHCP_OFFER : NP_DHCP_ACK;
    m->lease_s = 86400;
    if (is("bad-router"))
    {
        m->router_count = 3;
        memcpy(m->routers, (uint8_t[3][4]){{0}, {192, 0, 2, 50}, {10, 0, 0, 1}}, 12);
    }
    if (is("bad-route"))
    {
        m->route_count = 2;
        m->routes[0] = (struct np_dhcp_route){.gateway = {192, 0, 2, 1}};
        m->routes[1] = (struct np_dhcp_route){.prefix = 8, .destination = {10}, .gateway = {172, 16, 0, 1}};
    }
    if (is("host"))
    {
        memset(m->mask, 255, 4);
    }
    if (request.type != NP_DHCP_REQUEST)
    {
        return;
    }
    const int confirms = request.has_requested && !request.has_server_id;
    if (is("refused") || (confirms && now >= 50000))
    {
        m->type = NP_DHCP_NAK;
    }
    if (confirms)
    {
        assert(is("replug") && request.requested[3] == 50 && !request.ciaddr[0]);
        request_at = now;
        m->dns[0][3] = 7;
    }
}

/* The kernel's answers: ok/user/linux_interface_ioctl.hpp. */
static int scene_route(int add, const uint8_t* dst, unsigned prefix, const uint8_t* via)
{
    if (!add)
    {
        return 0;
    }
    if (!via)
    {
        assert(prefix == 32 && dst[3] == 1);
        host_route = 1;
        return 0;
    }
    if (!via[0] || !memcmp(via, view.address, 4))
    {
        errno = EINVAL;
        return -1;
    }
    if (memcmp(via, view.address, 3) || (view.prefix == 32 && !host_route))
    {
        errno = ENETUNREACH;
        return -1;
    }
    if (!prefix)
    {
        gateway = via[3];
    }
    return 0;
}

static int tick(uint64_t* time)
{
    *time = now;
    return 0;
}

static int wait_reply(struct pollfd* fd, nfds_t count, int timeout)
{
    if (scene)
    {
        return scene_wait(fd, count, timeout);
    }
    if (!count)
    {
        if (!view.up && !down)
        {
            assert(timeout == 1000 && !sent && strstr(state, "link down") && !strstr(resolver, "nameserver "));
            now += 1000;
            if (now >= 4000)
            {
                exit(0);
            }
            return 0;
        }
        if (received == 5)
        {
            return retry();
        }
        assert(timeout == 200 && !view.have_address);
        now += 200;
        return 0;
    }
    assert(count == 1 && fd->fd == 99 && sent <= 5);
    if (sent == 2 && received == 2 && !down && now >= 2000)
    {
        down = 1;
        view.up = 0;
    }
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
    last_type = request.type;
    if (request.type == NP_DHCP_DISCOVER)
    {
        ++discovers;
        discover_at = now;
    }
    return (ssize_t)size;
}

static ssize_t reply(int fd, void* data, size_t size, int flags, struct sockaddr* peer, socklen_t* length)
{
    *(struct sockaddr_in*)peer = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(67)};
    *length = sizeof(struct sockaddr_in);
    assert(fd == 99 && !flags && (scene ? (received = sent) : ++received) == sent);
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
    if (scene)
    {
        scene_answer(&m);
        return np_dhcp_build_reply(&m, data, size);
    }
    if (sent == 2)
    {
        m.route_count = 2;
        m.routes[0] = (struct np_dhcp_route){.gateway = {192, 0, 2, 1}};
        m.routes[1] = (struct np_dhcp_route){.prefix = 17, .destination = {198, 51, 255}, .gateway = {192, 0, 2, 1}};
        m.routers[0][3] = 99;
    }
    if (sent == 3)
    {
        assert(strstr(state, "route 198.51.128.0/17 via 192.0.2.1") && installed && gateway == 1);
        m.routers[0][3] = 4;
        m.dns[0][3] = 5;
        m.ntp[0][3] = 6;
        m.lease_s = 240;
        strcpy(m.domain, "new.test");
    }
    if (sent == 4)
    {
        assert(!installed && !strstr(state, "route "));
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
    assert(received == 5 && !view.have_address && writes >= 8 && down == 2);
    assert(strstr(state, "method none") && !strstr(state, "192.0.2.") && !strstr(state, "domain "));
    assert(!strstr(resolver, "search ") && !strstr(resolver, "nameserver "));
    exit(0);
}

static int save_file(const char* path, const char* bytes, size_t size)
{
    assert(!strcmp(path, NET_STATE_PATH) || !strcmp(path, NET_STATE_DIR "/lease.conf"));
    char* out = !strcmp(path, NET_STATE_PATH) ? state : resolver;
    assert(size < (out == state ? sizeof(state) : sizeof(resolver)));
    memcpy(out, bytes, size);
    out[size] = 0;
    ++writes;
    return 0;
}

static int route(int add, const uint8_t* dst, unsigned prefix, const uint8_t* address)
{
    if (scene)
    {
        return scene_route(add, dst, prefix, address);
    }
    if (prefix)
    {
        assert(prefix == 17 && dst[2] == 128 && address && address[3] == 1);
        installed = (unsigned)add;
        return 0;
    }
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
    ++assigned;
    if (scene && is("static") && assigned == 1)
    {
        errno = ENOMEM;
        return -1;
    }
    assert(!view.have_address && (scene || probes >= 3));
    view.have_address = 1;
    memcpy(view.address, address, 4);
    view.prefix = prefix;
    return 0;
}

static int read_link(struct netcfg_view* out)
{
    *out = view;
    if (down == 1 && strstr(state, "link down"))
    {
        assert(!view.have_address && !strstr(state, "gateway ") && !strstr(resolver, "nameserver "));
        down = 2;
        view.up = 1;
        *out = view;
        sent = received = gateway = installed = 0;
    }
    return 0;
}

static int mode;

static int probe(const uint8_t* ip)
{
    if (scene)
    {
        return 0;
    }
    assert(!view.have_address && ip[3] == 50);
    if (mode)
    {
        errno = mode;
        return -1;
    }
    errno = EAGAIN;
    return ++probes % 3 ? -1 : 0;
}

static int advertised;

static int snapshot(enum net6_dump kind, unsigned index, struct net6_snapshot* out)
{
    snapshots += kind == NET6_ADDR;
    *out = (struct net6_snapshot){0};
    if (!index || !advertised)
    {
        return 0;
    }
    struct net6_record* r = out->records;
    out->count = 1;
    if (kind == NET6_ADDR)
    {
        *r = (struct net6_record){.address = {32, 1, 13, 184, [15] = 1}, .prefix = 64, .flags = 1};
    }
    else if (kind == NET6_ROUTE)
    {
        *r = (struct net6_record){.via = {254, 128, [15] = 1}};
    }
    else
    {
        *r = (struct net6_record){.address = {254, 128, [15] = 53}, .lifetime = 200};
        r[1] = *r;
        out->count = 2;
    }
    return 0;
}

static int subscriptions(int fd, struct sockaddr* address, socklen_t* length)
{
    assert(fd == 98 && *length == 12 && address->sa_family == AF_NETLINK);
    uint32_t groups = scene && is("watch") ? 0x551u : 0u;
    memcpy((char*)address + 8, &groups, sizeof(groups));
    return 0;
}

#define net_dump6 snapshot
#define netcfg_probe_lease(name, addr) probe(addr)
#define netcfg_read(name, out) ((void)(name), read_link(out))
#define netcfg_set_address(name, address, prefix, step) (*(step) = "SIOCSIFADDR", configure(address, prefix))
#define netcfg_set_up(name, up) 0
#define netcfg_clear_address(name) (view.have_address = 0)
#define netcfg_route(add, dst, prefix, address, metric, name) ((void)(name), route(add, dst, prefix, address))
#define net_write_file save_file
#include <sys/stat.h>
#define mkdir(path, mode) 0
#define symlink(target, path) 0
#define socket(domain, type, protocol) ((domain) == AF_NETLINK ? 98 : 99)
#define getsockname subscriptions
#define net_set_nonblocking(fd) 0
#define setsockopt(fd, level, option, value, size) ((void)(value), 0)
#define bind(fd, address, size) 0
#define sendto(fd, data, size, flags, address, length) transmit(data, size)
#define recvfrom reply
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

static void test_publication(void)
{
    struct config config = {.ipv6 = "auto", .interface = "eth0"};
    struct outcome result = {
        .method = "dhcp",
        .applied = 1,
        .nameserver_count = 3,
        .nameservers = {{4, {192, 0, 2, 2}}, {4, {192, 0, 2, 3}}, {4, {192, 0, 2, 4}}}
    };
    kernel_view = (struct netcfg_view){.up = 1, .running = 1, .index = 1};
    advertised = 1;
    publish(&config, &result);
    assert(strstr(state, "address6 2001:db8::1/64\ntemporary6 yes\ngateway6 fe80::1"));
    assert(strstr(resolver, "nameserver 192.0.2.2\nnameserver fe80::35 # rdnss\nnameserver 192.0.2.3\n"));
    assert(!strstr(resolver, "192.0.2.4"));
    advertised = 0;
    publish(&config, &result);
    assert(!strstr(resolver, "rdnss") && strstr(resolver, "192.0.2.4") && !strstr(state, "gateway6"));
    advertised = 1;
    config.manual_dns = 1;
    config.nameserver_count = 2;
    config.nameservers[0] = (struct np_address){4, {192, 0, 2, 8}};
    config.nameservers[1] = (struct np_address){6, {32, 1, 13, 184, [15] = 9}};
    publish(&config, &result);
    assert(strstr(resolver, "# manual dns\nnameserver 192.0.2.8\nnameserver 2001:db8::9\n"));
    assert(!strstr(resolver, "rdnss") && !strstr(resolver, "192.0.2.2"));
    strcpy(config.ipv6, "off");
    publish(&config, &result);
    assert(strstr(resolver, "# ipv6 off") && !strstr(resolver, "2001:db8"));
    advertised = 0;
    writes = 0;
}

int main(int argc, char** argv)
{
    if (argc == 4 && !strcmp(argv[1], "--disconnected"))
    {
        view.up = 0;
        return netd_main(argc - 1, argv + 1);
    }
    if (argc == 5 && !strcmp(argv[1], "--scene"))
    {
        scene = argv[2];
        return netd_main(argc - 2, argv + 2);
    }
    test_publication();
    char data[512];
    struct np_text text;
    np_text_init(&text, data, sizeof(data));
    char* args[] =
        {"on", "yes", "192.0.2.8/24", "192.0.2.1", "192.0.2.53", "2001:db8::5/64", "fe80::1", "2001:db8::53"};
    assert(!policy_text(&text, args) && strstr(data, "address6 2001:db8::5/64") && strstr(data, "dns6 2001:db8::53"));
    args[5] = "2001:db8::5/129";
    assert(policy_text(&text, args) < 0);
    args[5] = "";
    args[6] = "fe80::1\naddress 1.2.3.4/24";
    assert(policy_text(&text, args) < 0);
    args[6] = "";
    args[3] = "10.0.0.1";
    assert(policy_text(&text, args) < 0);
    struct np_dhcp_client client = {
        .state = NP_DHCP_BOUND,
        .lease = {.lease_s = 20, .address = {192, 0, 2, 50}, .server = {192, 0, 2, 1}}
    };
    struct transport socket_model = {.fd = 99};
    struct config cfg = {.have_hwaddr = 1};
    mode = EACCES;
    assert(check_lease(&cfg, &cfg, &client, &socket_model, NULL) < 0 && !sent);
    mode = EADDRINUSE;
    assert(check_lease(&cfg, &cfg, &client, &socket_model, NULL) == 1 && sent == 1 && !view.have_address);
    assert(request.type == NP_DHCP_DECLINE && request.requested[3] == 50 && client.next_ms == 10000);
    mode = 0;
    sent = 0;
    return netd_main(argc, argv);
}
