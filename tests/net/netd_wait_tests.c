#include <errno.h>
#include <poll.h>
#include <time.h>

#include <assert.h>
#include <stdint.h>

static int expected_fd, expected_timeout, poll_error, delay_ms, advance_ms;
static short poll_events;
static unsigned watch_slot;
static int clock_error, fail_after_poll, poll_calls;
static long nanoseconds;
static struct np_dhcp_client* receiving;
static int replies;

static int test_sleep(const struct timespec* pause, struct timespec* remaining)
{
    assert(!remaining && !pause->tv_sec && pause->tv_nsec > 0 && pause->tv_nsec <= 50000000);
    delay_ms = (int)(pause->tv_nsec / 1000000);
    if (receiving)
    {
        nanoseconds += pause->tv_nsec;
    }
    return 0;
}

static int test_poll(struct pollfd* fd, nfds_t count, int timeout)
{
    ++poll_calls;
    assert(timeout == expected_timeout);
    if (watch_slot)
    {
        assert(count > watch_slot && fd[watch_slot].fd == expected_fd && fd[watch_slot].events == POLLIN);
        fd[watch_slot].revents = poll_events;
        return 1;
    }
    if (expected_fd < 0)
    {
        assert(!count);
    }
    else
    {
        assert(count == 1 && fd->fd == expected_fd && fd->events == POLLIN);
    }
    nanoseconds += advance_ms * 1000000L;
    clock_error |= fail_after_poll;
    if (poll_error)
    {
        errno = poll_error;
        return -1;
    }
    if (poll_events)
    {
        fd->revents = poll_events;
        return 1;
    }
    return 0;
}

static time_t seconds = 3;

static int test_clock(clockid_t id, struct timespec* now)
{
    assert(id == CLOCK_MONOTONIC);
    if (clock_error)
    {
        *now = (struct timespec){0};
        errno = EIO;
        return -1;
    }
    *now = (struct timespec){.tv_sec = seconds + nanoseconds / 1000000000L, .tv_nsec = nanoseconds % 1000000000L};
    return 0;
}

#define nanosleep test_sleep
#define poll test_poll
#define clock_gettime test_clock
#include "../../apps/net/net.c"

static ssize_t test_recv(int fd, void* bytes, size_t size, int flags)
{
    assert(fd == expected_fd && !flags && delay_ms == 1 && replies < 2);
    struct np_dhcp_message m = {
        .type = replies++ ? NP_DHCP_ACK : NP_DHCP_OFFER,
        .xid = receiving->xid,
        .yiaddr = {192, 0, 2, 50},
        .has_server_id = 1,
        .server_id = {192, 0, 2, 1},
        .has_lease = 1,
        .lease_s = 3600
    };
    memcpy(m.chaddr, receiving->mac, sizeof(m.chaddr));
    nanoseconds += 1000000;
    delay_ms = 0;
    int length = np_dhcp_build_reply(&m, bytes, size);
    assert(length > 0);
    return length;
}

/* Exercise acquisition without binding a host DHCP socket. */
#define socket(domain, type, protocol) expected_fd
#define net_set_nonblocking(fd) 0
#define setsockopt(fd, level, option, value, size) ((void)(value), 0)
#define bind(fd, address, size) 0
#define sendto(fd, data, size, flags, address, length) ((ssize_t)(size))
#define recvfrom(fd, data, size, flags, peer, len) model_receive(fd, data, size, flags, peer, len)

static ssize_t model_receive(int fd, void* bytes, size_t size, int flags, struct sockaddr* peer, socklen_t* length)
{
    *(struct sockaddr_in*)peer = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(67)};
    *length = sizeof(struct sockaddr_in);
    return test_recv(fd, bytes, size, flags);
}

#include "../../apps/net/netcfg.h"
#define netcfg_read(name, out) ((void)(name), (out)->up = 1, 0)
#define netcfg_probe_lease(name, addr) (errno = ENOTTY, -1)
#include <sys/stat.h>
#define mkdir(path, mode) 0
static int first, enrolled, offline;

static int test_lstat(const char* path, struct stat* info)
{
    (void)info;
    errno = ENOENT;
    return (!strcmp(path, "/etc/okgui/first") ? first : !strcmp(path, "/etc/users.db") ? enrolled : offline) ? 0 : -1;
}

#define lstat test_lstat
#define main netd_main
#include "../../apps/net/netd.c"
#undef main
#undef lstat
#undef recvfrom
#undef sendto
#undef bind
#undef setsockopt
#undef net_set_nonblocking
#undef socket
#undef clock_gettime
#undef poll
#undef nanosleep

static void notifications(void)
{
    int route[2], file[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, route) && !pipe(file));
    routes = route[0];
    files = file[0];
    struct config config = {.watch_policy = 1};
    expected_timeout = check_interval(&config);
    assert(expected_timeout == 5000);
    /* A retry scheduled by initial publication can be sooner than the
     * first regular probe, even on a subscribed interface. */
    next_snapshot = 3500;
    assert(!changed(&(struct config){0}, &(struct outcome){.applied = 1}, 0) && check_wait() == 500);
    next_check = next_snapshot = 8000;
    watch_slot = 2;
    expected_fd = routes;
    poll_events = POLLIN;
    assert(write(route[1], "x", 1) == 1);
    assert(!wait_dhcp(-1, NULL, check_wait()) && !next_check && !next_snapshot && routes >= 0);
    watch_slot = 3;
    expected_fd = files;
    struct inotify_event change = {.wd = 1, .mask = IN_MOVED_TO};
    next_check = next_snapshot = 8000;
    assert(write(file[1], &change, sizeof(change)) == sizeof(change));
    assert(!wait_dhcp(-1, NULL, check_wait()) && !next_check && !next_snapshot && files >= 0);
    change.mask = IN_IGNORED;
    assert(write(file[1], &change, sizeof(change)) == sizeof(change));
    assert(!wait_dhcp(-1, NULL, expected_timeout) && files < 0 && check_interval(&config) == 1000);
    watch_slot = 2;
    expected_fd = routes;
    poll_events = POLLHUP;
    expected_timeout = check_interval(&config);
    assert(!wait_dhcp(-1, NULL, expected_timeout) && routes < 0);
    close(route[1]);
    close(file[1]);
    watch_slot = 0;
    poll_events = 0;
}

