// Drive the actual device callbacks and the kernel's serialized playback service.
#include <ok/audio/service.hpp>
#include "drivers/audio/virtio_sound.hpp"

#include <cassert>
#include <cstring>
#include <vector>

namespace
{
namespace snd = os::drivers::sound;
using namespace snd;
namespace irq = ok::interrupt;

constexpr u64 bus_address = 0x987654321000ull;
alignas(Buffers) std::byte storage[sizeof(Buffers)];
Buffers* dma;
u64 now;

enum class Fault
{
    none,
    absent,
    version,
    negotiation,
    truncated,
    memory,
    no_output,
    format,
    rate,
    channels,
    publish,
    no_bind,
    no_unbind,
    busy_unbind,
    no_clock,
    short_reply,
    long_reply,
    missing_stream,
    invalid_stream,
    wrong_head,
    error,
    timeout,
    late,
    incomplete,
    notify
};

struct Model
{
    Fault fault{};
    u32 info_bytes{};
    u32 streams{3}, features{16};
    u16 queue_failure{4};
    u8 status{}, needs_reset{};
    unsigned resets{}, reset_delay{}, setups{}, events_posted{}, posts{}, acks{};
    u16 submitted{}, controls{};
    u32 delay{}, command{}, fail_at{};
    bool rollback_fault{};
    bool mapped{}, discovery_miss{}, refuse_shutdown{};
    ok::ModuleShutdown shutdown{};
    std::string_view activity{};
    char log[128]{};
    unsigned frozen_reads{};
    bool frozen{}, stuck{}, charged{}, bound{}, driven{}, logged{}, published{}, pending{}, arm_race{}, stop_race{},
        refill_race{};
    bool outstanding[6]{};
    u16 tx_head[6]{}, control_head{}, previous_control{};
    bool repeat_control{}, config_irq{}, masked{}, mask_fails{};
    bool delayed_consumption{}, newest_first{}, race_tx{};
    u32 xrun_at{};
    std::vector<u32> commands;
    irq::IrqHandler handler{};
    void* context{};
    ok::KernelTimer* timer{};
    u64 deadline{};

    void clear()
    {
        assert(!charged && !bound && !timer);
        *this = {};
        dma = nullptr;
        now = 100;
    }

    void complete(u16 queue, u32 head, u32 bytes)
    {
        assert(charged);
        auto& used = dma->rings[queue].used;
        const u16 index = little(used.index);
        used.ring[index % 64] = {little(head), little(bytes)};
        used.index = little(static_cast<u16>(index + 1));
    }

    void finish(u16 slot, u32 bytes = 8, u32 status = 0x8000)
    {
        assert(outstanding[slot]);
        outstanding[slot] = false;
        dma->periods[slot].result[tx_head[slot] / 18] = {little(status), little(u32{412})};
        complete(2, tx_head[slot], bytes);
    }

    void event(u16 head, u32 code, u32 data, u32 bytes = 8)
    {
        dma->event[head] = {little(code), little(data)};
        complete(1, head, bytes);
    }

    void fire()
    {
        assert(handler && bound);
        pending = true;
        handler(context, 7);
    }

    void reply()
    {
        assert(charged && command);
        u32 bytes = 4;
        if (command == 0x100)
        {
            for (u32 i = 0; i < streams; ++i)
            {
                auto& s = dma->streams[i];
                assert(!s.features && !s.node && !s.formats && !s.rates && !s.direction && !s.minimum && !s.maximum);
                if (fault == Fault::missing_stream && i == 0)
                {
                    continue;
                }
                s.direction = (i != 2 || fault == Fault::no_output);
                s.features = little(features);
                s.rates = little(u64{1} << (fault == Fault::rate ? 6 : 7));
                s.formats = little(u64{1} << (fault == Fault::format ? 6 : 5));
                s.minimum = 1;
                s.maximum = fault == Fault::channels ? 1 : 2;
            }
            if (fault == Fault::invalid_stream)
            {
                dma->streams[0].direction = 2;
            }
            bytes = info_bytes ? info_bytes : bytes + 32 * streams;
        }
        if (command == xrun_at)
        {
            xrun_at = 0;
            event(1, 0x1101, 2);
        }
        if (command == 0x105 && stop_race)
        {
            finish(2);
        }
        if (command == 0x103 && fault != Fault::incomplete)
        {
            if (delayed_consumption)
            {
                // The device consumed this before STOP but only now publishes it.
                finish(3);
            }
            for (unsigned i = 0; i < 6; ++i)
            {
                if (outstanding[i])
                {
                    finish(i);
                }
            }
        }
        const bool inject = !fail_at || fail_at == command;
        dma->status[control_head / 3] = little(u32(inject && fault == Fault::error ? 0x8001 : 0x8000));
        complete(
            0,
            inject && fault == Fault::wrong_head ? 1 : control_head,
            inject && fault == Fault::short_reply ? 3 : bytes + (inject && fault == Fault::long_reply)
        );
        command = 0;
    }
} model;

u64 address(const void* pointer)
{
    return bus_address + (reinterpret_cast<ok::uptr>(pointer) - reinterpret_cast<ok::uptr>(storage));
}

void check(u16 q, u16 index, const void* buffer, u32 bytes, u16 flags)
{
    const auto& descriptor = dma->rings[q].descriptors[index];
    assert(little(descriptor.address) == address(buffer));
    assert(little(descriptor.length) == bytes);
    assert(little(descriptor.flags) == flags);
    if (flags & 1)
    {
        assert(little(descriptor.next) == index + 1);
    }
}

struct Bus
{
    u8 status()
    {
        if (model.resets > 1 && model.status && !model.stuck)
        {
            if (model.reset_delay)
            {
                --model.reset_delay;
            }
            else
            {
                model.status = 0;
            }
        }
        return model.status;
    }

