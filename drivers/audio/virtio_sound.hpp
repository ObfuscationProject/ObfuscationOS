#pragma once

#include <ok/core/fixed.hpp>
#include "virtio_sound_queue.hpp"

#include <new>

namespace os::drivers::sound
{
// The playback service owns the rings. The line handler touches only the ISR.
template <typename Bus>
class Playback final : public audio::PlaybackDevice
{
    enum class State
    {
        idle,
        prepared,
        running,
        retired
    };

    struct Slot
    {
        audio::Token token{};
        u64 since{};
    };

    static constexpr u64 timeout = 5'000'000'000;
    static constexpr u8 live =
        vio::status_acknowledge | vio::status_driver | vio::status_features_ok | vio::status_driver_ok;

public:
    Status load(const ok::NativeModuleContext& context)
    {
        // A retired instance can still own queues after a failed reset.
        if (claimed_ || state_ == State::retired)
        {
            return Status::busy();
        }
        owner_ = context;
        using vio::discover;
        if (auto status = discover(bus_, 25, 0); !status)
        {
            if (status.code() == ok::StatusCode::not_found)
            {
                ok::native_module_log(owner_, "discovery=absent");
                return Status::no_device();
            }
            return status;
        }
        claimed_ = mapped_ = true;
        auto status = initialize();
        if (status)
        {
            status = ok::native_module_publish_device(
                context,
                ok::ModuleDeviceClass::audio,
                "virtio-snd0",
                audio::playback_interface,
                static_cast<audio::PlaybackDevice*>(this)
            );
        }
        if (!status)
        {
            auto stopped = reset();
            return stopped ? status : stopped;
        }
        bind();
        return {};
    }

    Status unload()
    {
        if (auto status = reset(); !status)
        {
            return status;
        }
        return ok::native_module_withdraw_device(owner_, "virtio-snd0");
    }

    audio::Format capabilities() const override
    {
        return audio::playback_format;
    }

    Status configure(audio::Format format) override
    {
        if (state_ != State::idle || format != capabilities())
        {
            return Status::invalid_argument();
        }
        if (!recycle() || queue_[tx].ready() || !command(parameters) || !command(prepare))
        {
            return retire();
        }
        state_ = State::prepared;
        position_ = {0, 0, 0, audio::periods, ~u32{}};
        return {};
    }

    Status submit(audio::Token token, std::span<const std::byte> pcm) override
    {
        if ((state_ != State::prepared && state_ != State::running) || pcm.size() != audio::period_bytes
            || !token.serial || (position_.submitted && token.epoch != epoch_))
        {
            return Status::invalid_argument();
        }
        if (!healthy())
        {
            return retire();
        }
        if (!position_.available)
        {
            return Status::would_block();
        }
        auto now = ok::arch::monotonic_nanoseconds();
        if (!now)
        {
            return retire();
        }
        for (u16 i = 0; i < audio::periods; ++i)
        {
            if (slots_[i].token.serial)
            {
                continue;
            }
            auto& period = dma_->periods[i];
            period.stream = little(stream_);
            for (usize n = 0; n < pcm.size(); ++n)
            {
                period.pcm[n] = pcm[n];
            }
            auto& bank = tx_bank_[i];
            auto& response = period.result[bank];
            response = {};
            auto& q = queue_[tx];
            const u16 head = (bank * audio::periods + i) * 3;
            q.describe(head, period.stream, vio::descriptor_next);
            q.describe(head + 1, period.pcm, vio::descriptor_next);
            q.describe(head + 2, response, vio::descriptor_write);
            const u16 pending = q.pending();
            if (state_ == State::running)
            {
                const u16 ready = q.ready();
                if (ready > pending)
                {
                    return retire();
                }
                if (ready == pending)
                {
                    return Status::broken_pipe();
                }
            }
            bank = (bank + 1) % tx_banks;
            slots_[i] = {token, now.value()};
            epoch_ = token.epoch;
            q.publish(head);
            if (!bus_.notify(tx))
            {
                return retire();
            }
            position_.submitted += audio::period_frames;
            --position_.available;
            // The replacement is committed. Report any observed gap on reap.
            if (state_ == State::running && q.exhausted_before(head))
            {
                missed_ = true;
                if (irq_.bound())
                {
                    post();
                }
            }
            return {};
        }
        return retire();
    }

