// Drive the two modules together with an event ring and memory-backed registers.
#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/usb/xhci.cpp"

#include <cassert>

#define init hid_init
#define ok_native_module_descriptor hid_descriptor
#include "../../drivers/usb/usb_hid.cpp"
#undef ok_native_module_descriptor
#undef init

namespace ok
{
Status arch::initialize_clock()
{
    return {};
}

Result<u64> arch::monotonic_nanoseconds()
{
    return u64{0};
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
} // namespace ok

namespace
{
u32 regs[512]{};

u32& port(usize index)
{
    return regs[(0x400 + 0x10 * index) / 4];
}

void event(u64 parameter, u32 type, u32 code = 1, u32 remaining = 0)
{
    static usize next{};
    memory_.events[next++] = {little(parameter), little((code << 24) | remaining), little(type | 1)};
}

void change(usize index)
{
    event((index + 1) << 24, 34 << 10);
}

void transfer(usize index, u32 code, u32 remaining = 0)
{
    auto& device = memory_.devices[index];
    event(dma(&device.interrupt.trbs[0]), (32 << 10) | (3 << 16) | (u32{device.slot} << 24), code, remaining);
}

void disconnect_test(usize index, Kind kind)
{
    auto& device = memory_.devices[index];
    device.info.port = device.slot = static_cast<u8>(index + 1);
    device.dci = 3;
    device.info.max_packet = 8;
    device.interrupt_running = true;
    device.interrupt.trbs[0].parameter = little(dma(device.buffers[0]));
    device.buffers[0][0] = 1;
    device.buffers[0][1] = 1;
    device.buffers[0][2] = 4;
    device.interrupt.index = 1;
    port(index) = little(3u);
    HidDevice input;
    usb::hid::PointerReport layout{};
    layout.x = {8, 8, 0, 255};
    layout.y = {16, 8, 0, 255};
    layout.buttons[0] = {0, 1, 0, 1};
    input.attach(host, index, kind, layout);
    display::InputRecord out[10]{};
    change(index);
    transfer(index, 4); // Transaction error with the device still present.
    assert(!input.poll(out) && !input.lost_);
    // A zero-byte short packet cannot hide a completed report behind it.
    transfer(index, 13, 8);
    transfer(index, 1);
    assert(input.poll({out, 1}) == 1 && input.queue_.count);
    assert(kind == Kind::keyboard ? input.modifiers_ && input.keys_[0] : input.buttons_ != 0);
    assert(input.positioned_ == (kind == Kind::tablet));
    // An ordinary host error still allows staged records to drain.
    input.index_ = usb::max_devices;
    assert(input.poll({out, 1}) == 1 && !input.lost_);
    input.index_ = index;

    // A poll for another device may already have staged another report.
    transfer(index, 1);
    host.process_events();
    assert(device.ready_count == 1);
    const auto posted = device.interrupt.index;
    if (kind == Kind::keyboard)
    {
        port(index) = 0;
        change(index);
    }
    else if (kind == Kind::mouse)
    {
        port(index) = little(3u | (1u << 17)); // Reconnected before polling.
        change(index);
    }
    else
    {
        port(index) = 0;
        transfer(index, 4); // No port event yet.
    }
    host.process_events();
    assert(!device.ready_count && !device.interrupt_running);
    transfer(index, 1);
    assert(!input.poll(out) && input.lost_);
    assert(!input.queue_.count && !input.modifiers_ && !input.buttons_ && !input.keys_[0]);
    assert(!input.positioned_ && !input.x_ && !input.y_);
    input.lost_ = false;
    port(index) = little(3u);
    change(index);
    transfer(index, 1);
    u8 bytes[8];
    auto empty = host.interrupt(index, bytes);
    assert(empty && empty.value() == 0 && device.interrupt.index == posted);
    assert(!input.poll(out) && !input.lost_);
    assert(!host.start_interrupt(index));
}
} // namespace

int main()
{
    host.operational_ = host.runtime_ = host.doorbells_ = reinterpret_cast<uptr>(regs);
    host.ports_ = 4;
    host.count_ = 3;
    disconnect_test(0, Kind::keyboard);
    disconnect_test(1, Kind::mouse);
    disconnect_test(2, Kind::tablet);

    // A disabled slot is gone even before the port change becomes visible.
    host.count_ = 4;
    auto& device = memory_.devices[3];
    device.info.port = device.slot = 4;
    device.dci = 3;
    device.interrupt_running = true;
    port(3) = little(3u);
    transfer(3, 11);
    u8 bytes[8];
    assert(host.interrupt(3, bytes).status().code() == StatusCode::no_device);
    assert(host.interrupt(3, bytes).value() == 0);
}
