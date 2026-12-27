#include "drivers/display/ramfb.cpp"

#include <cassert>

namespace ok::arch
{
u64 ticks{};

Result<u64> monotonic_nanoseconds()
{
    return ticks += 250'000'000;
}
} // namespace ok::arch

int main()
{
    Config config{};
    DmaAccess access{};
    unsigned notifications = 0;
    auto notify = [&](uptr address)
    {
        assert(address == reinterpret_cast<uptr>(&access));
        assert(bswap32(access.length) == config_bytes);
        assert(bswap64(access.address) == reinterpret_cast<uptr>(&config));
        ++notifications;
    };
    assert(!submit_dma(access, 2, config, notify));
    assert(arch::ticks == 1'250'000'000 && notifications == 1);
    assert(!submit_dma(access, 3, config, notify) && notifications == 1);
    access.control = 0;
    assert(submit_dma(
        access,
        4,
        config,
        [&](uptr address)
        {
            notify(address);
            access.control = 0;
        }
    ));
    assert(notifications == 2);
}