    void status(u8 value)
    {
        if (!value)
        {
            assert(!model.bound || model.mask_fails);
            ++model.resets;
            if (model.fault == Fault::late && model.command)
            {
                model.reply();
            }
            return;
        }
        assert(
            (model.status == 0 && value == 1) || (model.status == 1 && value == 3) || (model.status == 3 && value == 11)
            || (model.status == 11 && value == 15)
        );
        if (value == 15)
        {
            assert(model.setups == 4 && little(dma->rings[1].available.index) == 32);
        }
        if (value != 11 || model.fault != Fault::negotiation)
        {
            model.status = value | (model.needs_reset == value ? 64 : 0);
        }
    }

    u32 features(u32 bank)
    {
        assert(bank == 1);
        return model.fault == Fault::version ? 0 : 1;
    }

    void features(u32 bank, u32 value)
    {
        assert(bank < 2 && value == bank);
    }

    Bus& configuration()
    {
        return *this;
    }

    bool load(u32 offset, std::array<u32, 3>& config)
    {
        assert(!offset && model.status == 11);
        config[0] = 2;
        config[1] = model.streams;
        return model.fault != Fault::truncated;
    }

    Status setup_dma(u16 q, u16 size, u64 desc, u64 avail, u64 used)
    {
        assert(q == model.setups++ && size == 64);
        auto& ring = dma->rings[q];
        assert(address(ring.descriptors) == desc && address(&ring.available) == avail && address(&ring.used) == used);
        assert(little(ring.available.flags) == 1);
        if (q == 3)
        {
            std::memset(dma->streams, 0xa5, sizeof(dma->streams));
        }
        if (q == 3 && model.needs_reset == 12)
        {
            model.status |= 64;
        }
        return q == model.queue_failure ? Status::fault("missing queue") : Status{};
    }

    bool notify(u16 q)
    {
        assert(model.status == 15 && q != 3 && dma->rings[3].available.index == 0);
        const auto& avail = dma->rings[q].available;
        if (q == 1)
        {
            const u16 end = little(avail.index);
            while (static_cast<u16>(model.events_posted) != end)
            {
                const u16 head = little(avail.ring[model.events_posted++ % 64]);
                assert(head < 64);
                check(1, head, &dma->event[head], 8, 2);
            }
            return true;
        }
        if (q == 2)
        {
            const u16 head = little(avail.ring[model.submitted++ % 64]);
            assert(head < 54 && head % 3 == 0 && model.submitted == little(avail.index));
            const u16 slot = head / 3 % 6;
            model.tx_head[slot] = head;
            const auto& period = dma->periods[slot];
            check(2, head, &period.stream, 4, 1);
            check(2, head + 1, period.pcm, 3840, 1);
            const auto& response = period.result[head / 18];
            check(2, head + 2, &response, 8, 2);
            assert(little(period.stream) == 2 && response.status == 0 && !model.outstanding[slot]);
            if (model.refill_race)
            {
                model.finish(4);
            }
            model.outstanding[slot] = true;
            if (model.newest_first)
            {
                model.finish(slot);
            }
            return model.fault != Fault::notify;
        }
        assert(q == 0 && !model.command && ++model.controls == little(avail.index));
        model.previous_control = model.control_head;
        const u16 head = model.control_head = little(avail.ring[(model.controls - 1) % 64]);
        assert(head < 63 && !(head % 3) && !dma->status[head / 3]);
        if (model.controls == 1)
        {
            const auto& query = dma->query;
            assert(
                little(query.code) == 0x100 && !query.first && little(query.count) == model.streams
                && little(query.size) == 32
            );
            check(0, head, &query, 16, 1);
            check(0, head + 1, &dma->status[head / 3], 4, 3);
            check(0, head + 2, dma->streams, 32 * model.streams, 2);
            for (u32 i = 0; i < model.streams; ++i)
            {
                const Stream empty{};
                assert(!std::memcmp(&dma->streams[i], &empty, sizeof(empty)));
            }
            model.command = 0x100;
        }
        else
        {
            const auto& request = dma->request;
            model.command = little(request.code);
            assert(little(request.stream) == 2);
            check(0, head, &request, model.command == 0x101 ? 24 : 8, 1);
            check(0, head + 1, &dma->status[head / 3], 4, 2);
            if (model.command == 0x101)
            {
                assert(little(request.buffer) == 23040 && little(request.period) == 3840);
                assert(!request.features);
                assert(request.channels == 2 && request.format == 5 && request.rate == 7 && !request.padding);
            }
        }
        model.commands.push_back(model.command);
        if ((!model.fail_at || model.command == model.fail_at)
            && (model.fault == Fault::timeout || model.fault == Fault::late))
        {
            return true;
        }
        if (model.repeat_control && model.command == 0x102)
        {
            dma->status[model.previous_control / 3] = little(u32{0x8000});
            model.complete(0, model.previous_control, 4);
            model.command = 0;
            return true;
        }
        if (!model.delay)
        {
            model.reply();
        }
        return true;
    }

