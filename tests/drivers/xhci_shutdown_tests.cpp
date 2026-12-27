#include "drivers/pci/pci.hpp"
#include "module_shutdown_model.hpp"

namespace os::drivers::pci
{
struct TestFunction
{
    inline static u32 regs[512]{};
    inline static u32 bar0{0x1000};
    inline static bool owned{true};

    ok::Status find_class(u8, u8, u8, usize)
    {
        return {};
    }

    ok::Status configure_bars()
    {
        regs[0] = 0x40;
        regs[1] = 8;
        regs[6] = 0x100;
        regs[5] = 0x200;
        return {};
    }

    uptr bar(u8) const
    {
        return reinterpret_cast<uptr>(regs);
    }

    u32 config32(u16 offset) const
    {
        if (offset == 0x10)
        {
            return bar0;
        }
        return offset == 4 ? (owned ? 0x406 : 0) : 0x0c033000;
    }
};
} // namespace os::drivers::pci

#define Function TestFunction
#include "drivers/usb/xhci.cpp"
#undef Function

namespace
{
using Pci = os::drivers::pci::TestFunction;
unsigned stuck;
u64 ticks;
} // namespace

namespace ok::arch
{
Status initialize_clock()
{
    return {};
}

Result<u64> monotonic_nanoseconds()
{
    auto& command = Pci::regs[16];
    auto& status = Pci::regs[17];
    if (command & 2)
    {
        if (stuck != 2)
        {
            command = 0;
        }
        status = stuck == 3 ? 1u << 11 : 1;
    }
    else if (stuck != 1 && !(status & (1u << 11)))
    {
        status = command & 1 ? 0 : 1;
    }
    return ticks += 2'000'000'000;
}
} // namespace ok::arch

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

int main()
{
    using enum ModuleShutdownPhase;
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !ticks);
    refuse_registration = false;
    assert(init(context) && registered_shutdown);
    Pci::owned = false;
    assert(!registered_shutdown(capability));
    Pci::owned = true;
    Pci::bar0 = 0x2000;
    assert(!registered_shutdown(capability));
    Pci::bar0 = 0x1000;
    Pci::regs[17] = 4;
    assert(!registered_shutdown(preflight));
    Pci::regs[17] = 0;
    const auto before = ticks;
    assert(registered_shutdown(capability) && registered_shutdown(preflight) && ticks == before);
    const auto ring = memory_.segment.base;
    assert(registered_shutdown(stop) && Pci::regs[16] == 0 && Pci::regs[17] == 1);
    assert(memory_.segment.base == ring && ring);
    assert(host.control(0, {}, {}).code() == StatusCode::no_device);
    assert(host.start_interrupt(0).code() == StatusCode::no_device);
    assert(host.interrupt(0, {}).status().code() == StatusCode::no_device);
    for (unsigned fault = 1; fault <= 3; ++fault)
    {
        Xhci controller;
        stuck = 0;
        assert(controller.initialize());
        stuck = fault;
        assert(controller.shutdown(stop).code() == StatusCode::io_error);
        assert(controller.start_interrupt(0).code() == StatusCode::no_device);
    }
}
