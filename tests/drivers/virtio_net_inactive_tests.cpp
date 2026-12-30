#include <ok/arch/clock.hpp>
#include <ok/arch/pci_config.hpp>
#include <ok/interrupt/platform.hpp>
#include "drivers/virtio/net.cpp"
#include "drivers/virtio/net_module.cpp"
#include "module_shutdown_model.hpp"
#include "traffic_model.hpp"

#include <cstdio>
#include <cstdlib>
#include <type_traits>

namespace
{
ok::usize checks{}, clock_calls{};

void check(bool passed)
{
    ++checks;
    if (!passed)
    {
        std::fprintf(stderr, "NET_INACTIVE_FAIL check=%zu\n", checks);
        std::abort();
    }
}
} // namespace

namespace ok::arch
{
u32 pci_config_read(PciFunction, u16)
{
    std::abort();
}

void pci_config_write(PciFunction, u16, u32)
{
    std::abort();
}

void pci_config_update(PciFunction, u16, u32, u32)
{
    std::abort();
}

Status initialize_clock()
{
    std::abort();
}

Result<u64> monotonic_nanoseconds()
{
    ++clock_calls;
    return Status::not_initialized("hosted inactive-device test has no device clock");
}
} // namespace ok::arch

// The kernel's platform interrupt service, which an inactive device must not
// reach: every entry counts a call the test requires to stay zero.
namespace ok::interrupt
{
usize irq_calls{};

bool platform_irqs_started()
{
    ++irq_calls;
    return false;
}

Status bind_device_irq(DeviceBinding&, IrqLine, IrqTrigger)
{
    ++irq_calls;
    return Status::unsupported();
}

Status unbind_device_irq(DeviceBinding&)
{
    ++irq_calls;
    return Status::unsupported();
}

usize drain_platform_irqs()
{
    ++irq_calls;
    return 0;
}

bool wait_for_event(EventSequence&, usize, u64, IrqLine)
{
    ++irq_calls;
    return false;
}

void drive_events(EventSource)
{
    ++irq_calls;
}

void post_event(EventSource)
{
    ++irq_calls;
}

void count_device_wait(DeviceCompletion&)
{
    ++irq_calls;
}

Result<PlatformLine> virtio_mmio_line(usize)
{
    ++irq_calls;
    return Status::unsupported();
}

Result<PlatformLine> pci_intx_line(u8, u8, u8)
{
    ++irq_calls;
    return Status::unsupported();
}
} // namespace ok::interrupt

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass kind,
    std::string_view name,
    std::string_view interface,
    void* object
)
{
    check(
        kind == ModuleDeviceClass::network && name == "virtio-net0" && interface == "os.driver.ethernet.v4"
        && object == &ethernet
    );
    return {};
}

unsigned withdrawals{};

ok::Status ok::native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    ++withdrawals;
    return {};
}

int main()
{
    ok::NativeModuleContext context{};
    ok::refuse_registration = true;
    check(!init(context));
    ok::refuse_registration = false;
    check(init(context).ok() && ok::registered_shutdown);
    for (auto phase :
         {ok::ModuleShutdownPhase::capability, ok::ModuleShutdownPhase::preflight, ok::ModuleShutdownPhase::stop})
    {
        check(ok::registered_shutdown(phase).ok());
    }

    static_assert(!std::is_default_constructible_v<os::drivers::VirtioNetDevice>);
    static_assert(!std::is_copy_constructible_v<os::drivers::VirtioNetDevice>);
    static_assert(!std::is_move_constructible_v<os::drivers::VirtioNetDevice>);
    auto& device = os::drivers::virtio_net_device();
    std::array<std::byte, 1514> frame{};
    check(&device == &os::drivers::virtio_net_device());
    for (ok::usize turn = 0; turn < 8; ++turn)
    {
        check(!device.active() && device.transmit_credit() == 0);
        check(device.try_transmit(frame).code() == ok::StatusCode::not_initialized);
        check(device.transmit(frame).code() == ok::StatusCode::not_initialized);
        check(device.poll_transmit().status().code() == ok::StatusCode::not_initialized);
        check(device.poll_transmit(1).status().code() == ok::StatusCode::not_initialized);
        check(device.poll_transmit(0).status().code() == ok::StatusCode::invalid_argument);
        check(device.poll_transmit(9).status().code() == ok::StatusCode::invalid_argument);
        check(device.receive(frame).status().code() == ok::StatusCode::not_initialized);
        check(device.poll_receive().status().code() == ok::StatusCode::not_initialized);
        check(device.poll_receive(1).status().code() == ok::StatusCode::not_initialized);
        check(device.poll_receive(0).status().code() == ok::StatusCode::invalid_argument);
        check(device.poll_receive(9).status().code() == ok::StatusCode::invalid_argument);
        check(device.receive_pending() == 0 && device.receive_credit() == 0);
        check(device.shutdown_capability().ok());
        ok::usize pending = 9;
        check(device.shutdown_transmit_idle(pending).ok() && !pending);
        check(device.shutdown_preflight().ok());
        check(device.stop().code() == ok::StatusCode::not_initialized);
        check(!device.active() && device.transmit_credit() == 0 && !clock_calls && !ok::interrupt::irq_calls);
    }
    // A reset failure leaves the inactive link owning both rings.
    os::drivers::owner = &device;
    check(!ok::registered_shutdown(ok::ModuleShutdownPhase::preflight));
    check(!exit(context) && !withdrawals);
    os::drivers::owner = nullptr;
    check(exit(context) && withdrawals == 1);
    std::printf("NET_INACTIVE_PASS scope=hosted-inactive-production checks=%zu clock_calls=%zu\n", checks, clock_calls);
}
