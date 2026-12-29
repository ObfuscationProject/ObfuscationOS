/* Use private files for the proc controls and netd ownership across restarts. */
#include "../../apps/net/net.c"

#include <sys/ioctl.h>

#include <assert.h>
#include <stdlib.h>

static int privacy_error, request_error, dump_error;
static unsigned writes, changes;
static struct net6_record local, router;

static int model_socket(int domain, int type, int protocol)
{
    assert(domain == AF_INET6 && type == (SOCK_DGRAM | SOCK_CLOEXEC) && !protocol);
    return 100;
}

static int model_close(int fd)
{
    return fd == 100 ? 0 : close(fd);
}

static int model_change(int fd, int command, void* data);
static int model_dump(enum net6_dump kind, unsigned index, struct net6_snapshot* out);

static const char* local_path(const char* path)
{
    return strrchr(path, '/') + 1;
}

static int model_open(const char* path, int flags)
{
    assert(flags == (O_WRONLY | O_CLOEXEC));
    if (privacy_error && !strcmp(local_path(path), "use_tempaddr"))
    {
        errno = privacy_error;
        return -1;
    }
    ++writes;
    return open(local_path(path), flags);
}

#undef NET_STATE_DIR
#define NET_STATE_DIR "."
#define net_read_file(path, bytes, capacity, size) net_read_file(local_path(path), bytes, capacity, size)
#define open model_open
#define socket model_socket
#define close model_close
#define ioctl model_change
#define net_dump6 model_dump
#define main netd_main
#include "../../apps/net/netd.c"
#undef main
#undef open
#undef close
#undef net_read_file

static int model_change(int fd, int command, void* data)
{
    assert(fd == 100);
    if (request_error)
    {
        errno = request_error;
        return -1;
    }
    ++changes;
    if (command == SIOCSIFADDR || command == SIOCDIFADDR)
    {
        const struct address_request6* a = data;
        assert(a->index == 7 && a->prefix && a->prefix <= 128);
        if (command == SIOCSIFADDR)
        {
            assert(!local.prefix);
            local = (struct net6_record){.flags = 128 | 64, .prefix = (uint8_t)a->prefix};
            memcpy(local.address, a->address, 16);
        }
        else
        {
            assert(local.prefix == a->prefix && !memcmp(local.address, a->address, 16));
            local = (struct net6_record){0};
        }
    }
    else
    {
        const struct route_request6* r = data;
        assert(r->index == 7 && !r->prefix && r->flags == 3 && r->metric == 100);
        if (command == SIOCADDRT)
        {
            assert(!router.metric && !(local.flags & 72));
            router = (struct net6_record){.metric = 100, .protocol = 3};
            memcpy(router.via, r->gateway, 16);
        }
        else
        {
            assert(command == SIOCDELRT && router.metric && !memcmp(router.via, r->gateway, 16));
            router = (struct net6_record){0};
        }
    }
    return 0;
}

static int model_dump(enum net6_dump kind, unsigned index, struct net6_snapshot* out)
{
    assert(index == 7);
    out->count = 0;
    if (dump_error)
    {
        errno = dump_error;
        return -1;
    }
    if (kind == NET6_ROUTE)
    {
        out->records[out->count++] = (struct net6_record){.protocol = 9, .metric = 512, .via = {254, 128, [15] = 1}};
        if (router.metric)
        {
            out->records[out->count++] = router;
        }
    }
    else if (kind != NET6_RDNSS)
    {
        out->records[out->count++] = (struct net6_record){.prefix = 64, .address = {32, 1, 13, 184, [15] = 5}};
        if (local.prefix && (kind == NET6_ADDR_ALL || !(local.flags & 72)))
        {
            out->records[out->count++] = local;
        }
    }
    return 0;
}

static char state[NET_FILE_MAX];

