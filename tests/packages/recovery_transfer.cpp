#include "modules/boot/recovery_transfer.hpp"

#include <algorithm>
#include <cassert>
#include <mutex>
#include <thread>

namespace
{
struct Status
{
    bool success{true};

    explicit operator bool() const
    {
        return success;
    }
};

struct Gate
{
    std::mutex mutex;
    static inline std::atomic<unsigned> arrivals{};

    struct Guard
    {
        explicit Guard(Gate& gate)
            : lock(gate.mutex, std::defer_lock)
        {
            ++arrivals;
            lock.lock();
        }

        Status status() const
        {
            return {};
        }

        std::unique_lock<std::mutex> lock;
    };
};

struct Device
{
    std::array<std::byte, 8192> disk{};
    std::atomic<bool> blocked{};

    Status read_blocks(std::size_t first, std::span<std::byte> out)
    {
        std::copy_n(disk.begin() + first * 512, out.size(), out.begin());
        return {};
    }

    Status write_blocks(std::size_t first, std::span<const std::byte> in)
    {
        // Admit a diagnostic read and a flush between patching and submission.
        if (!first)
        {
            blocked = true;
            while (Gate::arrivals < 3)
            {
                std::this_thread::yield();
            }
        }
        std::copy(in.begin(), in.end(), disk.begin() + first * 512);
        return {};
    }
};
} // namespace

int main()
{
    Device device;
    os::boot::raw::Transfer<Gate, Status> transfer;
    std::array<std::byte, 6000> data{};
    data.fill(std::byte{7});
    std::thread writer([&] { assert(transfer.write(device, 1, data)); });
    while (!device.blocked)
    {
        std::this_thread::yield();
    }
    std::array<std::byte, 512> read{};
    std::thread reader([&] { assert(transfer.read(device, 256, read)); });
    assert(transfer.flush(
        [&]
        {
            assert(std::equal(data.begin(), data.end(), device.disk.begin() + 1));
            return Status{};
        },
        true
    ));
    writer.join();
    reader.join();
    assert(!transfer.dirty());
    assert(std::equal(read.begin(), read.end(), data.begin()));
    assert(device.disk[0] == std::byte{} && device.disk[data.size() + 1] == std::byte{});
}
