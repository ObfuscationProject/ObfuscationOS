// A completion during interrupt setup need not cause a second interrupt.
#include "dma_queue_model.hpp"
#include "drivers/input/virtio_input_queue.hpp"
#include "drivers/virtio/transport.hpp"
#include "module_shutdown_model.hpp"

namespace os::drivers::virtio
{
struct TestInput
{
    inline static Ring<64>* ring;

    inline static bool stuck{};
    u8 state{};

    u8 status() const
    {
        return state;
    }

    void status(u8 value)
    {
        if (value || !stuck)
        {
            state = value;
        }
    }

    inline static u8 bytes{};
    alignas(4) u8 config[136]{};

    DeviceConfig configuration()
    {
        config[2] = bytes;
        config[12] = 100;
        return {reinterpret_cast<uptr>(config), sizeof(config), 0, true};
    }

    ok::Status setup_dma(u16, u16, u64 descriptors, u64, u64)
    {
        ring = reinterpret_cast<Ring<64>*>(descriptors);
        return ok::Status::success();
    }

    bool notify(u16)
    {
        return true;
    }

    inline static usize acks{};

    void acknowledge()
    {
        ++acks;
    }

    ok::Result<ok::interrupt::PlatformLine> interrupt_line()
    {
        return ok::interrupt::PlatformLine{};
    }

    static void send(u16 code)
    {
        auto index = little(ring->used.index);
        u16 id = index % 64;
        auto* event = reinterpret_cast<input_detail::Event*>(little(ring->descriptors[id].address));
        *event = {little(u16{1}), little(code), little(u32{1})};
        ring->used.ring[id] = {little(u32{id}), little(u32{8})};
        ring->used.index = little(static_cast<u16>(index + 1));
    }

    void enable_interrupts()
    {
        assert(ring->available.flags);
        for (u16 i = 0; i < 63; ++i)
        {
            send(i);
        }
    }
};

ok::Status discover(TestInput&, u32, usize)
{
    return ok::Status::success();
}

ok::Status negotiate(TestInput& device)
{
    device.status(11);
    return ok::Status::success();
}
} // namespace os::drivers::virtio

unsigned withdrawn{};
bool refuse_withdraw{};

ok::Status ok::native_module_withdraw_device(const NativeModuleContext&, std::string_view name)
{
    assert(name.size() && name.back() == '3' - int(withdrawn));
    if (refuse_withdraw && withdrawn == 1)
    {
        return Status::busy();
    }
    ++withdrawn;
    return {};
}

namespace ok::arch
{
Status initialize_clock()
{
    return Status::success();
}

Result<u64> monotonic_nanoseconds()
{
    static u64 ticks;
    return ticks += 3000000000;
}
} // namespace ok::arch

namespace ok::interrupt
{
InputIrq::Handler handler;
InputIrq* binding;
usize records_added{}, wakes{}, removals{};
bool busy{};

Status unbind_input_irq(InputIrq& irq)
{
    assert(&irq == binding);
    if (busy)
    {
        return Status::busy();
    }
    ++removals;
    binding = nullptr;
    return {};
}

bool platform_irqs_started()
{
    return true;
}

bool refuse_arm = true;

Status bind_input_irq(InputIrq& irq, IrqLine, IrqTrigger, InputArm arm)
{
    assert(!binding);
    if (refuse_arm)
    {
        return Status::denied();
    }
    handler = irq.handler_;
    binding = &irq;
    assert(!handler(irq).added);
    const InputArm::Lock::Guard guard(arm.lock);
    arm.enable(irq);
    auto& ring = *os::drivers::virtio::TestInput::ring;
    assert(!ring.available.flags && os::drivers::virtio::little(ring.used.index) == 63);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    arm.harvest(irq);
    assert(os::drivers::virtio::little(ring.available.index) == 127);
    return {};
}

void fire()
{
    auto count = handler(*binding);
    assert(!count.auxiliary);
    records_added += count.added;
    wakes += count.added != 0;
}
} // namespace ok::interrupt

#define Transport TestInput
#include "drivers/input/virtio_input.cpp"
#undef Transport