    ok::Result<irq::PlatformLine> interrupt_line()
    {
        return irq::PlatformLine{7};
    }

    void enable_interrupts()
    {
        assert(model.bound);
        if (model.arm_race)
        {
            model.event(31, 0x1000, 0);
        }
    }

    bool pending_window() const
    {
        return model.mapped;
    }

    Status restore_window()
    {
        if (model.rollback_fault)
        {
            return Status::fault();
        }
        assert(model.mapped && !model.status && !model.bound && (!model.resets || model.resets >= 2));
        model.mapped = false;
        return {};
    }

    bool mask_interrupts()
    {
        assert(model.bound);
        return model.masked = !model.mask_fails;
    }

    u32 acknowledge()
    {
        ++model.acks;
        return std::exchange(model.pending, false) ? 1u : std::exchange(model.config_irq, false) ? 2u : 0u;
    }
};

Status discover(Bus&, u32 id, usize instance)
{
    assert(id == 25 && instance == 0);
    model.mapped = model.fault != Fault::absent;
    if (model.rollback_fault)
    {
        return Status::fault();
    }
    return model.fault == Fault::absent ? Status::not_found("absent") : Status{};
}
} // namespace

namespace ok
{
Status native_module_register_shutdown(const NativeModuleContext&, ModuleShutdown callback)
{
    assert(!model.charged && !model.resets && !model.shutdown && callback);
    if (model.refuse_shutdown)
    {
        return Status::busy();
    }
    model.shutdown = callback;
    return {};
}

Status arch::initialize_clock()
{
    return {};
}

Result<u64> arch::monotonic_nanoseconds()
{
    if (model.fault == Fault::no_clock)
    {
        return Status::io_error();
    }
    if (model.delay && model.command && !--model.delay)
    {
        model.reply();
    }
    if (std::exchange(model.race_tx, false))
    {
        model.event(0, 0x1101, 2);
        model.finish(4);
    }
    if (model.frozen)
    {
        assert(++model.frozen_reads < 3'000'000);
        return now;
    }
    now += 100'000'000;
    return now;
}

Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(const NativeModuleContext&, usize size, u64 mask)
{
    assert(!model.charged && size == sizeof(storage) && mask == ~u64{});
    if (model.fault == Fault::memory)
    {
        return Status::no_memory();
    }
    std::memset(storage, 0, sizeof(storage));
    dma = reinterpret_cast<Buffers*>(storage);
    model.charged = true;
    return DmaCoherentBuffer{storage, bus_address, {}, size};
}

Status native_module_dma_free_coherent(const DmaCoherentBuffer& buffer)
{
    assert(model.charged && !model.bound && !model.status && (!model.resets || model.resets >= 2) && !model.timer);
    assert(buffer.cpu == storage && buffer.bus == bus_address);
    model.charged = false;
    return {};
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass type,
    std::string_view name,
    std::string_view profile,
    void* object
)
{
    assert(type == ModuleDeviceClass::audio && name == "virtio-snd0" && profile == "ok.audio.playback.v1" && object);
    assert(model.charged && !model.command);
    if (model.fault == Fault::publish)
    {
        return Status::fault("publication");
    }
    model.published = true;
    return {};
}

void native_module_log(const NativeModuleContext&, std::string_view message)
{
    if (message.starts_with("queue_irq="))
    {
        assert(message.size() < sizeof(model.log));
        std::memcpy(model.log, message.data(), message.size());
        model.activity = {model.log, message.size()};
        return;
    }
    if (message == "discovery=absent")
    {
        assert(model.fault == Fault::absent && !model.charged);
        model.discovery_miss = true;
        return;
    }
    assert(model.bound && message == "irq=00007" && !model.logged);
    model.logged = true;
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view name)
{
    assert(name == "virtio-snd0" && model.published && !model.charged);
    model.published = false;
    return {};
}

bool native_module_timer_arm(const NativeModuleContext&, KernelTimer& timer, u64 deadline)
{
    model.deadline = deadline;
    return std::exchange(model.timer, &timer) != nullptr;
}

bool native_module_timer_cancel(KernelTimer& timer)
{
    assert(!model.timer || model.timer == &timer);
    return std::exchange(model.timer, nullptr) != nullptr;
}

namespace interrupt
{
bool platform_irqs_started()
{
    return true;
}

Status bind_device_irq(DeviceBinding& binding, IrqLine line, IrqTrigger)
{
    assert(!binding.bound() && binding.kind() == DeviceWait::audio);
    assert(line == 7 && model.published);
    if (model.fault == Fault::no_bind)
    {
        return Status::io_error();
    }
    binding.line_ = line;
    binding.bound_ = model.bound = true;
    model.handler = binding.handler_;
    model.context = binding.device_;
    return {};
}

Status unbind_device_irq(DeviceBinding& binding)
{
    assert(binding.bound() && binding.line() == 7 && binding.kind() == DeviceWait::audio);
    assert(model.handler == binding.handler_ && model.context == binding.device_ && model.bound);
    assert(model.masked || !model.status);
    if (model.fault == Fault::busy_unbind)
    {
        return Status::busy("remote IRQ snapshot");
    }
    if (model.fault == Fault::no_unbind)
    {
        return Status::io_error();
    }
    model.fire();
    binding.bound_ = model.bound = false;
    return {};
}

void drive_events(EventSource source)
{
    assert(model.bound && source == EventSource::audio);
    model.driven = true;
}

void post_event(EventSource source)
{
    assert(source == EventSource::audio);
    ++model.posts;
}
} // namespace interrupt
} // namespace ok

