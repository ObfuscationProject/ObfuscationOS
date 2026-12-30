/* Socket peer with a monotonic clock. No host interface or network is used. */
#include "../../apps/net/net.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <string.h>

static uint64_t now;
static unsigned sent, received, closed, life = 123, kind;
static int legacy, drop6, unreachable, tcp;
static uint8_t packets[2][512];
static size_t sizes[2];

static void put16(uint8_t* dest, uint16_t value)
{
    memcpy(dest, &value, 2);
}

static void put32(uint8_t* dest, uint32_t value)
{
    memcpy(dest, &value, 4);
}

static size_t dump(uint8_t* data, unsigned request)
{
    memset(data, 0, 128);
    unsigned n = request == NET6_RDNSS ? 76 : request == NET6_ADDR ? 64 : 72;
    put32(data, n);
    put16(data + 4, request == NET6_RDNSS ? 68 : (uint16_t)(request - 2));
    put32(data + 8, 1);
    data[16] = AF_INET6;
    put32(data + 20, 1);
    if (request == NET6_RDNSS)
    {
        put16(data + 18, 24);
        data[24] = 134;
        data[32] = 25;
        data[33] = 3;
        put32(data + 36, htonl(life));
        data[40] = data[60] = 0xfe;
        data[41] = data[61] = 0x80;
        data[55] = 53;
        data[75] = 1;
        put16(data + 56, 20);
        put16(data + 58, 1);
    }
    else if (request == NET6_ADDR)
    {
        data[17] = 64;
        data[18] = 33;
        put16(data + 24, 20);
        put16(data + 26, 1);
        data[28] = 32;
        data[29] = 1;
        data[43] = 1;
        put16(data + 44, 20);
        put16(data + 46, 6);
        put32(data + 52, 800);
    }
    else
    {
        data[21] = 9;
        put16(data + 28, 20);
        put16(data + 30, 5);
        data[32] = 0xfe;
        data[33] = 0x80;
        data[47] = 1;
        put16(data + 48, 8);
        put16(data + 50, 4);
        put32(data + 52, 1);
        put16(data + 56, 8);
        put16(data + 58, 6);
        put32(data + 60, 512);
        put16(data + 64, 8);
        put16(data + 66, 23);
        put32(data + 68, 1200);
    }
    put32(data + n, 20);
    put16(data + n + 4, 3);
    put32(data + n + 8, 1);
    return n + 20;
}

static int model_socket(int domain, int type, int protocol)
{
    assert(!protocol);
    if (domain == AF_NETLINK)
    {
        return legacy ? -1 : 8;
    }
    if (type & SOCK_STREAM)
    {
        return domain == AF_INET6 ? 9 : 10;
    }
    return domain == AF_INET6 ? 6 : 4;
}

static int model_close(int fd)
{
    if (fd == 9)
    {
        ++closed;
    }
    return 0;
}

static int model_clock(int clock, struct timespec* out)
{
    assert(clock == CLOCK_MONOTONIC);
    out->tv_sec = (time_t)(now / 1000);
    out->tv_nsec = (long)(now % 1000) * 1000000;
    return 0;
}

static ssize_t model_dump_request(int fd, const void* bytes, size_t size)
{
    assert(fd == 8 && size == 28);
    const uint8_t* b = bytes;
    uint16_t request, flags;
    memcpy(&request, b + 4, 2);
    memcpy(&flags, b + 6, 2);
    assert(flags == 0x301 && b[16] == AF_INET6);
    kind = request;
    return (ssize_t)size;
}

static int model_connect(int fd, const struct sockaddr* addr, socklen_t size)
{
    if (fd == 9 || fd == 10)
    {
        if (!tcp++)
        {
            assert(fd == 9 && !now);
        }
        else
        {
            assert(fd == 10 && now == 250);
        }
        errno = EINPROGRESS;
        return fd == 9 ? -1 : 0;
    }
    if (fd == 6)
    {
        const struct sockaddr_in6* a = (const struct sockaddr_in6*)addr;
        assert(size == sizeof(*a));
        if (a->sin6_port == htons(53))
        {
            assert(a->sin6_scope_id == 1);
        }
        else if (unreachable)
        {
            return -1;
        }
    }
    return 0;
}

