#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>

enum scenario
{
    BAD_FIRST,
    OVERFLOW,
    REPLY,
    HALF_CLOSED,
    CLOSED_OPEN,
    LATE_OPEN,
    LATE_DISABLED,
    OPEN_AT_RECEIVE,
    DISABLED_AT_RECEIVE,
    ACK_AND_CLOSE,
    TARGET_GONE,
    SPLIT_ACK_AND_CLOSE,
    HOLDER_GONE,
    EXIT_UNCONFIRMED,
    POLL_PRESSURE,
    POLL_EXPIRY
};

static enum scenario scenario;
static int polls, closes, received, writable, killed, elapsed, sleeps;

static int test_kill(pid_t pid, int number)
{
    assert(pid == 77 && (number == 0 || number == SIGKILL));
    killed += number == SIGKILL;
    if (!number && scenario == HOLDER_GONE)
    {
        errno = ESRCH;
        return -1;
    }
    return 0;
}

static int test_sleep(const struct timespec* pause, struct timespec* remaining)
{
    int delay = sleeps && scenario == POLL_EXPIRY ? 7 : 50;
    assert(!remaining && !pause->tv_sec && pause->tv_nsec == delay * 1000000L);
    elapsed += delay;
    ++sleeps;
    return 0;
}

static int test_close(int fd)
{
    assert(fd == 25);
    ++closes;
    return 0;
}

static int test_poll(struct pollfd* fds, nfds_t count, int timeout);

#define kill test_kill
#define close test_close
#define geteuid() 0
#define getegid() 0
#define poll test_poll
#define nanosleep test_sleep
#define main seatd_main
#include "../apps/seatd/main.c"
#undef main
#undef poll
#undef nanosleep
#undef getegid
#undef geteuid
#undef close
#undef kill

int st_listen(void)
{
    return 24;
}

int st_clock(uint64_t* now)
{
    *now = 100 + elapsed;
    return 0;
}

int ok_accept4(int fd, struct ok_sockaddr_un* address, ok_socklen_t* length, int flags)
{
    assert(fd == 24 && !address && !length && flags == (OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC));
    if (polls > 1)
    {
        errno = EAGAIN;
        return -1;
    }
    if (scenario == POLL_PRESSURE)
    {
        elapsed += 20;
    }
    return 25;
}

int st_peer(int fd, struct ok_ucred* peer)
{
    assert(fd == 25);
    *peer = (struct ok_ucred){.pid = 77};
    return 0;
}

ssize_t st_receive(int fd, void* data, size_t size)
{
    const char* request = scenario == LATE_OPEN || scenario == OPEN_AT_RECEIVE || scenario == CLOSED_OPEN
                              ? "OKSEAT1 OPEN\n"
                          : scenario == REPLY || scenario == POLL_PRESSURE ? "OKSEAT1 STATUS\n"
                                                                           : "OKSEAT1 DISABLED grant=1\n";
    assert(fd == 25 && size >= strlen(request));
    ++received;
    if (scenario == OPEN_AT_RECEIVE)
    {
        elapsed = CONTROL_MS;
    }
    if (scenario == DISABLED_AT_RECEIVE || scenario == SPLIT_ACK_AND_CLOSE)
    {
        if (received == 1)
        {
            memcpy(data, request, strlen(request) - 1);
            return (ssize_t)strlen(request) - 1;
        }
        assert(received == 2);
        if (scenario == DISABLED_AT_RECEIVE)
        {
            elapsed = SB_DISABLE_MS;
        }
        request = "\n";
    }
    else if (received > 1 || scenario == HALF_CLOSED)
    {
        errno = EAGAIN;
        return -1;
    }
    memcpy(data, request, strlen(request));
    return (ssize_t)strlen(request);
}

ssize_t st_send(int fd, const void* bytes, size_t size)
{
    assert((scenario == REPLY || scenario == POLL_PRESSURE) && fd == 25 && bytes && size);
    if (scenario == POLL_PRESSURE)
    {
        return (ssize_t)size;
    }
    if (writable)
    {
        return (ssize_t)size;
    }
    errno = EAGAIN;
    return -1;
}