    Status start() override
    {
        if (state_ != State::prepared || queue_[tx].pending() < audio::target)
        {
            return Status::invalid_argument();
        }
        if (!recycle() || queue_[tx].ready() || !command(sound::start))
        {
            return retire();
        }
        state_ = State::running;
        start_irq_ = last_irq_ = queue_irq_.load(std::memory_order_relaxed);
        start_tick_ = last_tick_ = ticks_.load(std::memory_order_relaxed);
        recovered_ = 0;
        auto now = ok::arch::monotonic_nanoseconds();
        if (!now)
        {
            return retire();
        }
        for (auto& slot : slots_)
        {
            slot.since = now.value();
        }
        arm(now.value(), now.value());
        return {};
    }

    ok::Result<u32> reap(std::span<audio::Completion> out) override
    {
        if (state_ == State::retired)
        {
            return Status::no_device();
        }
        if (!irq_.bound())
        {
            static_cast<void>(bus_.acknowledge());
        }
        if (irq_.bound() && state_ == State::running)
        {
            const auto tick = ticks_.load(std::memory_order_relaxed);
            const auto irq = queue_irq_.load(std::memory_order_relaxed);
            if (tick != last_tick_ && irq == last_irq_ && queue_[tx].ready())
            {
                ++recovered_;
            }
            last_tick_ = tick;
            last_irq_ = irq;
        }
        if (!healthy() || queue_[control].ready() || !recycle() || !harvest(false) || !recycle())
        {
            return retire();
        }
        u32 count = 0;
        if ((underrun_ || missed_) && !out.empty())
        {
            out[count++] = {{epoch_, 0}, 0, underrun_ ? audio::Outcome::underrun : audio::Outcome::missed_refill};
            underrun_ = missed_ = false;
        }
        while (count < out.size() && completed_)
        {
            out[count++] = results_[first_];
            first_ = (first_ + 1) % audio::periods;
            --completed_;
            ++position_.available;
        }
        if (underrun_ || missed_ || completed_ || queue_[tx].ready() || queue_[events].ready())
        {
            post();
        }
        return count;
    }

    audio::Position position() const override
    {
        return position_;
    }

    Status stop(bool discard) override
    {
        if ((state_ != State::prepared && state_ != State::running)
            || (!discard && (queue_[tx].pending() || completed_)))
        {
            return Status::invalid_argument();
        }
        // Exclude interrupts raised by the stop commands themselves.
        const auto end_irq = queue_irq_.load(std::memory_order_relaxed);
        const auto end_tick = ticks_.load(std::memory_order_relaxed);
        if (state_ == State::running && !command(sound::stop))
        {
            return retire();
        }
        // RELEASE returns every head, but cannot tell which ones played.
        if (!harvest(false, true))
        {
            return retire();
        }
        if (discard && state_ == State::running && queue_[tx].pending())
        {
            position_.flags |= audio::position_uncertain;
        }
        // Keep the old epoch active through the final event snapshot.
        cancel();
        if (!command(release) || !harvest(true) || queue_[tx].pending() || !recycle())
        {
            return retire();
        }
        if (irq_.bound() && state_ == State::running)
        {
            report_activity(end_irq, end_tick);
        }
        state_ = State::idle;
        first_ = completed_ = 0;
        underrun_ = missed_ = false;
        position_.available = 0;
        return {};
    }

