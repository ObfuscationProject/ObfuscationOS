#include "fairness.hpp"
#include "runtime/poller.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>

#include <sys/epoll.h>
#include <unistd.h>

static int wait_error;

extern "C" int __real_epoll_wait(int, epoll_event*, int, int);

extern "C" int __wrap_epoll_wait(int fd, epoll_event* events, int limit, int timeout)
{
    if (wait_error)
    {
        errno = wait_error;
        return -1;
    }
    // The seven readers acquire fresh tokens in registration order. Truncate only after sorting.
    std::array<epoll_event, 256> ready;
    const int count = __real_epoll_wait(fd, ready.data(), ready.size(), timeout);
    if (count <= 0)
    {
        return count;
    }
    std::sort(ready.begin(), ready.begin() + count, [](auto a, auto b) { return a.data.u64 < b.data.u64; });
    std::copy_n(ready.begin(), std::min(count, limit), events);
    return std::min(count, limit);
}

int main(int argc, char**)
{
    if (argc == 1)
    {
        pace::io_context io;
        int sockets[busy_readers + 1][2];
        for (unsigned i = 0; i <= busy_readers; ++i)
        {
            auto& pair = sockets[i];
            const bool single = i == busy_readers;
            assert(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) == 0);
            const auto data = reader_data(single);
            assert(::write(pair[0], data.data(), data.size()) == static_cast<ssize_t>(data.size()));
            io.spawn(serve_reader(io, pair[1], single));
        }
        io.run();
        for (auto& pair : sockets)
        {
            ::close(pair[0]);
            ::close(pair[1]);
        }
        return 0;
    }

    pace::poller poller(true);
    std::array<pace::poll_event, 1> events;
    for (int round = 0; round < 2; ++round)
    {
        wait_error = ENOMEM;
        const auto start = std::chrono::steady_clock::now();
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            assert(poller.wait(events, 0) == 0);
        }
        assert(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(3));
        if (round == 0)
        {
            wait_error = 0;
            assert(poller.wait(events, 0) == 0);
        }
    }
    for (int error : {ENOMEM, EBADF})
    {
        wait_error = error;
        try
        {
            poller.wait(events, 0);
            assert(false);
        }
        catch (const std::system_error& e)
        {
            assert(e.code().value() == error);
        }
    }
}
