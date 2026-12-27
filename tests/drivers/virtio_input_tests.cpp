// A completion during interrupt setup need not cause a second interrupt.
#include "drivers/input/virtio_input_queue.hpp"
#include "drivers/virtio/transport.hpp"

#include <cassert>

namespace os::drivers::virtio
{
struct TestInput
{
    inline static Ring<64>* ring;

    u8 status() const
    {
        return 0;
    }

    void status(u8)
    {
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

ok::Status negotiate(TestInput&)
{
    return ok::Status::success();
}
} // namespace os::drivers::virtio

namespace ok::interrupt
{
IrqHandler handler;
void* device;

bool platform_irqs_started()
{
    return true;
}

Status bind_platform_irq(IrqLine, IrqTrigger, IrqHandler fn, void* context)
{
    handler = fn;
    device = context;
    return Status::success();
}
} // namespace ok::interrupt

#define Transport TestInput
#include "drivers/input/virtio_input.cpp"
#undef Transport

int main()
{
    auto& input = devices[0];
    assert(input.initialize(0) && input.activate());
    display::InputRecord records[64]{};
    assert(input.poll(records) == 64 && vio::little(queues[0].ring.available.index) == 128);
    for (u16 i = 0; i < 64; ++i)
    {
        assert(records[i].code == i);
    }
    vio::TestInput::send(70);
    interrupt::handler(interrupt::device, {});
    assert(input.deactivate());
    vio::TestInput::send(71);
    assert(input.activate());
    vio::TestInput::send(72);
    interrupt::handler(interrupt::device, {});
    assert(input.poll(records) == 1 && records[0].code == 72);

    for (unsigned n = 0; n < 260; ++n)
    {
        vio::TestInput::send(30);
        interrupt::handler(interrupt::device, {});
    }
    for (unsigned n = 0; n < 4; ++n)
    {
        assert(input.poll(records) == 64 && records[63].code == 30);
    }
    assert(input.poll(records) == 1);
    assert(records[0].type == OK_INPUT_TYPE_SYN && records[0].code == 3 && records[0].value == 4);
    assert(!input.poll(records));
}