static int test_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(count == CONNECTIONS + 1 && fds[0].fd == 24);
    switch (++polls)
    {
        case 1:
            assert(timeout == -1);
            if (scenario == POLL_PRESSURE || scenario == POLL_EXPIRY)
            {
                errno = ENOMEM;
                return -1;
            }
            fds[0].revents = POLLIN;
            return 1;
        case 2:
            assert(fds[1].fd == 25 && timeout == CONTROL_MS);
            if (scenario == CLOSED_OPEN)
            {
                fds[1].revents = POLLIN | POLLERR;
                return 1;
            }
            if (scenario == POLL_PRESSURE || scenario == POLL_EXPIRY)
            {
                assert(sleeps == 1);
                if (scenario == POLL_EXPIRY)
                {
                    elapsed += CONTROL_MS - 7;
                }
                errno = EAGAIN;
                return -1;
            }
            if (scenario == HALF_CLOSED || scenario == LATE_DISABLED
                || (scenario >= DISABLED_AT_RECEIVE && scenario <= EXIT_UNCONFIRMED))
            {
                struct sb_actions actions = {0};
                struct connection* c = &connections[0];
                c->deadline = 0;
                c->slot = sb_open(&broker, 77, 0, 0, 100, &actions);
                assert(c->slot == 0);
                if (scenario == HALF_CLOSED)
                {
                    fds[1].revents = POLLERR;
                    return 1;
                }
                int error;
                if (scenario == TARGET_GONE)
                {
                    int target = sb_open(&broker, 78, 0, 0, 100, &actions);
                    assert(target == 1 && !sb_switch(&broker, broker.clients[target].id, 100, &actions, &error));
                    sb_closed(&broker, target, 0, 100, &actions);
                }
                else
                {
                    assert(!sb_revoke(&broker, 100, &actions, &error));
                }
                elapsed = SB_DISABLE_MS - 1;
                if (scenario == ACK_AND_CLOSE || scenario == SPLIT_ACK_AND_CLOSE || scenario == TARGET_GONE)
                {
                    fds[1].revents = POLLIN | POLLERR;
                    return 1;
                }
                if (scenario == LATE_DISABLED || scenario == HOLDER_GONE || scenario == EXIT_UNCONFIRMED)
                {
                    elapsed = SB_DISABLE_MS;
                }
            }
            if (scenario == LATE_OPEN)
            {
                elapsed = CONTROL_MS;
            }
            if (scenario == OVERFLOW)
            {
                struct connection* c = &connections[0];
                c->queued = OUTPUT;
                assert(queue_text(c, "x", 1) < 0);
                assert(queue_text(c, "x", 1) < 0);
                return 0;
            }
            fds[1].revents = POLLIN;
            return 1;
        default:
            if (polls == 3 && (scenario == DISABLED_AT_RECEIVE || scenario == SPLIT_ACK_AND_CLOSE))
            {
                assert(fds[1].fd == 25 && timeout == 1 && received == 1);
                fds[1].revents = scenario == SPLIT_ACK_AND_CLOSE ? POLLIN | POLLERR : POLLIN;
                return 1;
            }
            if (scenario == EXIT_UNCONFIRMED && polls == 3)
            {
                assert(timeout == 50 && killed == 1);
                elapsed += SB_EXIT_MS;
                return 0;
            }
            if (scenario == HOLDER_GONE || scenario == EXIT_UNCONFIRMED)
            {
                assert(killed == 1 && broker.clients[0].state == SB_FREE && !for_slot(0));
            }
            if (scenario == ACK_AND_CLOSE || scenario == SPLIT_ACK_AND_CLOSE || scenario == TARGET_GONE)
            {
                assert(!killed && broker.clients[0].state == SB_FREE && broker.active == -1);
            }
            if (scenario == HALF_CLOSED || scenario == LATE_DISABLED || scenario == DISABLED_AT_RECEIVE)
            {
                assert(killed == 1 && broker.clients[0].state == SB_KILLING && timeout == 50);
                assert(closes == (scenario == HALF_CLOSED));
                errno = EIO;
                return -1;
            }
            if (scenario == REPLY && !writable)
            {
                assert(!closes && fds[1].fd == 25 && fds[1].events == POLLOUT);
                writable = 1;
                fds[1].revents = POLLOUT;
                return 1;
            }
            assert(closes == 1 && fds[1].fd == -1 && timeout == -1);
            errno = EIO;
            return -1;
    }
}

int main(void)
{
    for (scenario = BAD_FIRST; scenario <= POLL_EXPIRY; ++scenario)
    {
        polls = closes = received = writable = killed = elapsed = sleeps = 0;
        int split = scenario == DISABLED_AT_RECEIVE || scenario == SPLIT_ACK_AND_CLOSE;
        assert(seatd_main(1, 0, 0) == 1 && polls == 3 + writable + split + (scenario == EXIT_UNCONFIRMED));
        assert(closes == (scenario != LATE_DISABLED && scenario != DISABLED_AT_RECEIVE));
        if (scenario == POLL_PRESSURE || scenario == POLL_EXPIRY)
        {
            assert(sleeps == 2 && received == (scenario == POLL_PRESSURE));
        }
        else if (scenario == LATE_OPEN || scenario == OPEN_AT_RECEIVE || scenario == CLOSED_OPEN)
        {
            assert(received == (scenario == OPEN_AT_RECEIVE) && !broker.enables);
        }
        else
        {
            assert(received == split + (scenario != OVERFLOW && scenario != HALF_CLOSED));
        }
    }
    return 0;
}
