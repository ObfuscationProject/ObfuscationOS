/* A silent DHCP server, a simulated interface and a connected control client. */
#include "../../apps/net/net.c"
#include "../../apps/net/netcfg.h"
#include "../idle_clock.h"

#include <sys/inotify.h>

#include <assert.h>
#include <stdlib.h>

enum
{
    UDP = 98,
    CONTROL = 99
};
static struct netcfg_view view = {.up = 1, .running = 1, .have_mac = 1};
static int pair[2], retry, to_dhcp, short_reply, expired, attempts, closed, published;
static uint64_t elapsed;
static int probing, offline, policy, broken, staged, removed, opened;
static int watched, changes[2], parents;

static int add_watch(int fd, const char* path, unsigned mask)
{
    assert(fd == changes[0] && !strcmp(path, parents ? "/etc/okgui" : "/etc"));
    assert((mask & IN_MOVED_TO) && (mask & IN_DELETE));
    return ++parents;
}

static int profile(const char* path, char* bytes, size_t* size)
{
    if (!strcmp(path, NET_POLICY_PATH))
    {
        strcpy(bytes, broken ? "ipv6 maybe\n" : "ipv6 auto\n");
        *size = strlen(bytes);
        return 0;
    }
    const char* text = "dhcp yes\ndhcp-attempts 1\ndhcp-timeout-ms 100\nfallback static\naddress 192.0.2.5/24\n";
    if (to_dhcp || policy)
    {
        text = "dhcp no\naddress 192.0.2.5/24\n";
    }
    strcpy(bytes, text);
    *size = strlen(text);
    return 0;
}

static int set_address(const uint8_t* address, unsigned prefix)
{
    assert(!view.have_address && prefix == 24);
    view.have_address = 1;
    memcpy(view.address, address, 4);
    view.prefix = prefix;
    return 0;
}

static int record(const char* path, const char* bytes)
{
    if (!policy && !strcmp(path, NET_STATE_PATH))
    {
        if (to_dhcp && published)
        {
            assert(strstr(bytes, "method none") && strstr(bytes, "applied no") && !strstr(bytes, "192.0.2.5"));
        }
        else
        {
            assert(strstr(bytes, "applied yes"));
            assert(view.address[3] == ((retry || to_dhcp) && !published ? 5 : 9));
        }
        ++published;
    }
    return 0;
}

static int poll_daemon(struct pollfd* entries, nfds_t count, int timeout)
{
    if (policy)
    {
        if (watched)
        {
            assert(parents == 2 && count == 4 && entries[3].fd == changes[0] && !elapsed && timeout == 1000);
            elapsed = 50;
            struct inotify_event event = {.wd = 1, .mask = IN_MOVED_TO};
            assert(write(changes[1], &event, sizeof event) == sizeof event);
            entries[3].revents = POLLIN;
            return 1;
        }
        elapsed += (unsigned)timeout;
        assert(elapsed < 10000);
        return 0;
    }
    if (offline && !view.have_address)
    {
        assert(entries[0].fd == -1 && count == (watched ? 4u : 2u) && !published);
        if (watched)
        {
            assert(parents == 2 && entries[3].fd == changes[0]);
            idle_quiet(timeout);
        }
        else
        {
            assert(timeout == 1000);
        }
        entries[1].revents = POLLIN;
        return 1;
    }
    if (probing)
    {
        assert(entries[0].fd == -1 && count == 2 && entries[1].fd == CONTROL && timeout == 200);
        elapsed += (unsigned)timeout;
        if (elapsed == 400)
        {
            entries[1].revents = POLLIN;
            return 1;
        }
        return 0;
    }
    if (entries[0].fd == UDP)
    {
        ++attempts;
        if (to_dhcp)
        {
            assert(!view.have_address && published == 2);
            exit(0);
        }
        if (!retry || attempts > 1)
        {
            assert(count == 2 && entries[1].fd == CONTROL && entries[1].events == POLLIN);
            entries[1].revents = POLLIN;
            return 1;
        }
    }
    else if (to_dhcp || view.address[3] == 9)
    {
        if (to_dhcp)
        {
            assert(published == 1 && count == 2 && entries[1].fd == CONTROL);
            entries[1].revents = POLLIN;
            return 1;
        }
        char reply[16];
        assert(published == retry + 1 && closed == attempts && attempts == retry + !offline);
        assert(read(pair[1], reply, sizeof(reply)) == 8 && !memcmp(reply, "OKN1 OK\n", 8));
        exit(0);
    }
    else
    {
        assert(retry && count == 2 && entries[1].fd == CONTROL && published == 1);
    }
    assert(timeout > 0);
    elapsed += (unsigned)timeout;
    return 0;
}

static int close_fd(int fd)
{
    if (fd == UDP)
    {
        ++closed;
        return 0;
    }
    return close(fd);
}

static ssize_t answer(int fd, const void* data, size_t size, int flags)
{
    assert(flags == MSG_NOSIGNAL);
    if (pair[1] < 0)
    {
        errno = EPIPE;
        return -1;
    }
    return write(fd, data, short_reply ? 1 : size);
}

static uint64_t milliseconds(void)
{
    return elapsed;
}

static int wait_client(int fd, short events, uint64_t until, short* out)
{
    assert(until > elapsed);
    int ready = net_wait(fd, events, net_now_ms() + (until - elapsed), out);
    if (expired)
    {
        elapsed = until;
    }
    return ready;
}

