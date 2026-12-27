// Drive the xHCI host with an event ring and memory-backed registers.
#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/usb/xhci.cpp"

#include <cassert>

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

void transfer(Device& device, usize index, u32 code, u32 remaining = 0)
{
    event(
        dma(&device.interrupt.trbs[index]),
        (trb_transfer_event << 10) | (3 << 16) | (u32{device.slot} << 24),
        code,
        remaining
    );
}
} // namespace

int main()
{
    host.operational_ = host.runtime_ = host.doorbells_ = reinterpret_cast<uptr>(regs);
    host.ports_ = 1;
    auto& device = memory_.devices[0];
    device.info.port = device.slot = 1;
    device.dci = 3;
    device.info.max_packet = 8;
    device.live = true;
    port(0) = little(connected | enabled);
    host.init_ring(device.interrupt);
    host.post_interrupts(device);

    // A zero-byte short packet cannot hide a completed report behind it.
    device.reports[1][0] = 42;
    transfer(device, 0, code_short_packet, 8);
    transfer(device, 1, code_success);
    host.process_events();
    u8 report[8]{};
    assert(host.interrupt(0, report).value() == 8 && report[0] == 42);
    assert(host.interrupt(0, report).value() == 0);

    // A reconnect between polls invalidates even an already completed report.
    transfer(device, 2, code_success);
    host.process_events();
    assert(device.ready_count == 1);
    port(0) = little(connected | enabled | connection_change);
    assert(host.interrupt(0, report).status().code() == StatusCode::no_device);
    event(1u << 24, trb_port_change << 10);
    host.service();
    assert(!host.device(0) && !device.ready_count && !device.interrupt_running);
    const auto posted = device.interrupt.index;
    transfer(device, 3, code_success);
    host.process_events();
    assert(!device.ready_count && posted == device.interrupt.index);
}