namespace
{
using Device = Playback<Bus>;
constexpr bool polling = os::drivers::detail::polling_selected;
std::array<std::byte, 3840> pcm{};
std::array<audio::Completion, 6> batch{};

void prefill(Device& device, u32 count = 5)
{
    for (u32 i = 1; i <= count; ++i)
    {
        pcm[0] = std::byte(i);
        pcm.back() = std::byte(255 - i);
        assert(device.submit({17, i}, pcm));
    }
}

void failures()
{
    for (u8 phase : {1, 3, 11, 12, 15})
    {
        model.clear();
        model.needs_reset = phase;
        Device device;
        assert(!device.load({}) && !model.charged && !model.events_posted && !model.controls);
        assert(model.setups == (phase < 12 ? 0 : 4));
    }
    model.clear();
    model.rollback_fault = true;
    Device failed;
    assert(!failed.load({}) && model.charged && model.mapped && !model.resets);
    assert(!failed.reset() && !failed.load({}));
    model.rollback_fault = false;
    assert(failed.reset() && !model.mapped && !model.charged);
    for (auto fault :
         {Fault::absent,
          Fault::version,
          Fault::negotiation,
          Fault::truncated,
          Fault::memory,
          Fault::format,
          Fault::rate,
          Fault::channels,
          Fault::no_output,
          Fault::publish,
          Fault::short_reply,
          Fault::long_reply,
          Fault::invalid_stream,
          Fault::missing_stream,
          Fault::wrong_head,
          Fault::error,
          Fault::timeout,
          Fault::late,
          Fault::no_clock})
    {
        model.clear();
        model.fault = fault;
        Device device;
        assert(!device.load({}));
        assert(!model.mapped && !model.charged && !model.published && !model.bound);
        assert(model.resets == ((fault == Fault::absent || fault == Fault::memory) ? 0 : 2));
        assert(model.discovery_miss == (fault == Fault::absent));
        if (fault == Fault::late)
        {
            assert(!model.command);
        }
    }
    for (u32 bytes : {4u, 5u, 100u})
    {
        model.clear();
        model.info_bytes = bytes;
        Device device;
        assert(device.load({}) && device.configure(audio::playback_format));
        assert(device.unload());
    }
    for (u32 count : {0u, 65u, ~0u})
    {
        model.clear();
        model.streams = count;
        Device device;
        assert(!device.load({}) && !model.setups);
    }
    for (u16 q = 0; q < 4; ++q)
    {
        model.clear();
        model.queue_failure = q;
        Device device;
        assert(!device.load({}) && !model.charged);
    }
    for (u32 code = 0x101; code <= 0x105; ++code)
    {
        model.clear();
        model.fail_at = code;
        model.fault = Fault::error;
        Device device;
        assert(device.load({}));
        assert(device.configure(audio::playback_format).ok() == (code > 0x102));
        if (code > 0x102)
        {
            prefill(device);
            assert(device.start().ok() == (code != 0x104));
            if (code != 0x104)
            {
                assert(!device.stop(true));
            }
        }
        assert(!device.configure(audio::playback_format) && !device.submit({18, 2}, pcm));
        assert(device.reset() && !model.charged);
    }
}

void playback(bool no_line)
{
    model.clear();
    model.info_bytes = no_line ? 4 : 100;
    model.delay = 3;
    model.arm_race = true;
    model.features = 0xffffffff;
    if (no_line)
    {
        model.fault = Fault::no_bind;
    }
    Device device;
    assert(device.load({}) && !model.delay && model.events_posted == 32);
    assert(model.driven == (!polling && !no_line));
    assert(model.logged == model.driven);
    assert(model.posts == model.bound);
    assert(little(dma->rings[2].available.flags) == !model.bound);
    assert(device.reap(batch).value() == 0);
    assert(model.events_posted == 32 + unsigned(model.bound));
    assert(device.configure(audio::playback_format));
    prefill(device, 6);
    assert(device.submit({17, 7}, pcm).code() == ok::StatusCode::would_block);
    assert(!device.submit({18, 7}, pcm));
    assert(!device.submit({17, 7}, std::span(pcm).first(3839)));
    pcm[0] = std::byte{9};
    assert(dma->periods[0].pcm[0] == std::byte{1} && dma->periods[0].pcm[3839] == std::byte{254});
    assert(device.start());
    assert(!device.stop(false));
    model.finish(4);
    model.finish(3);
    model.finish(1);
    if (model.bound)
    {
        const auto posts = model.posts;
        model.handler(model.context, 7);
        assert(model.posts == posts);
        model.config_irq = true;
        model.handler(model.context, 7);
        model.fire();
        assert(model.posts == posts + 2);
    }
    const auto before = model.posts;
    assert(device.reap(std::span(batch).first(1)).value() == 1 && batch[0].token.serial == 5);
    assert(model.posts == before + 1 && device.position().available == 1);
    assert(device.reap(batch).value() == 2 && batch[0].token.serial == 4 && batch[1].token.serial == 2);
    assert(batch[1].token.epoch == 17 && batch[1].frames == 960);
    assert(device.position().completed == 2880 && device.position().latency_frames == 103);
    assert(device.submit({17, 7}, pcm));
    assert(device.stop(true));
#if defined(OK_NATIVE_EXIT_REPORTS)
    assert(!model.bound || model.activity == "queue_irq=0:1 watchdog=0 recovered=0");
#else
    assert(model.activity.empty());
#endif
    assert((model.commands == std::vector<u32>{0x100, 0x101, 0x102, 0x104, 0x105, 0x103}));
    assert(device.configure(audio::playback_format));
    assert(device.submit({20, 8}, pcm));
    assert(device.stop(true) && model.commands.back() == 0x103 && !device.position().flags);
    assert(device.unload() && !model.mapped && !model.published && !model.charged);
}

void service()
{
    model.clear();
    Device device;
    audio::Service service;
    assert(device.load({}) && service.attach(device, "virtio-snd0"));
    assert(service.change_session(1, true));
    const auto owner = service.offer(&device, 7, 1).value();
    assert(service.acquire(owner, 1) && service.configure(owner, audio::playback_format));
    for (unsigned round = 0; round < 3; ++round)
    {
        assert(service.prepare(owner));
        auto epoch = service.epoch();
        for (int i = 0; i < 5; ++i)
        {
            assert(service.write(owner, epoch, pcm));
        }
        assert(service.start(owner));
        if (!round)
        {
            for (unsigned i = 0; i < 32; ++i)
            {
                model.event(i, i % 2 ? 0x1101 : 0x1001, 1);
            }
            assert(service.service() && service.queued() == 5 && model.events_posted == 64);
            model.event(34, 0x1101, 2);
            assert(service.service() && service.state() == audio::State::running && service.queued() == 5);
            for (unsigned i = 0; i < 5; ++i)
            {
                model.finish(i);
            }
            assert(service.service() && service.state() == audio::State::xrun && !service.progress().underruns);
            assert(service.write(owner, service.epoch(), pcm).code() == ok::StatusCode::broken_pipe);
            continue;
        }
        model.finish(4);
        model.finish(0);
        assert(service.service() && service.queued() == 3 && service.writable());
        if (round == 2)
        {
            assert(service.drain(owner));
        }
        for (auto slot : {1, 3, 2})
        {
            model.finish(slot);
        }
        assert(service.service());
        assert(service.state() == (round == 2 ? audio::State::configured : audio::State::xrun));
    }
    assert(service.progress().missed_refills == 2 && service.progress().completed == 14400);
    assert(service.release(owner) && service.shutdown());
}

void stop_fence()
{
    model.clear();
    Device device;
    audio::Service service;
    assert(device.load({}) && service.attach(device, "virtio-snd0"));
    assert(service.change_session(1, true));
    const auto owner = service.offer(&device, 7, 1).value();
    assert(service.acquire(owner, 1) && service.configure(owner, audio::playback_format));
    assert(service.prepare(owner));
    for (unsigned i = 0; i < 5; ++i)
    {
        assert(service.write(owner, service.epoch(), pcm));
    }
    assert(service.start(owner));
    model.finish(4);
    assert(service.service() && service.queued() == 4);
    model.finish(0);
    model.stop_race = true;
    model.delayed_consumption = true;
    assert(service.drop(owner));
    assert(device.position().flags == audio::position_uncertain);
    assert(service.progress().completed == 3 * 960 && !service.progress().discarded);
    assert(device.position().completed == 3 * 960 && device.position().available == 0);
    model.delayed_consumption = false;
    assert(service.prepare(owner) && !device.position().completed && !device.position().flags);
    assert(!service.progress().completed && !service.progress().discarded);
    assert(service.write(owner, service.epoch(), pcm));
    model.finish(0);
    assert(!service.drop(owner) && service.state() == audio::State::lost);
    assert(service.shutdown() && !model.charged);
}

void delayed_progress()
{
    for (bool refill : {false, true})
    {
        model.clear();
        model.features = 0;
        Device device;
        audio::Service service;
        assert(device.load({}) && service.attach(device, "virtio-snd0"));
        assert(service.change_session(1, true));
        const auto owner = service.offer(&device, 7, 1).value();
        assert(service.acquire(owner, 1) && service.configure(owner, audio::playback_format) && service.prepare(owner));
        for (unsigned i = 0; i < 5; ++i)
        {
            assert(service.write(owner, service.epoch(), pcm));
        }
        assert(service.start(owner));
        for (unsigned i = 0; i < 4; ++i)
        {
            model.finish(i);
        }
        // The fifth used entry is delayed past refill or DRAIN.
        if (refill)
        {
            model.newest_first = true;
            assert(service.write(owner, service.epoch(), pcm));
            assert(service.service() && service.queued() == 1 && service.state() == audio::State::running);
        }
        assert(service.drain(owner));
        model.finish(4);
        assert(service.service() && service.state() == audio::State::configured);
        assert(service.progress().completed == (5u + refill) * 960);
        assert(!service.progress().underruns && !service.progress().missed_refills);
        assert(service.shutdown());
    }
}

void refill_fence()
{
    for (bool racing : {false, true})
    {
        model.clear();
        model.features = 0;
        Device device;
        assert(device.load({}) && device.configure(audio::playback_format));
        prefill(device);
        assert(device.start());
        for (unsigned i = 0; i < 4; ++i)
        {
            model.finish(i);
        }
        assert(device.reap(batch).value() == 4);
        const auto posts = model.posts;
        if (racing)
        {
            model.refill_race = true;
            assert(device.submit({17, 6}, pcm));
            assert(model.posts == posts + unsigned(model.bound));
            assert(device.reap(batch).value() == 2);
            assert(batch[0].outcome == audio::Outcome::missed_refill && batch[0].token.epoch == 17 && !batch[0].frames);
            assert(batch[1].outcome == audio::Outcome::consumed && batch[1].token.serial == 5);
        }
        else
        {
            model.finish(4);
            assert(device.submit({17, 6}, pcm).code() == ok::StatusCode::broken_pipe);
            assert(model.submitted == 5 && device.position().submitted == 5 * 960);
        }
        assert(device.stop(true) && device.position().completed == 5 * 960 && device.reset());
    }

    model.clear();
    Device device;
    audio::Service service;
    assert(device.load({}) && service.attach(device, "virtio-snd0"));
    assert(service.change_session(1, true));
    const auto owner = service.offer(&device, 7, 1).value();
    assert(service.acquire(owner, 1) && service.configure(owner, audio::playback_format));
    assert(service.prepare(owner));
    for (unsigned i = 0; i < 6; ++i)
    {
        assert(service.write(owner, service.epoch(), pcm));
    }
    assert(service.start(owner));
    for (unsigned i = 0; i < 6; ++i)
    {
        model.finish(i);
    }
    model.event(1, 0x1101, 2);
    assert(service.service() && service.state() == audio::State::xrun);
    assert(service.progress().completed == 6 * 960 && !service.progress().discarded);
    assert(!service.progress().underruns && service.progress().missed_refills == 1);
    assert(service.shutdown());
}

void terminal_events()
{
    model.clear();
    Device device;
    assert(device.load({}) && device.configure(audio::playback_format));
    prefill(device);
    assert(device.start());
    model.race_tx = true;
    assert(device.reap(batch).value() == 1);
    assert(batch[0].outcome == audio::Outcome::consumed && batch[0].token.serial == 5);
    assert(device.stop(true) && device.position().flags == audio::position_uncertain);
    assert(device.reset());
    for (u32 phase : {0u, 0x105u, 0x103u})
    {
        model.clear();
        Device draining;
        audio::Service service;
        assert(draining.load({}) && service.attach(draining, "virtio-snd0"));
        assert(service.change_session(1, true));
        const auto owner = service.offer(&draining, 7, 1).value();
        assert(service.acquire(owner, 1) && service.configure(owner, audio::playback_format) && service.prepare(owner));
        for (unsigned i = 0; i < 5; ++i)
        {
            assert(service.write(owner, service.epoch(), pcm));
        }
        assert(service.start(owner) && service.drain(owner));
        for (unsigned i = 0; i < 4; ++i)
        {
            model.finish(i);
        }
        model.xrun_at = phase;
        model.race_tx = !phase;
        if (phase)
        {
            model.finish(4);
        }
        assert(service.service() && service.state() == audio::State::configured);
        assert(!service.progress().underruns && !service.progress().missed_refills);
        assert(service.progress().completed == 4800 && !service.progress().discarded);
        model.event(3, 0x1101, 2);
        assert(service.prepare(owner) && !draining.position().flags);
        assert(service.service() && service.state() == audio::State::prepared);
        for (unsigned i = 0; i < 5; ++i)
        {
            assert(service.write(owner, service.epoch(), pcm));
        }
        assert(service.start(owner));
        // An old event can be published after the next START.
        model.event(4, 0x1101, 2);
        assert(service.service() && service.state() == audio::State::running && service.queued() == 5);
        assert(!service.progress().underruns && !draining.position().flags);
        assert(service.shutdown());
    }
}

void stalled_playback()
{
    model.clear();
    Device device;
    assert(device.load({}) && device.configure(audio::playback_format));
    prefill(device);
    assert(device.start());
    model.frozen = true;
    const auto limit = os::drivers::detail::PollLimit::max_stalled;
    for (u32 i = 1; i < limit; ++i)
    {
        assert(device.reap(batch).value() == 0);
    }
    assert(!device.reap(batch));
    assert(!device.start() && device.reset() && !model.charged);

    model.clear();
    Device clock;
    assert(clock.load({}) && clock.configure(audio::playback_format));
    prefill(clock);
    assert(clock.start());
    const auto started = now;
    assert(clock.reap(batch));
    now = started + 1;
    model.frozen = true;
    assert(!clock.reap(batch) && clock.reset());
}

void watchdog_race()
{
    if (polling)
    {
        return;
    }
    model.clear();
    Device device;
    assert(device.load({}) && device.configure(audio::playback_format));
    prefill(device);
    assert(device.start());
    model.finish(0);
    model.fire();
    assert(device.reap(batch).value() == 1);
    auto* timer = std::exchange(model.timer, nullptr);
    timer->callback(timer);
    model.race_tx = true;
    assert(device.reap(batch).value() == 1 && device.stop(true));
#if defined(OK_NATIVE_EXIT_REPORTS)
    assert(model.activity == "queue_irq=0:1 watchdog=1 recovered=1");
#else
    assert(model.activity.empty());
#endif
    assert(device.reset());
}

void missing_interrupts()
{
    model.clear();
    Device device;
    assert(device.load({}) && device.configure(audio::playback_format));
    prefill(device);
    assert(device.start());
    for (u16 i = 0; i < 5; ++i)
    {
        model.finish(i);
        if (model.bound)
        {
            assert(model.timer && model.deadline > now && model.deadline - now <= 40'000'000);
            const auto posts = model.posts;
            now = model.deadline;
            auto* timer = std::exchange(model.timer, nullptr);
            timer->callback(timer);
            assert(model.posts == posts + 1);
        }
        assert(device.reap(batch).value() == 1 && batch[0].token.serial == i + 1u);
    }
    assert(!model.timer && device.stop(false));
#if defined(OK_NATIVE_EXIT_REPORTS)
    assert(!model.bound || model.activity == "queue_irq=0:0 watchdog=5 recovered=5");
#else
    assert(model.activity.empty());
#endif
    assert(device.reset());
}

void invalid_completions()
{
    for (unsigned i = 0; i < 13; ++i)
    {
        model.clear();
        Device device;
        assert(device.load({}) && device.configure(audio::playback_format));
        prefill(device);
        if (i != 9)
        {
            assert(device.start());
        }
        switch (i)
        {
            case 0:
                model.finish(0, 7);
                break;
            case 1:
                model.finish(0, 9);
                break;
            case 2:
                model.finish(0, 8, 0x8003);
                break;
            case 3:
                model.complete(2, 0x10003, 8);
                break;
            case 4:
                model.finish(0);
                model.complete(2, 0, 8);
                break;
            case 5:
                model.event(0, 0x1101, 2, 4);
                break;
            case 6:
                model.event(2, 0x1101, 2);
                model.event(2, 0x1101, 2);
                break;
            case 7:
                model.complete(3, 0, 8);
                break;
            case 8:
                model.status |= 64;
                break;
            case 9:
                model.finish(0);
                break;
            case 10:
                model.complete(0, 0, 4);
                break;
            case 11:
                model.complete(2, 15, 8);
                break;
            case 12:
                assert(device.reap(batch).value() == 0);
                if (model.bound)
                {
                    assert(model.timer && model.deadline > now);
                    const auto posts = model.posts;
                    model.timer->callback(model.timer);
                    assert(model.posts == posts + 1);
                }
                now += 5'000'000'000;
                break;
        }
        assert(!device.reap(batch) && !device.submit({17, 6}, pcm));
        assert(device.reset() && !model.charged);
    }
}

void delayed_duplicates()
{
    for (unsigned fault = 0; fault < 6; ++fault)
    {
        model.clear();
        Device device;
        assert(device.load({}));
        if (!fault)
        {
            model.repeat_control = true;
            assert(!device.configure(audio::playback_format));
            assert(device.reset());
            continue;
        }
        assert(device.configure(audio::playback_format));
        prefill(device);
        assert(device.start());
        if (fault == 1)
        {
            const auto old = model.tx_head[0];
            model.finish(0);
            assert(device.reap(batch).value() == 1 && device.submit({17, 6}, pcm));
            dma->periods[0].result[old / 18].status = little(u32{0x8000});
            model.complete(2, old, 8);
        }
        else if (fault == 2)
        {
            model.event(0, 0x1000, 0);
            assert(!device.reap(batch).value());
            model.event(0, 0x1000, 0);
        }
        else if (fault == 3)
        {
            model.complete(1, 0, 8);
        }
        else if (fault == 4)
        {
            model.event(0, 0x1001, 2);
        }
        else
        {
            model.event(0, 0x1101, 3);
        }
        assert(!device.reap(batch) && model.charged);
        assert(device.reset() && !model.charged);
    }
}

Device unattached, failed_probe;

void inventory()
{
    using Phase = ok::ModuleShutdownPhase;
    model.clear();
    model.refuse_shutdown = true;
    assert(!load_module<unattached>({}) && !model.setups);
    model.refuse_shutdown = false;
    assert(load_module<unattached>({}) && model.shutdown && model.charged);
    assert(model.shutdown(Phase::capability) && model.shutdown(Phase::preflight));
    assert(model.resets == 1 && model.charged && model.published);
    model.stuck = true;
    // A stuck output must not prevent the storage seal. Its memory stays.
    assert(model.shutdown(Phase::stop) && model.charged);
    assert(!unattached.load({}) && model.resets == 2);
    model.stuck = false;
    assert(model.shutdown(Phase::stop) && !model.charged);
    assert(model.shutdown(Phase::stop) && model.resets == 3);

    model.clear();
    model.stuck = true;
    model.fault = Fault::timeout;
    assert(!load_module<failed_probe>({}) && model.shutdown && !model.published && model.charged);
    assert(!failed_probe.load({}) && model.resets == 2);
    assert(model.shutdown(Phase::stop) && model.charged);
    model.stuck = false;
    assert(model.shutdown(Phase::stop) && !model.charged);
}

void deferred_removal()
{
    if (polling)
    {
        return;
    }
    for (bool refused_mask : {false, true})
    {
        model.clear();
        Device device;
        audio::Service service;
        assert(device.load({}) && service.attach(device, "virtio-snd0"));
        assert(service.change_session(1, true));
        const auto owner = service.offer(&device, 7, 1).value();
        assert(service.acquire(owner, 1) && service.configure(owner, audio::playback_format) && service.prepare(owner));
        for (unsigned i = 0; i < 5; ++i)
        {
            assert(service.write(owner, service.epoch(), pcm));
        }
        assert(service.start(owner) && service.drain(owner));
        model.mask_fails = refused_mask;
        model.fault = Fault::busy_unbind;
        model.finish(0, 7);
        assert(!service.service() && service.state() == audio::State::lost && !service.present());
        assert(model.bound && model.mapped && model.charged && model.resets == 1 + unsigned(refused_mask));
        model.fire();
        model.fault = Fault::none;
        assert(service.shutdown() && service.shutdown() && !service.present());
        assert(!model.bound && !model.mapped && !model.charged && model.resets == 2);
        assert(!device.configure(audio::playback_format));
    }
}

void shared_line()
{
    if (polling)
    {
        return;
    }
    model.clear();
    Device device;
    assert(device.load({}) && model.bound);
    model.mask_fails = model.stuck = true;
    assert(!device.reset() && model.mapped && model.charged && model.bound && !model.masked);
    const auto acks = model.acks;
    model.fire();
    assert(model.acks == acks + 1);
    model.stuck = false;
    assert(device.reset() && !model.bound && !model.charged);
}

void teardown()
{
    model.clear();
    Device silent;
    model.frozen = model.stuck = true;
    model.fault = Fault::timeout;
    assert(!silent.load({}) && model.charged && model.resets == 2);
    model.stuck = false;
    assert(silent.reset() && !model.charged);

    model.clear();
    Device missing;
    assert(missing.load({}) && missing.configure(audio::playback_format));
    prefill(missing);
    model.fault = Fault::incomplete;
    assert(!missing.stop(true) && model.charged && missing.reset());

    model.clear();
    Device delayed;
    assert(delayed.load({}) && delayed.configure(audio::playback_format));
    prefill(delayed);
    assert(delayed.start());
    model.reset_delay = 4;
    assert(delayed.reset() && !model.reset_delay && !model.charged);

    model.clear();
    Device stuck;
    assert(stuck.load({}) && stuck.configure(audio::playback_format));
    model.fault = Fault::notify;
    assert(!stuck.submit({17, 1}, pcm));
    if (!polling)
    {
        model.fault = Fault::no_unbind;
        assert(!stuck.reset() && model.bound && model.resets == 1 && model.charged);
    }
    model.fault = Fault::none;
    model.stuck = true;
    assert(!stuck.reset() && model.charged && !model.bound);
    model.finish(0);
    assert(!stuck.reap(batch) && !stuck.configure(audio::playback_format));
}
} // namespace

int main()
{
    failures();
    playback(false);
    playback(true);
    service();
    stop_fence();
    delayed_progress();
    refill_fence();
    terminal_events();
    stalled_playback();
    watchdog_race();
    missing_interrupts();
    invalid_completions();
    delayed_duplicates();
    inventory();
    deferred_removal();
    shared_line();
    teardown();
}
