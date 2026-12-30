#include "drivers/virtio/io.hpp"
#include "inactive_pci.hpp"

#include <cassert>

namespace os::drivers::virtio
{
void complete();

template <>
void write<ok::u16>(uptr, ok::u16)
{
    complete();
}
} // namespace os::drivers::virtio

#include "drivers/virtio/rng.cpp"

namespace ok::arch
{
Result<u64> monotonic_nanoseconds()
{
    return u64{1};
}
} // namespace ok::arch

namespace ok::interrupt
{
bool platform_irqs_started()
{
    return false;
}

Status bind_device_irq(DeviceBinding&, IrqLine, IrqTrigger)
{
    std::abort();
}

bool wait_for_event(EventSequence&, usize, u64, IrqLine)
{
    std::abort();
}

usize drain_platform_irqs()
{
    std::abort();
}

unsigned waits{};

void count_device_wait(DeviceCompletion&)
{
    ++waits;
}

Result<PlatformLine> pci_intx_line(u8, u8, u8)
{
    std::abort();
}
} // namespace ok::interrupt

namespace os::drivers::virtio
{
Queue* ring{};
bool stale{};

void complete()
{
    auto& q = *ring;
    auto i = little(q.available.index) - 1;
    auto head = little(q.available.ring[i % queue_size]);
    if (!stale)
    {
        *reinterpret_cast<std::byte*>(little(q.descriptors[head].address)) = std::byte{0x75};
    }
    q.used.ring[i % queue_size] = {stale ? 0u : little(u32{head}), little(u32{1})};
    q.used.index = q.available.index;
}
} // namespace os::drivers::virtio

int main()
{
    using namespace os::drivers;
    for (int which = 0; which < 3; ++which)
    {
        Queue q{};
        virtio::ring = &q;
        VirtioRng source(q);
        ok::u32 registers[32]{};
        source.transport_.common_ = source.transport_.isr_ = source.transport_.queue_notify_[0] =
            reinterpret_cast<ok::uptr>(registers);
        source.transport_.status(15);
        source.ready_ = true;
        source.transport_.status(79);
        assert(source.capability_shutdown() && !source.preflight_shutdown());
        source.transport_.status(15);
        std::byte out[2]{};
        virtio::stale = false;
        assert(source.fill({out, 1}) && out[0] == std::byte{0x75});
        out[0] = {};
        auto before = ok::interrupt::waits;
        if (which == 0)
        {
            q.used.index = little(ok::u16{2});
            q.used.ring[1] = q.used.ring[0];
        }
        virtio::stale = which != 2;
        if (which < 2)
        {
            assert(!source.fill({out, 1}) && !source.ready_ && out[0] == std::byte{} && before == ok::interrupt::waits);
            assert(source.available_ == 1 + which && source.used_ == 1);
        }
        else
        {
            assert(source.fill(out) && out[1] == std::byte{0x75});
            assert(q.descriptors[0].address != q.descriptors[1].address && q.available.ring[1] != q.available.ring[2]);
        }
    }
}