    Status reset() override
    {
        if (state_ == State::running || state_ == State::prepared)
        {
            static_cast<void>(stop(true));
        }
        state_ = State::retired;
        position_.available = 0;
        cancel();
        if (irq_.bound() && bus_.mask_interrupts())
        {
            if (auto status = ok::interrupt::unbind_device_irq(irq_); !status)
            {
                return status;
            }
        }
        if (claimed_)
        {
            if (auto status = vio::reset_device(bus_); !status)
            {
                return status;
            }
            // Without a verified mask the handler must survive a failed reset.
            if (irq_.bound())
            {
                if (auto status = ok::interrupt::unbind_device_irq(irq_); !status)
                {
                    return status;
                }
            }
            claimed_ = false;
        }
        if (mapped_)
        {
            if (auto status = bus_.restore_window(); !status)
            {
                return status;
            }
            mapped_ = false;
        }
        if (allocation_.cpu)
        {
            vio::barrier();
            if (auto status = ok::native_module_dma_free_coherent(allocation_); !status)
            {
                return status;
            }
            allocation_ = {};
            dma_ = nullptr;
        }
        return {};
    }

private:
    Status retire()
    {
        state_ = State::retired;
        position_.available = 0;
        return Status::io_error();
    }

    bool healthy()
    {
        return bus_.status() == live && !queue_[rx].ready();
    }

    Status initialize()
    {
        if (auto status = ok::arch::initialize_clock(); !status)
        {
            return status;
        }
        if (auto status = vio::negotiate(bus_); !status)
        {
            return status;
        }
        std::array<u32, 3> config{};
        if (!bus_.configuration().load(0, config) || !config[1] || config[1] > max_streams)
        {
            return Status::unsupported("invalid Virtio sound configuration");
        }
        jacks_ = config[0];
        streams_ = config[1];
        auto memory = ok::native_module_dma_allocate_coherent(owner_, sizeof(Buffers), ok::native_module_dma_mask(64));
        if (!memory)
        {
            return memory.status();
        }
        allocation_ = memory.value();
        dma_ = new (allocation_.cpu) Buffers;
        for (u16 i = 0; i < queues; ++i)
        {
            if (auto status = queue_[i].setup(bus_, static_cast<Queue>(i), *dma_, allocation_.bus); !status)
            {
                return status;
            }
        }
        for (u16 i = 0; i < event_depth; ++i)
        {
            spare_[i] = event_depth + i;
            queue_[events].describe(i, dma_->event[i], vio::descriptor_write);
            queue_[events].publish(i);
        }
        if (!vio::start_device(bus_) || !bus_.notify(events) || !command(info))
        {
            return Status::io_error();
        }
        for (u32 i = 0; i < streams_; ++i)
        {
            if (!dma_->streams[i].valid())
            {
                return Status::io_error("invalid Virtio PCM_INFO record");
            }
        }
        for (u32 i = 0; i < streams_; ++i)
        {
            const auto& stream = dma_->streams[i];
            if (stream.supported())
            {
                stream_ = i;
                features_ = little(stream.features) & xrun_feature;
                return {};
            }
        }
        return Status::unsupported("no stereo S16LE 48 kHz output");
    }

    bool command(Command code)
    {
        auto& q = queue_[control];
        auto clock = [] { return ok::arch::monotonic_nanoseconds(); };
        auto now = clock();
        if (!now || !healthy() || q.pending() || q.ready())
        {
            return false;
        }
        u32 bytes = sizeof(u32);
        const u16 head = next_control_ * 3;
        auto& status = dma_->status[next_control_];
        status = 0;
        next_control_ = (next_control_ + 1) % control_heads;
        if (code == info)
        {
            for (u32 i = 0; i < streams_; ++i)
            {
                dma_->streams[i] = {};
            }
            dma_->query = {little(u32{info}), 0, little(streams_), little(u32{sizeof(Stream)})};
            q.describe(head, dma_->query, vio::descriptor_next);
            q.describe(head + 1, status, vio::descriptor_next | vio::descriptor_write);
            const u32 size = streams_ * sizeof(Stream);
            q.describe(head + 2, dma_->streams, vio::descriptor_write, size);
            bytes += size;
        }
        else
        {
            dma_->request = {
                little(static_cast<u32>(code)),
                little(stream_),
                little(audio::period_bytes * audio::periods),
                little(audio::period_bytes),
                little(features_),
                2,
                s16,
                hz48000,
                0
            };
            q.describe(head, dma_->request, vio::descriptor_next, code == parameters ? sizeof(Parameters) : 8);
            q.describe(head + 1, status, vio::descriptor_write);
        }
        q.publish(head);
        if (!bus_.notify(control))
        {
            return false;
        }
        if (!detail::poll_until(
                {"sound clock regressed", "sound command timed out"},
                [&] { return q.ready() != 0 || !healthy(); },
                clock,
                now.value(),
                timeout
            ))
        {
            return false;
        }
        return healthy() && q.take(bytes, [](u16) { return true; }) && !q.pending() && little(status) == success;
    }

