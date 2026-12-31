// Exercise the real reactor and coroutine retirement without a device or a network.
#define PACE_EVENT_QUEUE_MODEL
#include "runtime/poller_obfuscation.cpp"

#include <cassert>
#include <cerrno>

namespace pace
{
namespace
{
struct model
{
    static constexpr std::int64_t unsupported = 95;
    static inline int unsupported_sends = 0;
    static inline std::uint64_t id = 1ULL << 32;
    static inline bool cancelled = false;
    static inline std::uint64_t watch_token = 0;
    std::uint64_t ready = 0;
    std::int64_t result = 0;

    std::uint64_t next_id()
    {
        return ++id;
    }

    void check_process() const
    {
    }

    void watch(int fd, bool read, bool write, std::uint64_t token)
    {
        assert(fd == 8 && read && !write);
        watch_token = token;
    }

    void unwatch(int)
    {
        watch_token = 0;
    }

    void wake()
    {
    }

    void drain()
    {
    }

    int local_errno(std::int64_t error)
    {
        assert(error == 125);
        return ECANCELED;
    }

    bool send(std::uint64_t operation, int fd, void* bytes, unsigned size, int flags)
    {
        assert(size == 2 && (flags & MSG_NOSIGNAL));
        if (fd == 9)
        {
            ++unsupported_sends;
            ready = operation;
            result = -unsupported;
            return true;
        }
        assert(fd == 7);
        assert(static_cast<char*>(bytes)[1] == 'b');
        ready = operation;
        result = 1;
        return true;
    }

    bool receive(std::uint64_t operation, int, void*, unsigned, int)
    {
        ready = operation;
        result = -125;
        return true;
    }

    void cancel(std::uint64_t operation)
    {
        assert(ready == operation && operation > UINT32_MAX);
        cancelled = true;
    }

    bool accept(std::uint64_t, int, int flags)
    {
        assert(flags == (SOCK_NONBLOCK | SOCK_CLOEXEC));
        return false;
    }

    bool connect(std::uint64_t, int, sockaddr*, socklen_t)
    {
        return false;
    }

    bool sendv(std::uint64_t operation, int, std::span<iovec> spans, int flags)
    {
        assert(spans.size() == 2 && spans[1].iov_len == 1 && (flags & MSG_NOSIGNAL));
        ready = operation;
        result = 2;
        return true;
    }

    bool send_to(std::uint64_t, int, msghdr&, int)
    {
        return false;
    }

    bool receive_from(std::uint64_t, int, msghdr&)
    {
        return false;
    }

    template <class Complete>
    std::size_t wait(std::span<poll_event>, int, Complete complete)
    {
        if (ready && (result >= 0 || result == -unsupported || cancelled))
        {
            complete(std::exchange(ready, 0), result);
        }
        return 0;
    }
};

task<void> exercise(io_context& io, bool& done)
{
    char bytes[] = "ab";
    auto refused = co_await socket_io{io, 7, socket_opcode::accept};
    assert(!refused.supported);
    auto sent = co_await socket_io{io, 7, socket_opcode::send, bytes, 2};
    assert(sent.supported && !sent.error && sent.value == 1);
    // The queue refuses this socket late, then is not asked again.
    for (int i = 0; i < 2; ++i)
    {
        auto local = co_await socket_io{io, 9, socket_opcode::send, bytes, 2};
        assert(!local.supported && model::unsupported_sends == 1);
    }
    iovec spans[] = {{bytes, 1}, {bytes + 1, 1}};
    msghdr message{};
    message.msg_iov = spans;
    message.msg_iovlen = 2;
    auto gathered = co_await socket_io{io, 7, socket_opcode::send_message, &message};
    assert(gathered.supported && !gathered.error && gathered.value == 2);
    message.msg_controllen = 1;
    auto ancillary = co_await socket_io{io, 7, socket_opcode::send_message, &message};
    assert(!ancillary.supported);
    io.post([&io] { io.cancel(7); });
    auto received = co_await socket_io{io, 7, socket_opcode::receive, bytes, 2};
    assert(received.error.code() == std::errc::operation_canceled && model::cancelled);
    done = true;
    io.stop();
}
} // namespace

std::unique_ptr<poller_backend> make_obfuscation_poller()
{
    return std::make_unique<obfuscation_poller<model>>();
}
} // namespace pace

int main()
{
    pace::obfuscation_poller<pace::model> poller;
    poller.update(8, true, false, 1ULL << 40);
    assert(pace::model::watch_token == (1ULL << 40));
    poller.update(8, false, false, 1);
    assert(!pace::model::watch_token);
    try
    {
        poller.update(8, true, false, UINT64_MAX);
        assert(false);
    }
    catch (const std::invalid_argument&)
    {
    }
    pace::io_context io(pace::io_backend::obfuscation);
    assert(io.backend() == pace::io_backend::obfuscation);
    bool done = false;
    io.spawn(pace::exercise(io, done));
    io.run();
    assert(done);
}
