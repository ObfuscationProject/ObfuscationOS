#include <ok/display/device.hpp>
#include "display_shutdown.hpp"

#include <cassert>

namespace ok::display
{
bool platform_busy, finished;

Status settle_rescue_console(bool finish)
{
    finished = finish;
    return platform_busy ? Status::busy() : Status{};
}
} // namespace ok::display

#define OS_RAMFB_HOSTED_PORTS
#include "../../drivers/display/ramfb.cpp"

namespace
{
u16 file;
unsigned pos, writes;
DmaAccess* transfer;
KernelTimer* armed;

void select(u16 index)
{
    pos = 0;
    file = index;
}

u8 read8()
{
    unsigned i = pos++;
    if (!file)
    {
        return "QEMU"[i];
    }
    if (file == 2)
    {
        return i == 7 ? 42 : 0;
    }
    if (i == 3)
    {
        return 1;
    }
    if (i == 9)
    {
        return 2;
    }
    if (i >= 12 && i < 21)
    {
        return "etc/ramfb"[i - 12];
    }
    return 0;
}

void write_dma_address(uptr address)
{
    ++writes;
    transfer = reinterpret_cast<DmaAccess*>(address);
}

u64 target()
{
    return bswap64(reinterpret_cast<Config*>(bswap64(transfer->address))->address);
}

void tick()
{
    auto* timer = armed;
    armed = nullptr;
    timer->callback(timer);
}
} // namespace

namespace ok
{
Result<u64> arch::monotonic_nanoseconds()
{
    static u64 time;
    return time += 200'000'000;
}

bool native_module_timer_arm(const NativeModuleContext&, KernelTimer& timer, u64)
{
    armed = &timer;
    return false;
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return {};
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    return {};
}
} // namespace ok

int main()
{
    NativeModuleContext context{};
    assert(init(context));
    assert(display_shutdown && display_shutdown(TestPhase::capability));
    display::platform_busy = true;
    assert(!ramfb.activate() && !writes);
    assert(!display_shutdown(TestPhase::preflight) && !display::finished);
    display::platform_busy = false;
    assert(!ramfb.activate() && armed && target() == reinterpret_cast<uptr>(ramfb.framebuffer()));
    tick();
    assert(!ramfb.activate() && !exit(context) && writes == 1);
    transfer->control = 0;
    tick();
    assert(writes == 2 && target() == 42 && !exit(context));
    assert(!display_shutdown(TestPhase::stop) && !display::finished);
    transfer->control = bswap32(dma_error);
    tick();
    assert(writes == 3 && target() == 42);
    transfer->control = 0;
    tick();
    assert(!armed);
    display::platform_busy = true;
    assert(!exit(context) && display::finished);
    display::platform_busy = false;
    assert(display_shutdown(TestPhase::preflight) && !display::finished);
    assert(display_shutdown(TestPhase::stop) && display::finished);
    assert(!ramfb.activate() && writes == 3);
    assert(exit(context));
}