    bool recycle()
    {
        auto& q = queue_[events];
        u16 heads[queue_size];
        u16 count = 0;
        if (!q.take(
                sizeof(Event),
                [&](u16 head)
                {
                    const auto& event = dma_->event[head];
                    const auto code = little(event.code);
                    const auto id = little(event.data);
                    if (code == 0x1000 || code == 0x1001)
                    {
                        if (id >= jacks_)
                        {
                            return false;
                        }
                    }
                    else if (code != xrun || id >= streams_)
                    {
                        return false;
                    }
                    else if (id == stream_ && state_ == State::running)
                    {
                        underrun_ = true;
                        position_.flags |= audio::position_underrun;
                    }
                    heads[count++] = head;
                    return true;
                }
            ))
        {
            return false;
        }
        // Keep returned heads out of circulation for a full event batch.
        for (u16 i = 0; i < count; ++i)
        {
            const auto head = spare_[next_spare_];
            spare_[next_spare_] = heads[i];
            next_spare_ = (next_spare_ + 1) % event_depth;
            dma_->event[head] = {};
            q.describe(head, dma_->event[head], vio::descriptor_write);
            q.publish(head);
        }
        return !count || bus_.notify(events);
    }

    bool harvest(bool discard, bool stopping = false)
    {
        auto& q = queue_[tx];
        if (!q.pending())
        {
            return !q.ready();
        }
        auto now = ok::arch::monotonic_nanoseconds();
        if (!now
            || !q.take(
                sizeof(Response),
                [&](u16 head)
                {
                    const u16 index = head / 3 % audio::periods;
                    auto& slot = slots_[index];
                    const auto& result = dma_->periods[index].result[head / 3 / audio::periods];
                    if (little(result.status) != success || (!discard && state_ != State::running))
                    {
                        return false;
                    }
                    if (!discard)
                    {
                        results_[(first_ + completed_) % audio::periods] =
                            {slot.token, audio::period_frames, audio::Outcome::consumed};
                        ++completed_;
                        position_.completed += audio::period_frames;
                        position_.timestamp_ns = now.value();
                        const auto bytes = little(result.latency);
                        position_.latency_frames = bytes % 4 ? ~u32{} : bytes / 4;
                    }
                    slot = {};
                    return true;
                }
            ))
        {
            return false;
        }
        if (!discard && state_ == State::running && q.pending())
        {
            auto oldest = now.value();
            for (const auto& slot : slots_)
            {
                if (slot.token.serial)
                {
                    if (slot.since > now.value() || now.value() - slot.since >= timeout)
                    {
                        return false;
                    }
                    if (slot.since < oldest)
                    {
                        oldest = slot.since;
                    }
                }
            }
            if (!stopping)
            {
                arm(oldest, now.value());
            }
        }
        else if (!q.pending())
        {
            cancel();
        }
        return true;
    }

    static void post()
    {
        ok::interrupt::post_event(ok::interrupt::EventSource::audio);
    }

    static void interrupt(void* context, ok::interrupt::IrqLine)
    {
        auto& device = *static_cast<Playback*>(context);
        const auto pending = device.bus_.acknowledge();
        if (pending & 1)
        {
            increment(device.queue_irq_);
        }
        if (pending)
        {
            post();
        }
    }

