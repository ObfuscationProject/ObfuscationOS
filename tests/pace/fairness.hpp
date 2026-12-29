#pragma once

#include <stdexcept>
#include <string>

#include <sys/socket.h>

#include <pace/runtime/io_context.hpp>

namespace
{
constexpr unsigned busy_readers = 6;
constexpr unsigned read_limit = 16;

std::string reader_data(bool single)
{
    return single ? "!" : std::string(2 * read_limit, 'x');
}

pace::task<void> serve_reader(pace::io_context& io, int fd, bool single)
{
    // Take one byte per notification so the busy readers stay ready throughout the bound.
    for (unsigned turn = 0; turn < read_limit; ++turn)
    {
        co_await io.wait_readable(fd);
        char byte;
        if (::recv(fd, &byte, 1, 0) != 1 || byte != (single ? '!' : 'x'))
        {
            throw std::runtime_error("unexpected reader data");
        }
        if (single)
        {
            io.stop();
            co_return;
        }
    }
    throw std::runtime_error("single byte starved for " + std::to_string(read_limit) + " busy reads");
}
} // namespace