int main(void)
{
    notifications();
    assert(!setup_wait());
    first = 1;
    assert(setup_wait() == 1);
    enrolled = offline = 1;
    assert(setup_wait() == 1);
    offline = 0;
    assert(!setup_wait());
    struct config boot = {0}, changed = {0};
    const char* fixed = "OKN1 FIXED 192.0.2.5/24 192.0.2.1\n";
    assert(control_parse(fixed, strlen(fixed), 1000, &boot, &changed) < 0);
    assert(!control_parse(fixed, strlen(fixed), 0, &boot, &changed));
    assert(!changed.dhcp && changed.prefix == 24 && changed.address[3] == 5 && changed.have_gateway);
    const char* bad[] = {
        "OKN1 FIXED 192.0.2.5/24 192.0.3.1\n",
        "OKN1 FIXED 192.0.2.0/24 -\n",
        "OKN1 FIXED 192.0.2.1/33 -\n",
        "OKN1 DHCP\nOKN1 DHCP\n"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i)
    {
        assert(control_parse(bad[i], strlen(bad[i]), 0, &boot, &changed) < 0 && !changed.dhcp);
    }
    assert(!control_parse("OKN1 DHCP\n", 10, 0, &boot, &changed) && changed.dhcp);
    expected_fd = expected_timeout = -1;
    assert(!wait_dhcp(-1, NULL, -1));
    poll_error = EAGAIN;
    assert(!wait_dhcp(-1, NULL, -1) && delay_ms == 50);
    delay_ms = poll_error = 0;
    struct np_dhcp_client client = {.state = NP_DHCP_SELECTING, .next_ms = 15000};
    expected_fd = 7;
    expected_timeout = 12000;
    assert(!wait_dhcp(7, &client, -1));
    poll_error = ENOMEM;
    assert(wait_dhcp(7, &client, -1) == 1 && delay_ms == 50);
    delay_ms = 0;
    poll_error = EINTR;
    assert(!wait_dhcp(7, &client, -1) && !delay_ms);
    poll_error = EBADF;
    assert(wait_dhcp(7, &client, -1) < 0 && errno == EBADF && !delay_ms);
    poll_error = 0;
    poll_events = POLLERR;
    assert(wait_dhcp(7, &client, -1) < 0 && !delay_ms);
    poll_events = POLLIN;
    assert(wait_dhcp(7, &client, -1) == 1);
    poll_events = 0;
    client.next_ms = 86401000;
    clock_error = 1;
    expected_timeout = 50;
    assert(!wait_dhcp(7, &client, -1));
    clock_error = 0;
    seconds = 86400;
    expected_timeout = 1000;
    assert(!wait_dhcp(7, &client, -1));
    seconds = 0;
    expected_timeout = 86401000;
    assert(!wait_dhcp(7, &client, -1));
    seconds = 3;
    client.state = NP_DHCP_BOUND;
    client.lease.acquired_ms = 1000;
    client.lease.t1_s = 3600;
    expected_timeout = 3598000;
    assert(!wait_dhcp(7, &client, -1));
    poll_error = EAGAIN;
    nanoseconds = 990000000;
    seconds = 3600;
    expected_timeout = 10;
    fail_after_poll = 1;
    assert(wait_dhcp(7, &client, -1) == 1 && delay_ms == 10);
    clock_error = fail_after_poll = 0;
    advance_ms = 3;
    assert(wait_dhcp(7, &client, -1) == 1 && delay_ms == 7);
    expected_timeout = 7;
    delay_ms = 0;
    advance_ms = 7;
    assert(wait_dhcp(7, &client, -1) == 1 && !delay_ms);
    seconds = 3;
    nanoseconds = advance_ms = poll_error = 0;
    client.lease.t1_s = UINT32_MAX;
    expected_timeout = INT32_MAX;
    assert(!wait_dhcp(7, &client, -1));
    clock_error = 1;
    expected_timeout = 50;
    assert(!wait_dhcp(7, &client, -1));
    clock_error = 0;
    client.lease.t1_s = 2;
    expected_timeout = 0;
    assert(!wait_dhcp(7, &client, -1));
    poll_error = EIO;
    assert(wait_dhcp(7, &client, -1) < 0 && errno == EIO);

    /* A 1 ms base has no jitter. An error must leave the acquisition loop. */
    struct config config = {.dhcp_timeout_ms = 1, .dhcp_attempts = 3};
    struct transport transport = {.fd = -1};
    struct outcome result = {0};
    expected_timeout = 1;
    poll_calls = 0;
    assert(run_dhcp(&config, &config, &client, &transport, &result, NULL) < 0);
    assert(poll_calls == 1 && !strcmp(result.dhcp, "poll=EIO"));

    poll_calls = 0;
    receiving = &client;
    poll_error = ENOMEM;
    assert(!run_dhcp(&config, &config, &client, &transport, &result, NULL));
    assert(replies == 2 && poll_calls == 2 && client.state == NP_DHCP_BOUND && client.lease.acquired_ms == 3002);
    client.state = NP_DHCP_RENEWING;
    client.next_ms = 3005;
    poll_error = EAGAIN;
    assert(wait_dhcp(7, &client, -1) == 1 && delay_ms == 1);
    return 0;
}