static int model_name(int fd, struct sockaddr* addr)
{
    if (fd == 4)
    {
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(0xc0000201)};
        memcpy(addr, &a, sizeof(a));
    }
    else
    {
        struct sockaddr_in6 a = {.sin6_family = AF_INET6};
        a.sin6_addr.s6_addr[0] = 32;
        a.sin6_addr.s6_addr[1] = 1;
        a.sin6_addr.s6_addr[2] = 13;
        a.sin6_addr.s6_addr[3] = 184;
        memcpy(addr, &a, sizeof(a));
    }
    return 0;
}

static ssize_t model_send(int fd, const void* bytes, size_t size)
{
    ++sent;
    if (fd == 4)
    {
        return (ssize_t)size;
    }
    assert(fd == 6 && size < 400);
    const uint8_t* data = bytes;
    int six = data[size - 3] == 28;
    uint8_t* reply = packets[six];
    memcpy(reply, bytes, size);
    reply[2] = 0x81;
    reply[3] = 0x80;
    reply[7] = 1;
    memcpy(reply + size, (uint8_t[]){0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4}, 12);
    reply[size + 3] = six ? 28 : 1;
    reply[size + 11] = six ? 16 : 4;
    if (six)
    {
        memcpy(reply + size + 12, (uint8_t[16]){32, 1, 13, 184, [15] = 2}, 16);
    }
    else
    {
        memcpy(reply + size + 12, (uint8_t[]){192, 0, 2, 100}, 4);
    }
    sizes[six] = size + 12 + (six ? 16u : 4u);
    return (ssize_t)size;
}

static int model_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(timeout > 0);
    if (tcp)
    {
        assert(count == 1 && fds[0].fd == 9 && timeout == 250);
    }
    else
    {
        assert(count == 2 && (sent == 4 || (sent == 6 && now == 100)));
        if (received < (drop6 && (drop6 == 1 || sent == 4) ? 4u : 5u))
        {
            fds[1].revents = POLLIN;
            return 1;
        }
    }
    now += (unsigned)timeout;
    return 0;
}

static ssize_t model_receive(int fd, void* bytes)
{
    assert(fd == 6);
    int six = received == 4;
    memcpy(bytes, packets[six], sizes[six]);
    unsigned step = received++;
    if (!step)
    {
        return 13;
    }
    if (step == 1)
    {
        ((uint8_t*)bytes)[0] ^= 1;
    }
    return (ssize_t)sizes[six];
}

static int model_fcntl(int fd, int op, ...)
{
    assert(fd > 0 && (op == F_GETFL || op == F_SETFL));
    return 0;
}

#define fcntl model_fcntl
#define socket model_socket
#define close model_close
#define clock_gettime model_clock
#define connect model_connect
#define getsockname(fd, address, len) ((void)(len), model_name(fd, address))
#define poll model_poll
#define send(fd, data, size, flags) model_send(fd, data, size)
#define recv(fd, data, size, flags) ((void)(size), model_receive(fd, data))
#define sendto(fd, data, size, flags, peer, len) ((void)(peer), model_dump_request(fd, data, size))
#define recvfrom(fd, data, size, flags, peer, len) ((ssize_t)dump(data, kind))
#include "../../apps/net/net.c"

