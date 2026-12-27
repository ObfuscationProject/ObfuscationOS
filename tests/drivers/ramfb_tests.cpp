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

static ok::KernelTimer* armed;

bool ok::native_module_timer_arm(const NativeModuleContext&, KernelTimer& timer, u64)
{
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
}
