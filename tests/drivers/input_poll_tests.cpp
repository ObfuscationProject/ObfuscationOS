// A zero poll lets seat0 stop discarding input from before acquisition.
#include "../../drivers/input/virtio_input.cpp"

#include <cassert>

#define shutdown ps2_shutdown
#define OS_PS2_HOSTED_PORTS
#define init ps2_init
#define exit ps2_exit
#define ok_native_module_descriptor ps2_descriptor
#include "../../drivers/input/ps2.cpp"
#undef ok_native_module_descriptor
#undef exit
#undef init
#undef shutdown

namespace
{
unsigned bytes, key_at = 129;
bool absent;

u8 inb(u16 port)
{
    if (port == 0x64)
    {
        if (absent)
        {
            return 0xff;
        }
        return bytes < key_at ? output_full | aux_output : bytes == key_at ? output_full : 0;
    }
    assert(!absent);
    return bytes++ == key_at ? 30 : 8;
}

void outb(u16, u8)
{
    assert(false);
}
} // namespace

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

void display::lend_rescue_input(bool, Ps2Framing& framing)
{
    framing.packet_size = 3;
}

namespace interrupt
{
bool platform_irqs_started()
{
    return false;
}

Status bind_ps2_irqs(Ps2Irqs&)
{
    return Status::unsupported();
}

Status unbind_ps2_irqs(Ps2Irqs&)
{
    return {};
}

Status bind_input_irq(InputIrq&, IrqLine, IrqTrigger, InputArm)
{
    return Status::unsupported();
}

Status unbind_input_irq(InputIrq&)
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
    display::InputSample records[2];
    auto& device = devices[0];
    Queue queue{};
    device.queue_.buffer_.cpu = &queue;
    device.ready_ = device.interrupt_bound_ = true;
    u32 registers[64]{};
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
    device.transport_.base_ = reinterpret_cast<uptr>(registers);
#else
    device.transport_.queue_notify_[0] = reinterpret_cast<uptr>(registers);
    device.transport_.isr_ = reinterpret_cast<uptr>(registers);
#endif
    device.available_ = queue_size; // As after activation.
    // Completed, but the IRQ is still pending.
    queue.events[0] = {vio::little(u16{1}), vio::little(u16{30}), vio::little(u32{1})};
    queue.ring.used.ring[0] = {0, vio::little(u32{sizeof(Event)})};
    queue.ring.used.index = vio::little(u16{1});
    assert(device.poll(records) == 1 && records[0].record.code == 30);
    assert(!VirtioInput::serve_interrupt(device.irq_).added);
    assert(!device.poll(records) && device.used_ == 1);

#if !defined(OS_PS2_ABSENT)
    controller.ready_ = true;
    assert(keyboard.activate());
    assert(keyboard.poll(records) == 2 && records[0].record.code == 30 && bytes == 130);
    key_at = bytes + 300;
    assert(keyboard.poll(records) == 1 && records[0].record.type == OK_INPUT_TYPE_SYN);
    assert(records[0].origin == display::InputOrigin::poll && bytes < key_at);
    assert(keyboard.poll(records) == 2 && records[0].record.code == 30);
    absent = true;
    assert(!keyboard.poll(records));
    assert(keyboard.deactivate() && keyboard.deactivate());
#endif
}
