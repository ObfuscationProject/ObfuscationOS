#include "inactive_pci.hpp"
// A zero poll lets seat0 stop discarding input from before acquisition.
#include "../../drivers/input/virtio_input.cpp"
#include "module_shutdown_model.hpp"

#include <cassert>

#define init ps2_init
#define exit ps2_exit
#define ok_native_module_descriptor ps2_descriptor
#include "../../drivers/input/ps2.cpp"
#undef ok_native_module_descriptor
#undef exit
#undef init

#define init ramfb_init
#define exit ramfb_exit
#define ok_native_module_descriptor ramfb_descriptor
#include "../../drivers/display/ramfb.cpp"
#undef ok_native_module_descriptor
#undef exit
#undef init

namespace ok
{
Status arch::initialize_clock()
{
    return {};
}

Result<u64> arch::monotonic_nanoseconds()
{
    return Status::fault("unexpected clock read");
}

Result<void*> native_module_allocate(const NativeModuleContext&, usize, AllocationContext)
{
    return Status::fault("unexpected allocation");
}

Status native_module_free(const NativeModuleContext&, void*, usize)
{
    return Status::fault("unexpected free");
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

void display::lend_rescue_input(bool)
{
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

Result<PlatformLine> pci_intx_line(u8, u8, u8)
{
    return Status::unsupported();
}

Result<PlatformLine> virtio_mmio_line(usize)
{
    return Status::unsupported();
}
} // namespace interrupt
} // namespace ok

int main()
{
    display::InputRecord records[2];
    auto& device = devices[0];
    auto& queue = queues[0];
    device.ready_ = device.interrupt_bound_ = true;
    u32 registers[64]{};
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
    device.transport_.base_ = reinterpret_cast<uptr>(registers);
#else
    device.transport_.queue_notify_[0] = reinterpret_cast<uptr>(registers);
    device.transport_.isr_ = reinterpret_cast<uptr>(registers);
#endif
    // Completed, but the IRQ is still pending.
    queue.events[0] = {vio::little(u16{1}), vio::little(u16{30}), vio::little(u32{1})};
    queue.ring.used.ring[0] = {0, vio::little(u32{sizeof(Event)})};
    queue.ring.used.index = vio::little(u16{1});
    assert(device.poll(records) == 1 && records[0].code == 30);
    VirtioInput::serve_interrupt(&device, 0);
    assert(!device.poll(records) && device.used_ == 1);

#if !defined(OS_PS2_ABSENT)
    assert(keyboard.activate());
    unsigned bytes = 0;
    controller.pump(
        controller.keyboard,
        [&]() -> u8 { return bytes < 129    ? output_full | aux_output
                             : bytes == 129 ? output_full
                                            : 0; },
        [&]() -> u8 { return bytes++ == 129 ? 30 : 8; }
    );
    assert(controller.keyboard.pop(records) == 2 && records[0].code == 30);
    assert(ps2_shutdown(ModuleShutdownPhase::preflight) && controller.users_ == 1);
    assert(ps2_shutdown(ModuleShutdownPhase::stop) && !controller.users_);
    assert(keyboard.deactivate() && keyboard.deactivate());
#endif
#if !defined(OS_RAMFB_ABSENT)
    ramfb.dma_.control = bswap32(dma_write);
    assert(!ramfb_shutdown(ModuleShutdownPhase::preflight));
    assert(!ramfb.activate() && ramfb.dma_.control == bswap32(dma_write));
    ramfb.dma_.control = 0;
    assert(ramfb_shutdown(ModuleShutdownPhase::stop));
#endif
}
