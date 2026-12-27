#include "drivers/display/ramfb.cpp"

#include <cassert>

namespace ok::arch
{
u64 ticks{};
bool failed{};

Result<u64> monotonic_nanoseconds()
{
    if (failed)
    {
        return Status::io_error("clock");
    }
    return ticks += 250'000'000;
}
} // namespace ok::arch

static ok::KernelTimer* armed;

bool ok::native_module_timer_arm(const NativeModuleContext&, KernelTimer& timer, u64 deadline)
{
    timer.deadline = deadline;
    armed = &timer;
    return false;
}

int main()
{
    Activation activation;
    activation.selector = 2;
    activation.rescue.address = bswap64(0x8000);
    Config config{};
    unsigned notifications = 0;
    auto notify = [&](uptr address)
    {
        auto& access = activation.dma;
        assert(address == reinterpret_cast<uptr>(&access));
        assert(bswap32(access.length) == config_bytes);
        auto* sent = reinterpret_cast<Config*>(bswap64(access.address));
        assert(sent == (notifications == 0 ? &config : &activation.rescue));
        ++notifications;
    };
    assert(!activation.activate(config, notify) && notifications == 1 && armed == &activation.timer);
    assert(!activation.recover(notify) && notifications == 1);
    activation.dma.control = 0;
    assert(!activation.activate(config, notify) && notifications == 1);
    assert(!activation.recover(notify) && notifications == 2);
    assert(!activation.activate(config, notify));
    activation.dma.control = bswap32(dma_error);
    assert(!activation.recover(notify) && notifications == 3);
    activation.dma.control = 0;
    assert(activation.recover(notify));
    assert(activation.activate(config, [&](uptr) { activation.dma.control = 0; }));

    /* A failed clock cannot drive the timer. Model separate service passes. */
    Activation abandoned;
    notifications = 0;
    assert(!abandoned.activate(config, [&](uptr) { arch::failed = true; }));
    assert(armed == &abandoned.timer && armed->deadline > 0 && abandoned.pending);
    abandoned.dma.control = 0;
    auto restore = [&](uptr)
    {
        assert(bswap64(abandoned.dma.address) == reinterpret_cast<uptr>(&abandoned.rescue));
        ++notifications;
    };
    assert(!abandoned.activate(config, restore) && !notifications);
    assert(!abandoned.recover(restore) && notifications == 1 && abandoned.pending);
    assert(!abandoned.recover(restore) && notifications == 1);
    abandoned.dma.control = 0;
    assert(abandoned.recover(restore) && !abandoned.pending);
}