static void observe(const struct config* config, const char* expected)
{
    struct net6_snapshot dns;
    struct np_text s;
    np_text_init(&s, state, sizeof(state));
    ipv6_state(config, &s, &dns);
    assert(!s.overflow && strstr(state, expected));
}

static char control(const char* name)
{
    char value[8];
    size_t size;
    assert(!net_read_file(name, value, sizeof(value), &size) && size == 2);
    return value[0];
}

int main(void)
{
    kernel_view = (struct netcfg_view){.index = 7, .up = 1};
    struct config config = {
        .watch_policy = 1,
        .interface = "eth0",
        .ipv6 = "on",
        .temporary = 1,
        .address6 = "2001:db8::8/64",
        .gateway6 = "fe80::1"
    };
    observe(&config, "manual6 unsupported");
    assert(!changes && !strstr(state, "2001:db8::8"));
    assert(!net_write_file("disable_ipv6", "1\n", 2));
    assert(!net_write_file("accept_ra", "0\n", 2));
    assert(!net_write_file("use_tempaddr", "0\n", 2));
    privacy_error = EOPNOTSUPP;
    observe(&config, "error6 use_tempaddr=EOPNOTSUPP");
    assert(strstr(state, "temporary no") && strstr(state, "manual6 pending"));
    assert(!strstr(state, "2001:db8::8") && changes == 1 && !router.metric);
    assert(control("disable_ipv6") == '0' && control("accept_ra") == '1');
    privacy_error = 0;
    local.flags |= 8;
    observe(&config, "manual6 duplicate");
    assert(!strstr(state, "2001:db8::8") && !router.metric && control("use_tempaddr") == '2');
    strcpy(config.address6, "2001:db8::9/128");
    observe(&config, "manual6 pending");
    assert(local.prefix == 128 && local.address[15] == 9 && changes == 3);
    local.flags = 128;
    request_error = ENETUNREACH;
    observe(&config, "error6 SIOCADDRT=ENETUNREACH");
    assert(strstr(state, "manual6 failed") && !router.metric);
    request_error = 0;
    observe(&config, "manual6 applied");
    assert(strstr(state, "address6 2001:db8::9/128") && router.via[15] == 1);
    struct config restarted = config;
    observe(&restarted, "manual6 applied");
    assert(changes == 4 && writes == 3);
    strcpy(restarted.gateway6, "fe80::2");
    observe(&restarted, "gateway6 fe80::2");
    assert(changes == 6 && router.via[15] == 2);
    kernel_view.up = 0;
    observe(&restarted, "");
    assert(!state[0]);
    local = router = (struct net6_record){0};
    kernel_view.up = 1;
    observe(&restarted, "manual6 pending");
    local.flags = 128;
    observe(&restarted, "manual6 applied");
    assert(changes == 8);
    strcpy(restarted.ipv6, "off");
    observe(&restarted, "ipv6 off");
    assert(!router.metric && !local.prefix && control("disable_ipv6") == '1');
    assert(control("use_tempaddr") == '0' && control("accept_ra") == '0');
    strcpy(restarted.ipv6, "auto");
    restarted.temporary = 0;
    request_error = ENOTTY;
    observe(&restarted, "manual6 unsupported");
    request_error = 0;
    observe(&restarted, "manual6 pending");
    assert(control("disable_ipv6") == '0' && control("accept_ra") == '1');
    local.flags = 128;
    observe(&restarted, "manual6 applied");
    restarted.address6[0] = restarted.gateway6[0] = 0;
    dump_error = ENOBUFS;
    observe(&restarted, "error6 dump=ENOBUFS");
    assert(local.prefix && router.metric);
    dump_error = 0;
    observe(&restarted, "address6 2001:db8::5/64");
    assert(!local.prefix && !router.metric && !strstr(state, "manual6 applied"));
    strcpy(restarted.address6, "2001:db8::5/64");
    observe(&restarted, "ownership=EEXIST");
    assert(!local.prefix);
    return 0;
}