int main(void)
{
    uint8_t bytes[128];
    struct net6_snapshot view;
    unsigned requests[] = {NET6_RDNSS, NET6_ADDR, NET6_ROUTE};
    for (unsigned i = 0; i < 3; i++)
    {
        unsigned request = requests[i];
        size_t n = dump(bytes, request);
        for (size_t cut = 0; cut < n; cut++)
        {
            assert(parse_dump6(request, 1, 1, bytes, cut, &view) < 0 && !view.count);
        }
        assert(!parse_dump6(request, 2, 1, bytes, n, &view) && !view.count);
        assert(parse_dump6(request, 1, 2, bytes, n, &view) < 0);
        assert(!parse_dump6(request, 1, 1, bytes, n, &view) && view.count == 1);
        if (!i)
        {
            assert(view.records[0].lifetime == 123 && view.records[0].address[15] == 53);
            bytes[33] = 2;
            assert(parse_dump6(request, 1, 1, bytes, n, &view) < 0);
        }
        if (i == 1)
        {
            assert(view.records[0].flags == 33 && view.records[0].lifetime == 800);
            for (unsigned flags = 64; flags <= 72; flags += 8)
            {
                bytes[18] = (uint8_t)flags;
                assert(!parse_dump6(NET6_ADDR, 1, 1, bytes, n, &view) && !view.count);
                assert(!parse_dump6(NET6_ADDR_ALL, 1, 1, bytes, n, &view) && view.count == 1);
                assert(view.records[0].flags == flags);
            }
        }
        if (i == 2)
        {
            assert(view.records[0].metric == 512 && view.records[0].via[15] == 1 && view.records[0].lifetime == 1200);
        }
        dump(bytes, request);
        put16(bytes + (i == 0 ? 56 : i == 1 ? 24 : 28), 3);
        assert(parse_dump6(request, 1, 1, bytes, n, &view) < 0);
    }
    struct np_resolv_conf conf;
    for (unsigned test = 0; test < 4; test++)
    {
        life = test == 1 ? 0 : 1800;
        legacy = test == 2;
        char text[] = "# generated by netd(8)\nnameserver 192.0.2.1\nnameserver fe80::35 # rdnss\n";
        parse_resolver(text, strlen(text), &conf);
        assert(conf.count == (test == 1 || legacy ? 1u : 2u));
    }
    assert(conf.nameservers[1].family == 6 && conf.nameservers[1].bytes[15] == 53);
    char manual[] = "nameserver 2001:db8::5\n";
    struct np_resolv_conf override;
    parse_resolver(manual, strlen(manual), &override);
    assert(override.count == 1 && override.nameservers[0].bytes[15] == 5);
    char saved[] = "# generated by netd(8)\n# manual dns\nnameserver 192.0.2.2\n";
    parse_resolver(saved, strlen(saved), &override);
    assert(override.count == 1 && override.nameservers[0].family == 4);
    struct net_resolution r = {.ttl = UINT32_MAX};
    drop6 = 1;
    assert(!dns_lookup("files.example.test", 0, &conf, 8000, &r));
    assert(now == 200 && sent == 6 && r.count == 1 && r.server.family == 6 && r.addresses[0].family == 4);
    now = received = sent = 0;
    drop6 = 2;
    r = (struct net_resolution){.ttl = UINT32_MAX};
    assert(!dns_lookup("files.example.test", 0, &conf, 8000, &r));
    assert(now == 100 && sent == 6 && r.count == 2);
    now = received = sent = 0;
    drop6 = 0;
    r = (struct net_resolution){.ttl = UINT32_MAX};
    assert(!dns_lookup("files.example.test", 0, &conf, 8000, &r));
    assert(!now && r.count == 2 && r.addresses[0].family == 6 && r.addresses[1].family == 4);
    unreachable = 1;
    order_addresses(&r);
    assert(r.addresses[0].family == 4);
    unreachable = 0;
    order_addresses(&r);
    assert(r.addresses[0].family == 6);
    struct np_address ula = {6, {0xfd}}, v4 = {4, {192, 0, 2, 1}};
    assert(rank_address(&v4, &v4, &view) > rank_address(&ula, &ula, &view));
    view.count = 1;
    view.records[0].flags = 32;
    memcpy(view.records[0].address, r.addresses[0].bytes, 16);
    assert(rank_address(&v4, &v4, &view) > rank_address(r.addresses, r.addresses, &view));
    r.addresses[2] = r.addresses[1];
    r.addresses[1] = r.addresses[0];
    r.count = 3;
    size_t chosen;
    assert(net_connect(&r, 80, 30000, &chosen) == 10 && chosen == 2 && closed == 1 && now == 250);
    return 0;
}