#define netcfg_probe_lease(name, addr) (errno = probing ? EAGAIN : ENOTTY, -1)
#define netcfg_read(name, out) ((void)(name), *(out) = view, 0)
#define netcfg_set_address(name, address, prefix, step) set_address(address, prefix)
#define netcfg_set_up(name, up) 0
#define netcfg_clear_address(name) (view.have_address = 0)
#define netcfg_route(add, dst, prefix, address, metric, name) ((void)(dst), (void)(name), 0)
#define net_read_file(path, bytes, cap, size)                                                                          \
    (!strcmp(path, NET_CONFIG_PATH) || !strcmp(path, NET_POLICY_PATH) ? profile(path, bytes, size)                     \
                                                                      : (errno = ENOENT, -1))
#define net_write_file(path, bytes, size) record(path, bytes)
#define mkdir(path, mode) 0

static int link_file(const char* target, const char* path)
{
    staged = strcmp(path, NET_RESOLV_DYNAMIC) != 0;
    return strcmp(target, "lease.conf");
}

/* The saved policy replaces the link that resolved points at a temporary server. */
static int rename_file(const char* from, const char* to)
{
    (void)from;
    assert(policy && staged && elapsed == (watched ? 50u : 2000u) && !strcmp(to, NET_RESOLV_DYNAMIC));
    exit(0);
}

static int policy_file(const char* path, struct stat* info)
{
    if (!strcmp(path, NET_POLICY_PATH) ? policy || broken : offline)
    {
        *info = (struct stat){.st_ino = elapsed < (watched ? 50u : 2000u) ? 1 : 2};
        return 0;
    }
    errno = ENOENT;
    return -1;
}

static int remove_file(const char* path)
{
    removed = !strcmp(path, "/etc/okgui/offline");
    return 0;
}

static int open_directory(const char* path)
{
    opened = removed && !strcmp(path, "/etc/okgui");
    return UDP;
}

static int sync_directory(int fd)
{
    assert(fd == UDP && opened == 1);
    ++opened;
    return 0;
}

#define symlink link_file
#define rename rename_file
#define stat(path, info) policy_file(path, info)
#define lstat(path, info) policy_file(path, info)
#define open(path, flags) open_directory(path)
#define fsync sync_directory
#define unlink remove_file
#define geteuid() 0
#define inotify_init1(flags) (watched ? changes[0] : -1)
#define inotify_add_watch add_watch
#define socket(domain, type, protocol) ((domain) == AF_NETLINK ? -1 : (domain) == AF_UNIX ? CONTROL : UDP)
#define net_set_nonblocking(fd) 0
#define setsockopt(fd, level, option, value, size) ((void)(value), 0)
#define bind(fd, address, size) 0
#define listen(fd, count) 0
#define sendto(fd, data, size, flags, address, length) ((ssize_t)(size))
#define accept4(fd, addr, len, flags) pair[0]
#define getsockopt(fd, level, option, peer, len) (memset(peer, 0, *(len)), 0)
#define send answer
#define close close_fd
#define poll poll_daemon
#define net_clock_ms(out) (*(out) = milliseconds(), 0)
#define net_now_ms() milliseconds()
#define net_wait wait_client
#define main netd_main
#include "../../apps/net/netd.c"
#undef main

int main(int argc, char** argv)
{
    assert(argc == 2);
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    to_dhcp = !strcmp(argv[1], "dhcp");
    const char* line = to_dhcp ? "OKN1 DHCP\n" : "OKN1 FIXED 192.0.2.9/24 -\n";
    assert(write(pair[1], line, strlen(line)) == (ssize_t)strlen(line));
    if (!strcmp(argv[1], "online"))
    {
        assert(!online() && opened == 2 && closed == 1);
        return 0;
    }
    retry = !strcmp(argv[1], "retry");
    watched = !strcmp(argv[1], "offline-watch") || !strcmp(argv[1], "policy-watch");
    assert(!watched || !pipe(changes));
    offline = !strcmp(argv[1], "offline") || !strcmp(argv[1], "offline-watch");
    policy = !strcmp(argv[1], "policy") || !strcmp(argv[1], "policy-watch");
    broken = !strcmp(argv[1], "broken");
    if (retry || to_dhcp || offline || policy || broken || !strcmp(argv[1], "boot"))
    {
        return netd_main(1, argv);
    }
    short_reply = !strcmp(argv[1], "short");
    expired = !strcmp(argv[1], "expired");
    if (!strcmp(argv[1], "disconnected"))
    {
        close(pair[1]);
        pair[1] = -1;
    }
    const struct config boot = {.dhcp = 1};
    struct config current = boot;
    if (!strcmp(argv[1], "probe") || !strcmp(argv[1], "probe-short"))
    {
        probing = 1;
        short_reply = !strcmp(argv[1], "probe-short");
        listener = CONTROL;
        struct np_dhcp_client client = {.lease = {.lease_s = 30}};
        struct transport t = {.fd = UDP};
        int result = check_lease(&boot, &current, &client, &t, NULL);
        if (short_reply)
        {
            // A rejected switch must not restart the address check deadline.
            assert(result == -1 && current.dhcp && elapsed == 15000);
        }
        else
        {
            assert(result == 2 && !current.dhcp && current.address[3] == 9 && elapsed == 400);
        }
        return 0;
    }
    assert(!reconfigure(&boot, &current) && current.dhcp && !current.have_address);
    return 0;
}
