#include <ok/arch/clock.hpp>
#include "../module_lifecycle.hpp"
#include "../pci/pci.hpp"
#include "../virtio/io.hpp"
#include "../virtio/poll.hpp"
#include "controls.hpp"
#include "hda_codec.hpp"
#include "hda_progress.hpp"

#include <new>

namespace os::drivers::hda
{
using namespace ok;
using virtio::little;

struct alignas(128) StreamMemory
{
    struct Descriptor
    {
        u64 buffer;
        u32 length, flags;
    };

    Descriptor list[audio::periods]{};
    alignas(128) std::byte periods[audio::periods][audio::period_bytes]{};
};

struct alignas(128) Memory
{
    u32 corb[256]{};

    struct Response
    {
        u32 data, source;
    };

    Response rirb[256]{};
    StreamMemory streams[2]{};
};

class Controller final
    : public audio::PlaybackDevice
    , public sound::Controls
{
    template <class T>
    T read_reg(u32 offset) const
    {
        return virtio::read<T>(base_ + offset);
    }

    template <class T>
    void write(u32 offset, T value)
    {
        virtio::write<T>(base_ + offset, value);
    }

    template <class Check>
    bool wait(Check check, u64 limit = 50000000)
    {
        auto start = arch::monotonic_nanoseconds();
        if (!start)
        {
            return false;
        }
        detail::PollLimit deadline{start.value()};
        for (u32 i = 0; i < 1u << 22; ++i)
        {
            if (check())
            {
                return true;
            }
            auto now = arch::monotonic_nanoseconds();
            if (!now || deadline.expired(now.value()) || now.value() - start.value() >= limit)
            {
                return false;
            }
        }
        return false;
    }

    bool delay(u64 ns)
    {
        auto start = arch::monotonic_nanoseconds();
        return start
               && wait(
                   [&]
                   {
                       auto now = arch::monotonic_nanoseconds();
                       return now && now.value() - start.value() >= ns;
                   }
               );
    }

    bool link(bool on)
    {
        write(8, u32{on});
        return wait([&] { return (read_reg<u32>(8) & 1) == on; });
    }

    u64 dma(const void* ptr) const
    {
        return buffer_.bus + (reinterpret_cast<uptr>(ptr) - reinterpret_cast<uptr>(memory_));
    }

    void address(u32 reg, const void* ptr)
    {
        const auto bus = dma(ptr);
        write(reg, static_cast<u32>(bus));
        write(reg + 4, static_cast<u32>(bus >> 32));
    }

public:
    bool verb(u32 command, u32& value)
    {
        if (failed_)
        {
            return false;
        }

        memory_->corb[++wp_] = little(command);
        write(0x48, u16{wp_});
        if (!wait([&] { return static_cast<u8>(read_reg<u16>(0x58)) != rp_; }) || (read_reg<u8>(0x5d) & 4))
        {
            failed_ = true;
            return false;
        }
        ++rp_;
        virtio::barrier();
        const volatile auto& response = memory_->rirb[rp_];
        value = little(response.data);
        const auto extended = little(response.source);
        write(0x5d, u8{1});
        if (static_cast<u8>(read_reg<u16>(0x58)) != rp_ || (extended & 31) != (command >> 28))
        {
            failed_ = true;
        }
        return !failed_;
    }

    Status load(const NativeModuleContext& ctx)
    {
        owner_ = ctx;
        if (auto s = pci_.find_class(4, 3, 0, 0); !s)
        {
            return s;
        }
        if (auto s = arch::initialize_clock(); !s)
        {
            return s;
        }
        return start_driver<StartupCharge::provisional>(
            ctx,
            [&]() -> Status
            {
                if (auto s = pci_.configure_bars(
                        [&]() -> Status
                        {
                            if (pci_.bar_size(0) < 0x400 || !pci_.bar(0))
                            {
                                return Status::unsupported();
                            }
                            base_ = pci_.bar(0);
                            return {};
                        }
                    );
                    !s)
                {
                    return s;
                }
                const u16 caps = read_reg<u16>(0);
                const auto ins = (caps >> 8) & 15;
                if (caps == 65535 || !(caps >> 12) || !link(false) || !delay(100000) || !link(true) || !delay(1000000))
                {
                    return Status::io_error();
                }
                reg_[0] = 0x80 + ins * 32;
                reg_[1] = ins ? 0x80 : 0;
                auto mem = native_module_dma_allocate_coherent(
                    ctx,
                    sizeof(Memory),
                    native_module_dma_mask(caps & 1 ? 64 : 32)
                );
                if (!mem)
                {
                    return mem.status();
                }
                buffer_ = mem.value();
                memory_ = new (buffer_.cpu) Memory{};
                if (auto s = pci_.command(0x406); !s)
                {
                    return s;
                }
                // One outstanding solicited verb, no unsolicited responses.
                write(0x20, 0u);
                write(0x4c, u8{0});
                write(0x5c, u8{0});
                if (!wait([&] { return !(read_reg<u8>(0x4c) & 2) && !(read_reg<u8>(0x5c) & 2); }))
                {
                    return Status::io_error();
                }
                write(0x4e, u8{2});
                write(0x5e, u8{2});
                if ((read_reg<u8>(0x4e) & 3) != 2 || (read_reg<u8>(0x5e) & 3) != 2)
                {
                    return Status::unsupported();
                }
                address(0x40, memory_->corb);
                address(0x50, memory_->rirb);
                write(0x48, u16{0});
                write(0x4a, u16{0x8000});
                write(0x4a, u16{0});
                write(0x58, u16{0x8000});
                write(0x5a, u16{1});
                // Some controllers stop reading commands after RINTCNT responses until
                // the response flag is cleared, and raise it only with this enable.
                // INTCTL stays zero, so no interrupt leaves the function.
                write(0x5c, u8{3});
                write(0x4c, u8{2});
                const auto codecs = read_reg<u16>(14);
                for (u8 i = 0; i < 15; ++i)
                {
                    if (!(codecs & (1u << i)) || !codec_.probe(i))
                    {
                        continue;
                    }
                    if (auto s = native_module_publish_device(
                            ctx,
                            ModuleDeviceClass::audio,
                            "intel-hda0",
                            audio::playback_interface,
                            static_cast<audio::PlaybackDevice*>(this)
                        );
                        !s)
                    {
                        return s;
                    }
                    published_ = true;
                    return native_module_publish_device(
                        ctx,
                        ModuleDeviceClass::generic,
                        "hda-controls",
                        sound::controls_interface,
                        static_cast<sound::Controls*>(this)
                    );
                }
                return Status::not_found("no PCM codec route");
            },
            [&]
            {
                if (published_)
                {
                    native_module_withdraw_device(ctx, "intel-hda0");
                }
                return reset();
            }
        );
    }

    audio::Format capabilities() const override
    {
        return audio::playback_format;
    }

    Status configure(audio::Format f) override
    {
        if (!memory_ || prepared_ || f != capabilities() || !prepare(false))
        {
            return Status::invalid_argument();
        }
        prepared_ = true;
        position_ = {0, 0, 0, audio::periods, ~u32{}};
        return {};
    }

    Status submit(audio::Token token, std::span<const std::byte> pcm) override
    {
        auto& p = progress_[0];
        if (!prepared_ || !token.serial || pcm.size() != audio::period_bytes)
        {
            return Status::invalid_argument();
        }
        if (!position_.available)
        {
            return Status::would_block();
        }
        if (running_ && (!update(false) || p.partial >= p.queued * audio::period_bytes))
        {
            return Status::broken_pipe();
        }
        const auto n = (p.index + p.queued) % audio::periods;
        for (usize i = 0; i < pcm.size(); ++i)
        {
            memory_->streams[0].periods[n][i] = pcm[i];
        }
        virtio::barrier();
        tokens_[n] = token;
        ++p.queued;
        --position_.available;
        position_.submitted += audio::period_frames;
        return {};
    }

    Status start() override
    {
        if (!prepared_ || running_ || progress_[0].queued < audio::target || !run(false))
        {
            return Status::io_error();
        }
        running_ = true;
        return {};
    }

    Result<u32> reap(std::span<audio::Completion> out) override
    {
        if (!running_)
        {
            return u32{};
        }
        if (!update(false))
        {
            return Status::io_error();
        }
        auto& p = progress_[0];
        if (p.last >= sense_at_)
        {
            sense_at_ = p.last + 100000000;
            if (!codec_.refresh())
            {
                return Status::io_error();
            }
        }
        u32 n = 0;
        while (n < out.size() && p.queued && p.partial >= audio::period_bytes)
        {
            out[n++] = {tokens_[p.index], audio::period_frames, audio::Outcome::consumed};
            p.partial -= audio::period_bytes;
            for (auto& byte : memory_->streams[0].periods[p.index])
            {
                byte = {};
            }
            p.index = (p.index + 1) % audio::periods;
            --p.queued;
            ++position_.available;
            position_.completed += audio::period_frames;
        }
        return n;
    }

    audio::Position position() const override
    {
        return position_;
    }

    Status stop(bool discard) override
    {
        if (!prepared_ || (!discard && progress_[0].queued))
        {
            return Status::invalid_argument();
        }
        if (!halt(false) || !codec_.route(false, 0))
        {
            return Status::io_error();
        }
        if (running_ && progress_[0].queued)
        {
            position_.flags = audio::position_uncertain;
        }
        running_ = prepared_ = false;
        return {};
    }

    Status capture(bool enable) override
    {
        if (!memory_ || !reg_[1])
        {
            return Status::no_device();
        }
        if (enable == capture_)
        {
            return {};
        }
        if (enable)
        {
            if (!prepare(true) || !run(true))
            {
                if (!halt(true))
                {
                    static_cast<void>(reset());
                    return Status::io_error();
                }
                static_cast<void>(codec_.route(true, 0));
                return Status::io_error();
            }
        }
        else if (!halt(true) || !codec_.route(true, 0))
        {
            return Status::io_error();
        }
        capture_ = enable;
        return {};
    }

    Result<usize> read(std::span<std::byte> out) override
    {
        if (!capture_ || !update(true))
        {
            return Status::io_error();
        }
        auto& p = progress_[1];
        if (p.last >= input_sense_at_)
        {
            input_sense_at_ = p.last + 100000000;
            if (!codec_.refresh(true))
            {
                return Status::io_error();
            }
        }
        if (p.partial >= cycle_bytes)
        {
            return Status::overflow();
        }
        if (out.size() < audio::period_bytes)
        {
            return Status::invalid_argument();
        }
        if (p.partial < audio::period_bytes)
        {
            return Status::would_block();
        }
        for (usize i = 0; i < audio::period_bytes; ++i)
        {
            out[i] = memory_->streams[1].periods[p.index][i];
        }
        p.partial -= audio::period_bytes;
        p.index = (p.index + 1) % audio::periods;
        return usize{audio::period_bytes};
    }

    Status select(std::string_view name) override
    {
        if (!memory_ || !codec_.select(name))
        {
            return Status::unsupported();
        }
        sense_at_ = 0;
        return {};
    }

    Status volume(u8 percent, bool mute) override
    {
        return memory_ && codec_.volume(percent, mute) ? Status{} : Status::unsupported();
    }

    Status reset() override
    {
        if (base_)
        {
            if (!link(false))
            {
                static_cast<void>(pci_.disable_bus_master());
                return Status::io_error("HDA reset unconfirmed");
            }
            if (auto s = pci_.disable(); !s)
            {
                return s;
            }
            base_ = 0;
        }
        if (pci_.pending_window())
        {
            if (auto s = pci_.restore_window(); !s)
            {
                return s;
            }
        }
        if (memory_)
        {
            if (auto s = native_module_dma_free_coherent(buffer_); !s)
            {
                return s;
            }
            memory_ = nullptr;
        }
        prepared_ = running_ = capture_ = false;
        return {};
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
        if (phase == ModuleShutdownPhase::stop)
        {
            return reset();
        }
        if (!base_ || !memory_ || failed_ || !(read_reg<u32>(8) & 1))
        {
            return Status::unsupported();
        }
        if (phase == ModuleShutdownPhase::preflight
            && ((pci_.config32(4) & 0x406) != 0x406 || pci_.config32(8) >> 8 != 0x040300))
        {
            return Status::unsupported();
        }
        return {};
    }

    Status unload()
    {
        if (auto s = reset(); !s)
        {
            return s;
        }
        if (auto s = native_module_withdraw_device(owner_, "hda-controls"); !s)
        {
            return s;
        }
        return native_module_withdraw_device(owner_, "intel-hda0");
    }

private:
    bool halt(bool in)
    {
        write(reg_[in], u8{0});
        return wait([&] { return !(read_reg<u8>(reg_[in]) & 2); });
    }

    bool prepare(bool in)
    {
        auto reg = reg_[in];
        if (!halt(in))
        {
            return false;
        }
        write(reg, u8{1});
        if (!wait([&] { return read_reg<u8>(reg) & 1; }))
        {
            return false;
        }
        write(reg, u8{0});
        if (!wait([&] { return !(read_reg<u8>(reg) & 1); }))
        {
            return false;
        }
        auto& region = memory_->streams[in];
        for (u32 i = 0; i < audio::periods; ++i)
        {
            for (auto& b : region.periods[i])
            {
                b = {};
            }
            region.list[i] = {little(dma(region.periods[i])), little(audio::period_bytes), 0};
        }
        progress_[in] = {};
        write(reg + 3, u8{28});
        write(reg + 2, static_cast<u8>(in ? 32 : 16));
        write(reg + 8, cycle_bytes);
        write(reg + 12, u16{audio::periods - 1});
        write(reg + 18, u16{0x11});
        address(reg + 24, region.list);
        return codec_.route(in, in ? 2 : 1);
    }

    bool run(bool in)
    {
        auto now = arch::monotonic_nanoseconds();
        if (!now)
        {
            return false;
        }
        progress_[in].last = progress_[in].moved = now.value();
        write(reg_[in], u8{2});
        return wait([&] { return read_reg<u8>(reg_[in]) & 2; });
    }

    bool update(bool in)
    {
        auto now = arch::monotonic_nanoseconds();
        return now && !(read_reg<u8>(reg_[in] + 3) & 24)
               && progress_[in].advance(read_reg<u32>(reg_[in] + 4), now.value());
    }

    pci::Function pci_{};
    NativeModuleContext owner_{};
    uptr base_{};
    DmaCoherentBuffer buffer_{};
    Memory* memory_{};
    Codec<Controller> codec_{*this};
    audio::Token tokens_[audio::periods]{};
    audio::Position position_{};
    Progress progress_[2]{};
    u64 sense_at_{}, input_sense_at_{};
    u32 reg_[2]{};
    u8 wp_{}, rp_{};
    bool running_{}, prepared_{}, capture_{}, failed_{}, published_{};
};

Controller controller;

Status shutdown(ModuleShutdownPhase phase)
{
    return controller.shutdown(phase);
}

Status init(NativeModuleContext& ctx)
{
    return DriverModule<shutdown>::load(ctx, [&] { return controller.load(ctx); });
}

Status exit(NativeModuleContext&)
{
    return controller.unload();
}
} // namespace os::drivers::hda

OK_NATIVE_MODULE("intel-hda", "1", os::drivers::hda::init, os::drivers::hda::exit);
