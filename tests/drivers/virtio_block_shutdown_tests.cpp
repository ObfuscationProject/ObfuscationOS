// Exercise the request gate and completion accounting with the real block queue.
#include "drivers/virtio/block.cpp"

#include <cassert>

namespace os::drivers
{
struct DiskModel
{
    inline static u8 state{}, error{};
    inline static u32 offered = feature_flush;
    inline static u64 sectors = 2048;
    inline static bool old{}, stuck{}, defer{}, changed{};
    inline static unsigned acknowledgements{}, enabled{};
    inline static Queue* queue{};

    Status discover()
    {
        return {};
    }

    bool legacy() const
    {
        return old;
    }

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

    u32 features(u32 index)
    {
        return index ? 1 : offered;
    }

    void features(u32, u32)
    {
        if (changed)
        {
            state |= 64;
        }
    }

    u64 capacity() const
    {
        return sectors;
    }

    Status setup(Queue& ring)
    {
        queue = &ring;
        return {};
    }

    Result<interrupt::PlatformLine> interrupt_line()
    {
        return interrupt::PlatformLine{};
    }

    void enable_interrupts()
    {
        ++enabled;
    }

    bool acknowledge()
    {
        ++acknowledgements;
        return true;
    }

    static void complete()
    {
        auto& used = queue->used;
        used.ring[little(used.index) % queue_size] = {0, little(u32{1})};
        queue->completion = error;
        used.index = queue->available.index;
    }

    bool notify()
    {
        if (!defer)
        {
            complete();
        }
        return true;
    }
};
} // namespace os::drivers

namespace ok::arch
{
bool frozen{};

Status initialize_clock()
{
    return {};
}

Result<u64> monotonic_nanoseconds()
{
    static u64 now;
    if (frozen)
    {
        return now;
    }
    return now += 1'000'000'000;
}
} // namespace ok::arch

namespace ok::interrupt
{
bool refuse{}, can_sleep{};
unsigned binds{}, polled{}, driven{}, drains{};
DeviceBinding* binding;

bool platform_irqs_started()
{
    return true;
}

Status bind_device_irq(DeviceBinding& irq, IrqLine line, IrqTrigger)
{
    ++binds;
    assert(
        irq.kind() == DeviceWait::block
        && static_cast<DeviceIrq<DeviceWait::block>&>(irq).request_gate().owned_by_current_cpu()
    );
    if (refuse)
    {
        return Status::denied();
    }
    binding = &irq;
    {
        smp::ScopedHostedCpu other(1);
        using Disk = os::drivers::VirtioBlock<os::drivers::DiskModel>;
        assert(static_cast<Disk*>(irq.device_)->capability_shutdown().code() == StatusCode::busy);
    }
    irq.handler_(irq.device_, line);
    irq.line_ = line;
    irq.bound_ = true;
    return {};
}

bool removing{};

Status unbind_device_irq(DeviceBinding& irq)
{
    assert(
        static_cast<DeviceIrq<DeviceWait::block>&>(irq).request_gate().owned_by_current_cpu() && irq.bound()
        && binding == &irq
    );
    if (removing)
    {
        return Status::busy();
    }
    irq.bound_ = false;
    return {};
}

bool wait_for_line(IrqLine)
{
    os::drivers::DiskModel::complete();
    return can_sleep;
}

usize drain_platform_irqs()
{
    return ++drains;
}

void count_device_wait(DeviceCompletion& token)
{
    assert(!token.counted_);
    ++(token.interrupt_mode() ? driven : polled);
    token.counted_ = true;
}
} // namespace ok::interrupt

int main()
{
    using namespace os::drivers;
    using namespace ok::interrupt;
    using Disk = VirtioBlock<DiskModel>;
    using Model = DiskModel;
    for (bool legacy_mode : {false, true})
    {
        Queue test{};
        Disk invalid(test);
        Model::old = legacy_mode;
        Model::changed = true;
        assert(!invalid.initialize() && !Model::state);
    }
    Model::old = Model::changed = false;
    Queue ring{};
    Disk disk(ring);
    assert(disk.initialize() && disk.capability_shutdown());
    ++ring.used.index;
    assert(disk.capability_shutdown() && !disk.preflight_shutdown());
    --ring.used.index;
    ++Model::sectors;
    assert(disk.capability_shutdown() && !disk.preflight_shutdown());
    --Model::sectors;
    Model::state |= 64;
    assert(disk.capability_shutdown() && !disk.preflight_shutdown());
    Model::state = 15;
    assert(disk.flush() && binds == 1 && binding && Model::enabled == 1 && driven == 1);
    assert(Model::acknowledgements == 1);
    Model::defer = true;
    assert(disk.flush() && polled == 1 && binding->bound() && Model::acknowledgements == 1 && !drains);
    can_sleep = true;
    assert(disk.flush() && driven == 2 && drains == 1);
    removing = true;
    assert(!disk.stop_shutdown() && binding->bound() && Model::state == 15);
    removing = false;
    assert(disk.preflight_shutdown() && disk.stop_shutdown() && !disk.capability_shutdown());
    assert(disk.stop_shutdown() && !disk.flush());

    Model::defer = false;
    refuse = true;
    Queue second{};
    Disk fallback(second);
    assert(fallback.initialize() && fallback.flush() && binds == 2 && Model::enabled == 1);
    assert(polled == 2 && Model::acknowledgements == 2);
    refuse = false;
    assert(fallback.flush() && binds == 3 && Model::enabled == 2 && binding->bound());
    Model::error = 1;
    assert(!fallback.flush() && fallback.capability_shutdown() && !fallback.preflight_shutdown());
    Model::error = 0;
    for (auto offered : {0u, feature_readonly | feature_flush})
    {
        Model::offered = offered;
        Queue other{};
        Disk unsupported(other);
        assert(unsupported.initialize() && !unsupported.capability_shutdown());
    }
    Model::offered = feature_flush;
    Model::old = true;
    Disk legacy(ring);
    assert(legacy.initialize() && !legacy.capability_shutdown());
    Model::old = false;
    Queue last{};
    Disk lost(last);
    assert(lost.initialize());
    arch::frozen = true;
    Model::stuck = true;
    assert(!lost.stop_shutdown());
    Model::stuck = false;
    assert(!lost.stop_shutdown() && !lost.capability_shutdown());
    Queue final_queue{};
    Disk sealing(final_queue);
    refuse = true;
    Model::defer = true;
    assert(sealing.initialize() && !sealing.flush() && sealing.capability_shutdown() && !sealing.preflight_shutdown());
}
