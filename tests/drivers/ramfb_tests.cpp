#include "module_shutdown_model.hpp"
#define OS_RAMFB_HOSTED_PORTS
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

namespace
{
u16 selector;
usize offset, submissions;
bool stall, refused;
u64 visible;

void select(u16 file)
{
    selector = file;
    offset = 0;
}

u8 read8()
{
    ++offset;
    if (!selector)
    {
        return "QEMU"[offset - 1];
    }
    if (selector == 0x19)
    {
        if (offset == 4)
        {
            return 1;
        }
        if (offset == 10)
        {
            return 2;
        }
        if (offset >= 13 && offset < 13 + sizeof("etc/ramfb"))
        {
            return "etc/ramfb"[offset - 13];
        }
        return 0;
    }
    assert(selector == 2);
    return offset == 7 ? 0x80 : 0;
}

void write_dma_address(uptr address)
{
    ++submissions;
    auto& access = *reinterpret_cast<DmaAccess*>(address);
    auto& config = *reinterpret_cast<Config*>(bswap64(access.address));
    visible = bswap64(config.address);
    if (!stall)
    {
        access.control = refused ? bswap32(dma_error) : 0;
    }
}
} // namespace

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return {};
}

static ok::KernelTimer* armed;

bool ok::native_module_timer_arm(const NativeModuleContext&, KernelTimer& timer, u64 deadline)
{
    timer.deadline = deadline;
    armed = &timer;
    return false;
}

int main()
{
    NativeModuleContext context{};
    using enum ModuleShutdownPhase;
    refuse_registration = true;
    assert(!init(context) && !offset);
    refuse_registration = false;
    assert(init(context) && registered_shutdown);
    auto* backing = ramfb.framebuffer();
    assert(ramfb.activate() && visible == reinterpret_cast<uptr>(backing));
    assert(ramfb.deactivate());
    assert(registered_shutdown(capability) && registered_shutdown(preflight) && submissions == 1);
    assert(registered_shutdown(stop) && visible == 0x8000 && submissions == 2);
    assert(ramfb.framebuffer() == backing && !ramfb.activate());
    RamFb rejected;
    assert(rejected.initialize(context) && rejected.activate() && rejected.deactivate());
    refused = true;
    assert(rejected.shutdown(stop).code() == StatusCode::io_error && !armed);
    refused = false;
    RamFb failed;
    assert(failed.initialize(context) && failed.activate() && failed.deactivate());
    stall = true;
    assert(!failed.shutdown(stop) && failed.pending() && !armed && !failed.activate());
    RamFb pending;
    assert(pending.initialize(context) && !pending.activate() && !pending.shutdown(capability));
    stall = false;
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