int main()
{
    auto& input = devices[0];
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !charges);
    refuse_registration = false;
    refuse = 2;
    vio::TestInput::stuck = true;
    assert(!init(context) && charges == 2);
    assert(!input.initialize(context, 0) && !input.activate());
    vio::TestInput::stuck = false;
    assert(input.reset() && devices[1].reset() && !charges);
    for (auto size : {19, 129})
    {
        vio::TestInput::bytes = size;
        assert(!input.initialize(context, 0) && input.reset() && !charges);
    }
    vio::TestInput::bytes = 20;
    assert(input.initialize(context, 0) && input.axis(0).value().maximum == 100 && input.reset());
    vio::TestInput::bytes = 0;
    assert(input.initialize(context, 0) && input.activate());
    assert(!input.axis(0));
    display::InputSample records[64]{};
    assert(!input.poll(records) && !interrupt::binding);
    interrupt::refuse_arm = false;
    assert(input.poll(records) == 63 && vio::little(vio::TestInput::ring->available.index) == 127);
    for (u16 i = 0; i < 63; ++i)
    {
        assert(records[i].record.code == i && records[i].origin == display::InputOrigin::poll);
    }
    assert(interrupt::binding && &interrupt::binding->device() == &input);
    interrupt::fire();
    assert(!interrupt::records_added && !interrupt::wakes);
    vio::TestInput::send(70);
    interrupt::fire();
    assert(input.deactivate());
    vio::TestInput::send(71);
    assert(input.activate());
    vio::TestInput::send(72);
    interrupt::fire();
    const auto acks = vio::TestInput::acks;
    vio::TestInput::send(73);
    assert(
        input.poll({records, 1}) == 1 && records[0].record.code == 72
        && records[0].origin == display::InputOrigin::interrupt
    );
    assert(input.poll(records) == 1 && records[0].record.code == 73 && records[0].origin == display::InputOrigin::poll);
    assert(acks == vio::TestInput::acks);

    for (unsigned n = 0; n < 260; ++n)
    {
        vio::TestInput::send(30);
        interrupt::fire();
    }
    assert(interrupt::records_added == 261 && interrupt::wakes == 261);
    assert(!input.poll(records));
    assert(input.poll({records, 1}) == 1 && records[0].origin == display::InputOrigin::interrupt);
    assert(input.poll({records + 1, 4}) == 4);
    assert(
        records[0].record.type == OK_INPUT_TYPE_SYN && records[0].record.code == 3 && records[0].record.value == 260
    );
    assert(
        records[1].record.code == 29 && records[2].record.code == 97 && records[3].record.code == 56
        && records[4].record.code == 100
    );
    for (unsigned i = 1; i <= 4; ++i)
    {
        assert(
            records[i].origin == display::InputOrigin::interrupt && records[i].record.type == OK_INPUT_TYPE_KEY
            && !records[i].record.value
        );
    }
    assert(!input.poll(records));
    interrupt::busy = true;
    assert(!input.reset() && interrupt::binding && charges && !vio::TestInput::stuck);
    vio::TestInput::stuck = true;
    interrupt::busy = false;
    assert(!input.reset() && !interrupt::binding && charges);
    vio::TestInput::stuck = false;
    assert(input.reset() && !charges);
    assert(input.initialize(context, 0) && input.activate());
    assert(input.poll(records) == 63);
    assert(input.reset() && !charges);
    registered_shutdown = nullptr;
    assert(init(context) && registered_shutdown && charges == max_devices);
    using enum ModuleShutdownPhase;
    assert(registered_shutdown(capability) && registered_shutdown(preflight));
    --published;
    assert(!registered_shutdown(capability));
    ++published;
    assert(devices[max_devices - 1].poll(records) == 63);
    const auto before = interrupt::removals;
    vio::TestInput::stuck = true;
    assert(!registered_shutdown(stop));
    assert(!interrupt::binding && interrupt::removals == before + 1 && charges == max_devices);
    assert(!exit(context) && !withdrawn && charges == max_devices);
    for (auto& device : devices)
    {
        assert(!device.activate() && !device.poll(records));
    }
    vio::TestInput::stuck = false;
    refuse_withdraw = true;
    assert(!exit(context) && !charges && withdrawn == 1 && published == max_devices - 1);
    refuse_withdraw = false;
    assert(exit(context) && withdrawn == max_devices && !published && !charges);
}
