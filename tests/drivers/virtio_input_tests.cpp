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

    u8 config8(u8)
    {
        return 0;
    }

    void config8(u8, u8)
    {
    }

    ok::Status setup(u16, u16, const void* descriptors, const void*, const void*)
    {
        ring = reinterpret_cast<Ring<64>*>(const_cast<void*>(descriptors));
        return ok::Status::success();
    }

    void notify(u16)
    {
    }

    void acknowledge()
    {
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
        for (u16 i = 0; i < 64; ++i)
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

Status unbind_input_irq(InputIrq& irq)
{
    assert(&irq == binding);
    ++removals;
    binding = nullptr;
    return {};
}

bool platform_irqs_started()
{
    return true;
}

Status bind_input_irq(InputIrq& irq, IrqLine, IrqTrigger)
{
    assert(!binding);
    handler = irq.handler_;
    binding = &irq;
    handler(irq);
    return {};
}

void post_input_records(const InputIrq& irq, usize added, usize auxiliary)
{
    assert(&irq == binding && !auxiliary);
    records_added += added;
    wakes += added != 0;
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
    assert(input.initialize(context, 0) && input.activate());
    display::InputRecord records[64]{};
    assert(input.poll(records) == 64 && vio::little(vio::TestInput::ring->available.index) == 128);
    for (u16 i = 0; i < 64; ++i)
    {
        assert(records[i].code == i);
    }
    assert(interrupt::binding && &interrupt::binding->device() == &input);
    interrupt::handler(*interrupt::binding);
    assert(!interrupt::records_added && !interrupt::wakes);
    vio::TestInput::send(70);
    interrupt::handler(*interrupt::binding);
    assert(input.deactivate());
    vio::TestInput::send(71);
    assert(input.activate());
    vio::TestInput::send(72);
    interrupt::handler(*interrupt::binding);
    assert(input.poll(records) == 1 && records[0].code == 72);

    for (unsigned n = 0; n < 260; ++n)
    {
        vio::TestInput::send(30);
        interrupt::handler(*interrupt::binding);
    }
    assert(interrupt::records_added == 258 && interrupt::wakes == 258);
    assert(input.poll(records) == 5);
    assert(records[0].type == OK_INPUT_TYPE_SYN && records[0].code == 3 && records[0].value == 260);
    assert(records[1].code == 29 && records[2].code == 97 && records[3].code == 56 && records[4].code == 100);
    for (unsigned i = 1; i <= 4; ++i)
    {
        assert(records[i].type == OK_INPUT_TYPE_KEY && !records[i].value);
    }
    assert(!input.poll(records));
    assert(input.reset() && !charges);
    assert(input.initialize(context, 0) && input.activate());
    assert(input.poll(records) == 64);
    assert(input.reset() && !charges);
    registered_shutdown = nullptr;
    assert(init(context) && registered_shutdown && charges == max_devices);
    using enum ModuleShutdownPhase;
    assert(registered_shutdown(capability) && registered_shutdown(preflight));
    --published;
    assert(!registered_shutdown(capability));
    ++published;
    assert(devices[max_devices - 1].poll(records) == 64);
    const auto before = interrupt::removals;
    vio::TestInput::stuck = true;
    assert(!registered_shutdown(stop));
    assert(!interrupt::binding && interrupt::removals == before + 1 && charges == max_devices);
    for (auto& device : devices)
    {
        assert(!device.activate() && !device.poll(records));
        vio::TestInput::stuck = false;
        assert(device.reset());
    }
    assert(!charges);
}
