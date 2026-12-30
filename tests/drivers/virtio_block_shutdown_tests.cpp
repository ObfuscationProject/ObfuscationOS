// Exercise the request gate and completion accounting with the real block queue.
#include "drivers/virtio/block.cpp"

#include <cassert>
#include <cstdio>

namespace os::drivers
{
struct DiskModel
{
    inline static u8 state{}, error{};
    inline static u32 offered = feature_flush;
    inline static u64 sectors = 2048;
    inline static bool old{}, stuck{}, defer{}, changed{};
    inline static unsigned acknowledgements{}, enabled{};

    struct Registers
    {
        virtio::Descriptor* chain;
        u16* available;
        u16* used;
        u16 size;
    };

    inline static Registers queues[2]{};
    inline static unsigned kicks{}, interrupts{}, waits{};
    inline static u32 selected{}, max_size = 4096, limit = queue_size;
    inline static void (*fire)(){};
    inline static bool wake_before_wait{}, late{};
    inline static u64 time{};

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
            if (!value && late)
            {
                late = false;
                complete();
            }
            state = value;
        }
    }

    u32 features(u32 index)
    {
        return index ? 1 : offered;
    }

    void features(u32 bank, u32 value)
    {
        if (!bank)
        {
            selected = value;
        }
        if (changed)
        {
            state |= 64;
        }
    }

    u64 capacity() const
    {
        return sectors;
    }

    DiskModel configuration() const
    {
        return {};
    }

    bool load(u32 offset, std::array<u32, 1>& word) const
    {
        assert(offset == 8 || offset == 12 || offset == 32);
        word[0] = offset == 32 ? 2u << 16 : offset == 8 ? max_size : 1;
        return true;
    }

    u32 queue_limit(u16 index) const
    {
        assert(index < 2);
        return limit;
    }

    Status setup_dma(u16 index, u16 size, u64 desc, u64 avail, u64 used)
    {
        assert(index < 2 && size <= limit && avail == desc + 16 * size && used == desc + 4096);
        queues[index] = {
            reinterpret_cast<virtio::Descriptor*>(desc),
            reinterpret_cast<u16*>(avail),
            reinterpret_cast<u16*>(used),
            size
        };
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

    static void complete(u16 index = 0, int position = -1, bool signal = false)
    {
        auto& q = queues[index];
        const u16 old = little(q.used[1]);
        const u16 head = little(q.available[2 + (position < 0 ? old : position) % q.size]);
        assert(head < q.size);
        auto* base = q.chain;
        auto* descriptor = base + head;
        if (selected & feature_indirect)
        {
            assert(
                little(descriptor->flags) == 4 && (little(descriptor->length) == 32 || little(descriptor->length) == 48)
            );
            base = descriptor = reinterpret_cast<virtio::Descriptor*>(little(descriptor->address));
        }
        assert(little(descriptor->length) == 16 && little(descriptor->flags) == 1);
        const auto* header = reinterpret_cast<const u32*>(little(descriptor->address));
        const auto type = little(header[0]);
        descriptor = base + little(descriptor->next);
        u32 length = 1;
        if (type != 4)
        {
            auto* data = reinterpret_cast<u8*>(little(descriptor->address));
            assert(little(descriptor->length) <= max_size);
            if (!type)
            {
                assert(little(descriptor->flags) == 3);
                if (!error)
                {
                    length += little(descriptor->length);
                    __builtin_memset(data, little(header[2]) + 1, length - 1);
                }
            }
            else
            {
                assert(type == 1 && little(descriptor->flags) == 1 && data[0] == 0x33);
            }
            descriptor = base + little(descriptor->next);
        }
        assert(little(descriptor->length) == 1 && little(descriptor->flags) == 2);
        *reinterpret_cast<u8*>(little(descriptor->address)) = error;
        auto* entry = reinterpret_cast<virtio::UsedElement*>(q.used + 2) + (old % q.size);
        *entry = {little(static_cast<u32>(head)), little(length)};
        q.used[1] = little(static_cast<u16>(old + 1));
        if (signal
            && ((selected & feature_event) ? little(q.available[2 + q.size]) == old : !(little(q.available[0]) & 1)))
        {
            ++interrupts;
            fire();
        }
    }

    bool notify(u16 index)
    {
        ++kicks;
        if (!defer)
        {
            complete(index);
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
    using Model = os::drivers::DiskModel;
    auto& now = Model::time;
    if (Model::wake_before_wait && Model::queues[0].available[1] != Model::queues[0].used[1])
    {
        Model::wake_before_wait = false;
        Model::complete(0, -1, true);
    }
    if (frozen)
    {
        return now;
    }
    return now += 1'000'000'000;
}
} // namespace ok::arch

namespace ok::interrupt
{
bool refuse{}, can_sleep{}, started = true;
unsigned binds{}, polled{}, driven{}, drains{};
DeviceBinding* binding;
EventSequence progress;
bool race{};

void signal_event(EventSequence& event)
{
    event.sequence_.fetch_add(1);
}

bool platform_irqs_started()
{
    return started;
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
    irq.progress_ = &progress;
    os::drivers::DiskModel::fire = []
    {
        binding->handler_(binding->device_, binding->line_);
        signal_event(progress);
    };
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

bool wait_for_event(EventSequence& event, usize expected, u64 deadline, IrqLine line)
{
    using Model = os::drivers::DiskModel;
    assert(&event == &progress && line == binding->line() && deadline > Model::time);
    if (race)
    {
        race = false;
        smp::ScopedHostedCpu remote(1);
        Model::complete(0, -1, true);
        assert(event.observe() != expected);
        return true;
    }
    ++Model::waits;
    os::drivers::DiskModel::complete(0, -1, can_sleep);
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
    ++ring.full.used.index;
    assert(disk.capability_shutdown() && !disk.preflight_shutdown());
    --ring.full.used.index;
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
    assert(polled == 2 && Model::acknowledgements == 3);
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

    arch::frozen = false;
    refuse = false;
    Model::offered = feature_flush | feature_size | feature_segments | feature_event | feature_indirect | feature_mq;
    Model::max_size = 1024;
    Model::kicks = Model::interrupts = 0;
    Queue multi[2]{};
    Disk tagged(multi[0]);
    assert(tagged.initialize() && Model::selected == Model::offered);
    auto& queue = *tagged.block_queue();
    assert(queue.limits().depth == 16 && queue.limits().bytes == 1024 && !queue.limits().fua);
    std::array<std::byte, 512> data[16]{};
    using os::drivers::detail::Kind;
    u64 tags[16]{};
    assert(!queue.submit({Kind::write, 1, {}, data[0], true}));
    for (unsigned i = 0; i < 16; ++i)
    {
        smp::ScopedHostedCpu cpu(i % 2);
        auto tag = queue.submit({Kind::read, i, data[i]});
        assert(tag && (tag.value() >> 3 & 3) == (i % 2));
        tags[i] = tag.value();
    }
    assert(
        !tagged.flush() && !tagged.preflight_shutdown() && !queue.submit({Kind::flush})
        && !queue.submit({Kind::read, 0, data[0]})
    );
    auto pending = queue.poll_tag(tags[3]);
    assert(pending && !pending.value());
    for (int i = 15; i >= 0; --i)
    {
        Model::error = i == 7;
        Model::complete(i % 2, i / 2, true);
    }
    assert(Model::kicks == 2 && Model::interrupts == 2);
    std::printf("Virtio requests=16 notifications=%u interrupts=%u\n", Model::kicks, Model::interrupts);
    for (unsigned i = 0; i < 16; ++i)
    {
        smp::ScopedHostedCpu cpu(2);
        auto result = queue.poll_tag(tags[i]);
        assert((i == 7 ? !result : (result && result.value())) && !queue.poll_tag(tags[i]));
        assert(data[i][0] == std::byte(i == 7 ? 0 : i + 1));
    }
    u64 bytes{};
    assert(disk_bytes.snapshot(bytes) && bytes == 15 * 512);
    multi[0].full.used.available_event = little(u16{8});
    auto flush = queue.submit({Kind::flush});
    assert(flush && Model::kicks == 3 && !queue.submit({Kind::read, 0, data[0]}));
    Model::complete(0, -1, true);
    assert(queue.poll_tag(flush.value()).value());
    Model::wake_before_wait = true;
    const auto waits = Model::waits;
    assert(tagged.flush() && Model::waits == waits);

    // A ready slot needs no wait even if the shared latch is clear.
    {
        auto& gate = static_cast<DeviceIrq<DeviceWait::block>&>(*binding).request_gate();
        const DeviceBinding::RequestGate::Guard guard(gate);
        os::drivers::detail::DeviceSignal quiet;
        assert(guard.status() && os::drivers::detail::service_block_irqs(*binding, quiet, [] { return true; }));
        assert(Model::waits == waits);
    }

    // Finish on a remote CPU between the last check and halt admission.
    race = true;
    flush = queue.submit({Kind::flush});
    assert(flush && queue.poll_tag(flush.value()).value() && !race && Model::waits == waits);
    race = true;
    assert(tagged.flush() && !race && Model::waits == waits);
    assert(disk_bytes.snapshot(bytes) && bytes == 15 * 512);
    std::array<std::byte, 2048> split{};
    assert(tagged.read_blocks(0, split));
    split[0] = split[1024] = std::byte{0x33};
    assert(tagged.write_blocks(0, split));
    assert(disk_bytes.snapshot(bytes) && bytes == 15 * 512 + 4096);

    // A spin service that never takes the line does not hold a finished request back.
    // The first round uses up the signal of the request before it.
    smp::spin_service = [] {};
    for (unsigned round = 0; round < 2; ++round)
    {
        flush = queue.submit({Kind::flush});
        assert(flush);
        Model::complete();
        bool found = false;
        for (unsigned pass = 0; pass <= os::drivers::detail::silent_passes && !found; ++pass)
        {
            const auto result = queue.poll_tag(flush.value());
            assert(result);
            found = result.value();
        }
        assert(found);
    }
    smp::spin_service = nullptr;

    // The last barriers of a shutdown complete without any interrupt, although the line stays bound.
    started = false;
    flush = queue.submit({Kind::flush});
    assert(flush);
    Model::complete();
    auto retired = queue.poll_tag(flush.value());
    assert(retired && retired.value());
    started = true;

    Model::offered = feature_flush;
    Model::max_size = 4096;
    Queue direct{};
    Disk plain(direct);
    assert(plain.initialize() && plain.limits().depth == 2);
    refuse = true;
    data[1][0] = std::byte{0x33};
    auto a = plain.submit({Kind::read, 2, data[0]});
    auto b = plain.submit({Kind::write, 3, {}, data[1]});
    assert(a && b && !plain.submit({Kind::read, 7, data[2]}));
    Model::complete(0, 1, true);
    Model::complete(0, 0, true);
    assert(plain.poll_tag(a.value()).value() && plain.poll_tag(b.value()).value() && data[0][0] == std::byte{3});
    assert(disk_bytes.snapshot(bytes) && bytes == 17 * 512 + 4096);
    a = plain.submit({Kind::read, 9, data[0]});
    b = plain.submit({Kind::read, 8, data[1]});
    Model::time += os::drivers::detail::request_deadline_ns;
    Model::late = true;
    assert(!plain.poll_tag(a.value()) && !Model::late && !plain.poll_tag(b.value()));
    assert(data[0][0] == std::byte{3} && !plain.submit({Kind::read, 9, data[0]}));

    Model::limit = 4;
    Queue small{};
    Disk stopping(small);
    assert(stopping.initialize() && stopping.limits().depth == 1);
    auto last_tag = stopping.submit({Kind::read, 2, data[0]});
    assert(last_tag && !stopping.preflight_shutdown() && stopping.stop_shutdown());
    // Draining an old tag cannot reopen admission after stop.
    for (unsigned pass = 0; pass < 2; ++pass)
    {
        assert(stopping.flush().code() == StatusCode::not_initialized);
        assert(stopping.read_blocks(0, data[0]).code() == StatusCode::not_initialized);
        assert(stopping.write_blocks(0, data[0]).code() == StatusCode::not_initialized);
        assert(stopping.submit({Kind::read, 0, data[0]}).status().code() == StatusCode::not_initialized);
        if (!pass)
        {
            assert(!stopping.poll_tag(last_tag.value()));
        }
    }
}
