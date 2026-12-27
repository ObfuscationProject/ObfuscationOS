// Fail publication of the third device with earlier queues still running.
#include <ok/core/module_services.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/virtio/transport.hpp"

#include <cassert>

namespace os::drivers::virtio
{
unsigned claimed, published_count, resets[4], kicks;
bool pinned, missing_config;
u8 rejection{};

bool tablet, word_generation;
unsigned size_reads;

struct TestConfig : DeviceConfig
{
    template <typename T, usize Count>
    bool load(u32 offset, std::array<T, Count>& out) const
    {
        if (!DeviceConfig::load(offset, out))
        {
            return false;
        }
        if (tablet && offset == 2 && read<u8>(address) == 0x12 && ++size_reads == 1)
        {
            // X disappears between size and payload. The old words remain.
            write<u8>(address + 2, 0);
            if (mmio)
            {
                write<u32>(generation, 256);
            }
            else
            {
                write<u8>(generation, 1);
            }
        }
        return true;
    }
};

struct TestTransport
{
    unsigned index{};
    bool resetting{}, started{};

    u8 status() const
    {
        if (!resetting)
        {
            return started ? (15 ^ rejection) : 11;
        }
        return ++resets[index] > 2 && index != 1 ? 0 : status_driver_ok;
    }

    void status(u8 value)
    {
        resetting = !value;
        started = value & status_driver_ok;
    }

    alignas(4) u8 config[136]{};
    u32 generation{};

    TestConfig configuration()
    {
        return missing_config ? TestConfig{}
                              : TestConfig{
                                    {reinterpret_cast<uptr>(config),
                                     sizeof(config),
                                     reinterpret_cast<uptr>(&generation),
                                     word_generation}
                                };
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
        return ok::interrupt::PlatformLine{};
    }
};

ok::Status discover(TestTransport& transport, u32, usize)
{
    transport.index = claimed++;
    if (tablet)
    {
        transport.config[2] = 20;
        transport.config[12] = 100;
    }
    return {};
}

ok::Status negotiate(TestTransport&)
{
    return {};
}
} // namespace os::drivers::virtio

namespace ok::display
{
struct TestInput : InputDevice
{
    unsigned losses{};

    void report_loss()
    {
        ++losses;
    }
};
} // namespace ok::display

#define InputDevice TestInput
#define Transport TestTransport
#include "../../drivers/input/virtio_input.cpp"
#undef Transport
#undef InputDevice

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
IrqHandler handler;
void* keyboard_context;

bool platform_irqs_started()
{
    return true;
}

Status bind_platform_irq(IrqLine, IrqTrigger, IrqHandler serve, void* context)
{
    handler = serve;
    keyboard_context = context;
    return {};
}

Status unbind_platform_irq(IrqLine, IrqHandler, void*)
{
    return {};
}
} // namespace interrupt
} // namespace ok

int main()
{
    Queue queue{};
    VirtioInput keyboard(queue);
    assert(keyboard.initialize(0));
    u16 used = 0;
    auto send = [&](u16 code, u32 value)
    {
        auto id = static_cast<u16>(used % queue_size);
        queue.events[id] = {vio::little(u16{1}), vio::little(code), vio::little(value)};
        queue.ring.used.ring[id] = {vio::little(u32{id}), vio::little(u32{sizeof(Event)})};
        queue.ring.used.index = vio::little(++used);
    };
    display::InputRecord records[4]{};
    send(29, 1); // Ctrl
    send(56, 1); // Alt
    assert(keyboard.poll(records) == 2);
    assert(interrupt::handler);
    auto interrupt_keyboard = [] { interrupt::handler(interrupt::keyboard_context, 0); };
    for (usize index = 0; index < staging_capacity; ++index)
    {
        send(30, 1);
        if (!(used % (queue_size / 2)))
        {
            interrupt_keyboard();
        }
    }
    send(29, 0);
    send(31, 1);
    send(14, 1); // Backspace must not complete a rescue chord.
    interrupt_keyboard();
    assert(!keyboard.losses);
    assert(!keyboard.poll(records) && keyboard.losses == 1);
    assert(keyboard.poll({records, 1}) == 1);
    assert(records[0].type == 0 && records[0].code == 3 && records[0].value == 257);
    assert(keyboard.poll(records) == 2 && records[0].code == 31 && records[1].code == 14);
    assert(!keyboard.poll(records) && keyboard.losses == 1);
    // IRQs continue after release. A loss, its suffix and pending DMA
    // must all be gone before the acquisition drain sees its first zero.
    auto overrun = [&]
    {
        for (usize i = 0; i <= staging_capacity; ++i)
        {
            send(30, 1);
            interrupt_keyboard();
        }
        send(29, 1);
        send(56, 1);
        interrupt_keyboard();
        send(14, 1);
    };
    overrun();
    assert(keyboard.activate());
    assert(!keyboard.poll(records) && keyboard.losses == 1);
    send(32, 1);
    assert(keyboard.poll(records) == 1 && records[0].code == 32);
    overrun();
    assert(!keyboard.poll(records) && keyboard.losses == 2);
    assert(keyboard.activate() && !keyboard.poll(records));
    send(29, 1);
    send(56, 1);
    assert(keyboard.poll(records) == 2);
    for (usize i = 0; i < queue_size; ++i)
    {
        send(30, 1);
    }
    // Modifier releases can disappear while the backend has no credits.
    assert(!keyboard.poll(records) && keyboard.losses == 3);
    send(14, 1);
    assert(keyboard.poll(records) == 2 && records[0].code == 3 && records[1].code == 14);
    vio::tablet = true;
    for (bool mmio : {false, true})
    {
        vio::word_generation = mmio;
        vio::size_reads = 0;
        Queue tablet_queue{};
        VirtioInput tablet(tablet_queue);
        assert(tablet.initialize(0) && !tablet.axis(0) && vio::size_reads == 3);
    }
    vio::tablet = false;
    vio::claimed = vio::kicks = 0;

    for (u8 rejected : {4, 8, 64, 128})
    {
        vio::rejection = rejected;
        Queue refused{};
        VirtioInput device(refused);
        assert(!device.initialize(0) && !vio::kicks);
    }
    vio::rejection = 0;
    vio::missing_config = true;
    Queue missing{};
    VirtioInput absent(missing);
    assert(!absent.initialize(0) && !vio::kicks);
    vio::missing_config = false;
    vio::claimed = 0;

    NativeModuleContext context{};
    assert(!init(context));
    assert(vio::kicks == 3 && vio::pinned);
    assert(vio::resets[0] == 3 && vio::resets[1] > 3 && vio::resets[2] == 3 && !vio::resets[3]);
}
