// Fail publication of the third device with earlier queues still running.
#include <ok/core/module_services.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/virtio/transport.hpp"

#include <cassert>

namespace os::drivers::virtio
{
unsigned claimed, published_count, resets[4], kicks;
bool pinned;

struct TestTransport
{
    unsigned index{};
    bool resetting{};

    u8 status() const
    {
        if (!resetting)
        {
            return status_driver_ok;
        }
        return ++resets[index] > 2 && index != 1 ? 0 : status_driver_ok;
    }

    void status(u8 value)
    {
        resetting = !value;
    }

    void config8(u32, u8)
    {
    }

    u8 config8(u32) const
    {
        return 0;
    }

    ok::Status setup(u16, u16, void*, void*, void*)
    {
        return {};
    }

    void notify(u16)
    {
        ++kicks;
    }

    bool acknowledge()
    {
        return false;
    }

    void enable_interrupts()
    {
    }

    ok::Result<ok::interrupt::PlatformLine> interrupt_line() const
    {
        return ok::Status::unsupported();
    }
};

ok::Status discover(TestTransport& transport, u32, usize)
{
    transport.index = claimed++;
    return {};
}

ok::Status negotiate(TestTransport&)
{
    return {};
}
} // namespace os::drivers::virtio

#define Transport TestTransport
#include "../../drivers/input/virtio_input.cpp"
#undef Transport

namespace ok
{
Status arch::initialize_clock()
{
    return {};
}

Result<u64> arch::monotonic_nanoseconds()
{
    static u64 now;
    return now += 1'000'000'000;
}

Result<void*> native_module_allocate(const NativeModuleContext&, usize, AllocationContext)
{
    vio::pinned = true;
    return &vio::pinned;
}

Status native_module_free(const NativeModuleContext&, void*, usize)
{
    vio::pinned = false;
    return {};
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return ++vio::published_count == 3 ? Status::fault("publication failed") : Status::success();
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    return {};
}

namespace interrupt
{
bool platform_irqs_started()
{
    return false;
}

Status bind_platform_irq(IrqLine, IrqTrigger, IrqHandler, void*)
{
    return Status::unsupported();
}

Status unbind_platform_irq(IrqLine, IrqHandler, void*)
{
    return {};
}
} // namespace interrupt
} // namespace ok

int main()
{
    NativeModuleContext context{};
    assert(!init(context));
    assert(vio::kicks == 3 && vio::pinned);
    assert(vio::resets[0] == 3 && vio::resets[1] > 3 && vio::resets[2] == 3 && !vio::resets[3]);
}