    // Each counter has one serialized writer. Use word loads and stores on every profile.
    static void increment(std::atomic<u32>& counter)
    {
        counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }

    void report_activity(u32 irq, u32 tick) const
    {
        ok::FixedString<96> report;
        auto number = [&](u32 value)
        {
            char digits[10];
            usize i = sizeof(digits);
            do
            {
                digits[--i] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value);
            report.append({digits + i, sizeof(digits) - i});
        };
        report.append("queue_irq=");
        number(start_irq_);
        report.append(':');
        number(irq);
        report.append(" watchdog=");
        number(tick - start_tick_);
        report.append(" recovered=");
        number(recovered_);
        ok::native_module_log(owner_, report.view());
    }

    void bind()
    {
        if (detail::polling_selected || !ok::interrupt::platform_irqs_started())
        {
            return;
        }
        auto line = bus_.interrupt_line();
        if (!line || !ok::interrupt::bind_device_irq(irq_, line.value().line, line.value().trigger))
        {
            return;
        }
        // Correlate service posts with the controller's per-line counters.
        char report[] = "irq=00000";
        usize end = sizeof(report) - 1;
        for (u32 id = irq_.line(); id; id /= 10)
        {
            report[--end] = static_cast<char>('0' + id % 10);
        }
        ok::native_module_log(owner_, report);
        ok::interrupt::drive_events(ok::interrupt::EventSource::audio);
        bus_.enable_interrupts();
        queue_[events].enable_interrupts();
        queue_[tx].enable_interrupts();
        if (queue_[events].ready() || queue_[tx].ready() || !healthy())
        {
            post();
        }
    }

    // A silent device raises no line. The callback never touches DMA.
    void arm(u64 since, u64 now)
    {
        if (irq_.bound())
        {
            // Check within the refill budget without extending the oldest head's deadline.
            constexpr u64 interval = 30'000'000;
            const u64 remaining = timeout - (now - since);
            const u64 delay = remaining < interval ? remaining : interval;
            ok::native_module_timer_arm(owner_, watchdog_, now > ~u64{} - delay ? ~u64{} : now + delay);
        }
    }

    void cancel()
    {
        if (irq_.bound())
        {
            ok::native_module_timer_cancel(watchdog_);
        }
    }

    Bus bus_{};
    ok::NativeModuleContext owner_{};
    ok::DmaCoherentBuffer allocation_{};
    Buffers* dma_{};
    SplitQueue queue_[queues]{};
    State state_{};
    u32 jacks_{}, streams_{}, stream_{}, features_{};
    u16 next_control_{}, next_spare_{}, spare_[event_depth]{}, tx_bank_[audio::periods]{};
    u64 epoch_{};
    Slot slots_[audio::periods]{};
    audio::Completion results_[audio::periods]{};
    u32 first_{}, completed_{};
    audio::Position position_{0, 0, 0, 0, ~u32{}};
    ok::interrupt::DeviceIrq<ok::interrupt::DeviceWait::audio> irq_{*this, interrupt};
    std::atomic<u32> queue_irq_{}, ticks_{};
    u32 start_irq_{}, last_irq_{}, start_tick_{}, last_tick_{}, recovered_{};
    ok::KernelTimer watchdog_{
        [](ok::KernelTimer* timer)
        {
            increment(*static_cast<std::atomic<u32>*>(timer->data));
            post();
        },
        &ticks_
    };
    bool claimed_{}, mapped_{}, underrun_{}, missed_{};
};

// The module owns the device even if attachment never runs.
template <auto& Device>
Status load_module(const ok::NativeModuleContext& context)
{
    auto shutdown = [](ok::ModuleShutdownPhase phase) -> Status
    {
        switch (phase)
        {
            case ok::ModuleShutdownPhase::capability:
            case ok::ModuleShutdownPhase::preflight:
                return {};
            case ok::ModuleShutdownPhase::stop:
                return Device.reset();
        }
        return Status::unsupported();
    };
    if (auto status = ok::native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
    return Device.load(context);
}
} // namespace os::drivers::sound
