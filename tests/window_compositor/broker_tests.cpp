// The compositor's side of seatd, over a socket pair with a scripted lease.
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace
{
int seatd = -1, answers[4], asked;
const char* script;

int model_socket(int, int, int)
{
    int ends[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, ends));
    seatd = ends[1];
    return ends[0];
}

void say(const char* text)
{
    assert(write(seatd, text, strlen(text)) == static_cast<ssize_t>(strlen(text)));
}

int model_connect(int, const sockaddr*, socklen_t)
{
    say(script);
    return 0;
}

int model_peer(int, int, int, ucred* peer, socklen_t*)
{
    peer->uid = 0;
    return 0;
}

// Each ACQUIRE takes the next answer, 0 or an errno.
template <typename Lease>
int model_acquire(int, unsigned long, Lease* lease)
{
    errno = answers[asked++];
    lease->generation = 9;
    return errno ? -1 : 0;
}
} // namespace

#define socket model_socket
#define connect model_connect
#define getsockopt model_peer
#define ioctl model_acquire
#include "../../apps/window-compositor/broker.hpp"
#undef socket
#undef connect
#undef getsockopt
#undef ioctl

namespace
{
#define GRANT "OKSEAT1 OPENED id=3\nOKSEAT1 ENABLE grant=5\n"

void heard(const char* expected)
{
    char line[512]{};
    const auto count = read(seatd, line, sizeof(line) - 1);
    if (count < 0)
    {
        line[0] = 0;
    }
    if (strcmp(line, expected) != 0)
    {
        fprintf(stderr, "expected:\n%sheard:\n%s", expected, line);
        abort();
    }
}

bool take(ok::screen::Broker& broker, const char* said, int first = 0, int second = 0)
{
    if (seatd >= 0)
    {
        close(seatd);
    }
    script = said;
    asked = 0;
    answers[0] = first;
    answers[1] = second;
    ok_seat_lease lease{};
    return broker.take(0, lease);
}

// How a lease ends, and what seatd is told of it.
void end(bool withdrawn, bool revoked, const char* expected)
{
    ok::screen::Broker broker;
    assert(take(broker, GRANT) && asked == 1);
    broker.shown();
    broker.shown();
    heard("OKSEAT1 OPEN\nOKSEAT1 ACQUIRED grant=5 generation=9\n");
    say("OKSEAT1 DISABLE grant=4\n"); // an older grant's
    assert(!broker.withdrawn());
    if (withdrawn)
    {
        say("OKSEAT1 DISABLE grant=5\n");
        assert(broker.withdrawn());
    }
    broker.released(revoked);
    heard(expected);
}
} // namespace

int main()
{
    end(false, false, "");
    end(true, false, "OKSEAT1 DISABLED grant=5\n");
    end(false, true, "OKSEAT1 REVOKED grant=5\n");
    // The rescue chord inside a handoff cancels it.
    end(true, true, "OKSEAT1 REVOKED grant=5\nOKSEAT1 DISABLED grant=5\n");
    {
        // A refused lease is given back, and the next grant is waited for.
        ok::screen::Broker broker;
        assert(take(broker, GRANT "OKSEAT1 DISABLE grant=5\nOKSEAT1 ENABLE grant=6\n", EBUSY) && asked == 2);
        broker.shown();
        heard(
            "OKSEAT1 OPEN\nOKSEAT1 ACQUIRE-FAILED grant=5 errno=16\nOKSEAT1 DISABLED grant=5\n"
            "OKSEAT1 ACQUIRED grant=6 generation=9\n"
        );
    }
    {
        ok::screen::Broker broker;
        assert(!take(broker, "OKSEAT1 OPENED id=3\nOKSEAT1 DISABLE grant=5\n") && !asked);
    }
    puts("WINDOW_COMPOSITOR_BROKER_PASS");
    return 0;
}
