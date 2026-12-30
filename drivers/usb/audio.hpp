#pragma once

#include "../audio/controls.hpp"
#include "../virtio/io.hpp"
#include "configuration.hpp"

namespace os::drivers::usb
{
namespace audio = ok::audio;
using ok::Status;
using ok::u64;

// Up to six periods at one packet per microframe. Coherent storage is
// separate from tokens and ownership, which never come from the controller.
struct IsoRing
{
    struct Entry
    {
        u64 address;
        u32 size, control;
    };

    alignas(4096) Entry ring[1024]{};
    alignas(4096) u8 pcm[32768]{};
};

struct Stream
{
    usize index{};
    u64 generation{};
    Interface format{};
    Endpoint ep{};
    u8 frames{}, stride_shift{};

    bool parse(usize slot, const DeviceInfo& info, const Interface& f)
    {
        if (f.kind != 1 || f.subclass != 2 || !f.alternate || !f.format || !f.pcm
            || (f.channels != 1 && f.channels != 2) || (f.protocol == 0x20 ? !f.clock : f.protocol != 0 || !f.rate))
        {
            return false;
        }
        for (usize i = 0; i < f.count; ++i)
        {
            auto e = f.endpoints[i];
            if ((e.attributes & 3) != 1 || (e.attributes & 0x30) || !e.interval
                || e.interval > (info.speed == Speed::full ? 1 : 4))
            {
                continue;
            }
            const auto samples = info.speed == Speed::full ? 48 : 6 << (e.interval - 1);
            const auto shift = info.speed == Speed::full ? 8 : 4 + e.interval;
            if (e.packet < samples * f.channels * 2 || e.packet > (1u << shift))
            {
                continue;
            }
            *this = {slot, info.generation, f, e, static_cast<u8>(samples), static_cast<u8>(shift)};
            return true;
        }
        return false;
    }
};

template <class Bus>
class Sound final
    : public audio::PlaybackDevice
    , public sound::Controls
{
    struct Channel
    {
        Stream stream{};
        IsoRing* dma{};
        u64 base{};
        u32 next{}, cycle{1}, head{}, pending{}, ready{};
        u8 slot{};
        bool lost{};

        usize capacity() const
        {
            return 32768u >> stream.stride_shift;
        }
    };

public:
    explicit Sound(Bus& bus)
        : bus_(bus)
    {
    }

    void offer(usize slot, const DeviceInfo& info, const Interface& f)
    {
        Stream s;
        if (s.parse(slot, info, f))
        {
            offers_[slot][s.ep.in()] = s;
        }
    }

    bool bind(audio::PlaybackDevice* fallback)
    {
        fallback_ = fallback;
        return fallback || choice(false);
    }

    void removed(u64 generation)
    {
        for (auto& c : channels_)
        {
            if (c.stream.generation == generation)
            {
                c.lost = true;
            }
        }
        for (auto& pair : offers_)
        {
            for (auto& offer : pair)
            {
                if (offer.generation == generation)
                {
                    offer = {};
                }
            }
        }
    }

    void released(u64 generation)
    {
        for (auto& c : channels_)
        {
            if (c.stream.generation == generation)
            {
                c.dma = nullptr;
            }
        }
    }

    audio::Format capabilities() const override
    {
        return audio::playback_format;
    }

    Status select(std::string_view name) override
    {
        Guard lock(bus_);
        if (!lock || active_)
        {
            return Status::busy();
        }
        if (name != "auto" && name != "usb" && name != "internal")
        {
            return Status::invalid_argument();
        }
        if ((name == "internal" && !fallback_) || (name == "usb" && !choice(false)))
        {
            return Status::no_device();
        }
        prefer_internal_ = name == "internal";
        return {};
    }

    Status configure(audio::Format format) override
    {
        Guard lock(bus_);
        if (!lock || active_ || format != capabilities())
        {
            return Status::invalid_argument();
        }
        delegated_ = false;
        if (prefer_internal_ || !open(false))
        {
            if (!fallback_)
            {
                return Status::no_device();
            }
            if (auto status = fallback_->configure(format); !status)
            {
                return status;
            }
            delegated_ = true;
        }
        active_ = true;
        position_ = {0, 0, 0, audio::periods, ~u32{}};
        submitted_ = first_ = 0;
        return {};
    }

    Status submit(audio::Token token, std::span<const std::byte> pcm) override
    {
        if (delegated_)
        {
            return fallback_->submit(token, pcm);
        }
        Guard lock(bus_);
        if (!lock)
        {
            return Status::would_block();
        }
        if (!active_ || !token.serial || pcm.size() != audio::period_bytes)
        {
            return Status::invalid_argument();
        }
        auto& c = channels_[0];
        if (!live(c))
        {
            return Status::broken_pipe();
        }
        if (!position_.available)
        {
            return Status::would_block();
        }
        if (running_ && c.ready == submitted_)
        {
            return Status::broken_pipe();
        }
        tokens_[(first_ + submitted_++) % audio::periods] = token;
        for (usize i = 0; i < audio::period_frames; i += c.stream.frames)
        {
            queue(c, pcm.data() + 4 * i, i + c.stream.frames == audio::period_frames);
        }
        --position_.available;
        position_.submitted += audio::period_frames;
        if (running_)
        {
            bus_.kick(c.slot, c.stream.ep.dci());
        }
        return {};
    }

    Status start() override
    {
        if (delegated_)
        {
            return fallback_->start();
        }
        Guard lock(bus_);
        auto& c = channels_[0];
        if (!lock || running_ || !active_ || !live(c) || submitted_ < audio::target)
        {
            return Status::invalid_argument();
        }
        running_ = true;
        bus_.kick(c.slot, c.stream.ep.dci());
        return {};
    }

    ok::Result<u32> reap(std::span<audio::Completion> out) override
    {
        if (delegated_)
        {
            return fallback_->reap(out);
        }
        Guard lock(bus_);
        u32 n = 0;
        if (!lock || !running_)
        {
            return n;
        }
        bus_.poll_sound();
        auto& c = channels_[0];
        while (c.ready && n < out.size() && submitted_)
        {
            out[n++] = {tokens_[first_], audio::period_frames, audio::Outcome::consumed};
            first_ = (first_ + 1) % audio::periods;
            --submitted_;
            --c.ready;
            position_.completed += audio::period_frames;
            ++position_.available;
        }
        if (!live(c) && submitted_ && n < out.size())
        {
            out[n++] = {{tokens_[first_].epoch, 0}, 0, audio::Outcome::missed_refill};
        }
        return n;
    }

    audio::Position position() const override
    {
        return delegated_ ? fallback_->position() : position_;
    }

    Status stop(bool discard) override
    {
        Guard lock(bus_);
        if (!lock || !active_)
        {
            return Status::busy();
        }
        if (delegated_)
        {
            if (auto status = fallback_->stop(discard); !status)
            {
                return status;
            }
        }
        else
        {
            if (!discard && submitted_)
            {
                return Status::busy();
            }
            if (running_ && submitted_)
            {
                position_.flags |= audio::position_uncertain;
            }
            close(false);
        }
        active_ = running_ = false;
        return {};
    }

    Status reset() override
    {
        if (active_)
        {
            if (auto s = stop(true); !s)
            {
                return s;
            }
        }
        if (auto s = capture(false); !s)
        {
            return s;
        }
        return fallback_ ? fallback_->reset() : Status{};
    }

    Status capture(bool enable) override
    {
        Guard lock(bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (!enable)
        {
            close(true);
            return {};
        }
        if (!open(true))
        {
            return Status::no_device();
        }
        auto& c = channels_[1];
        for (unsigned i = 0; i < 64; ++i)
        {
            queue(c, nullptr, true);
        }
        bus_.kick(c.slot, c.stream.ep.dci());
        return {};
    }

    ok::Result<usize> read(std::span<std::byte> out) override
    {
        Guard lock(bus_);
        if (!lock)
        {
            return Status::would_block();
        }
        auto& c = channels_[1];
        if (!live(c))
        {
            return Status::no_device();
        }
        bus_.poll_sound();
        if (!live(c))
        {
            return Status::io_error();
        }
        usize moved = 0;
        while (c.ready && moved < out.size())
        {
            const auto len = lengths_[c.head % 64];
            if (len * 2 / c.stream.format.channels > out.size() - moved)
            {
                break;
            }
            const auto* src = c.dma->pcm + ((c.head % c.capacity()) << c.stream.stride_shift);
            for (usize i = 0; i < len; i += 2 * c.stream.format.channels)
            {
                for (usize j = 0; j < 4; ++j)
                {
                    out[moved++] = std::byte{src[i + j % (2 * c.stream.format.channels)]};
                }
            }
            ++c.head;
            --c.ready;
            queue(c, nullptr, true);
        }
        if (moved)
        {
            bus_.kick(c.slot, c.stream.ep.dci());
        }
        return moved;
    }

    Status volume(u8, bool) override
    {
        return Status::unsupported();
    }

    bool event(u8 slot, u8 dci, u64 trb, u32 status)
    {
        for (auto& c : channels_)
        {
            if (!c.dma || c.slot != slot || c.stream.ep.dci() != dci)
            {
                continue;
            }
            const auto in = c.stream.ep.in();
            const u32 packets = in ? 1 : audio::period_frames / c.stream.frames;
            const auto expected = (c.head + (in ? c.ready : 0) + packets - 1) % 1023;
            const auto residue = status & 0xffffff;
            if (c.lost || c.pending < packets || trb != c.base + expected * 16
                || (status >> 24 != 1 && (!in || status >> 24 != 13)) || residue > c.stream.ep.packet
                || (!in && residue) || (in && (c.stream.ep.packet - residue) % (2 * c.stream.format.channels)))
            {
                c.lost = true;
                return true;
            }
            if (in)
            {
                lengths_[(c.head + c.ready) % 64] = c.stream.ep.packet - residue;
            }
            else
            {
                c.head += packets;
            }
            ++c.ready;
            c.pending -= packets;
            return true;
        }
        return false;
    }

private:
    void queue(Channel& c, const std::byte* pcm, bool notify)
    {
        auto& ring = *c.dma;
        const auto& s = c.stream;
        const auto offset = (c.next % c.capacity()) << s.stride_shift;
        const auto length = pcm ? s.frames * 2 * s.format.channels : s.ep.packet;
        if (pcm)
        {
            for (int i = 0; i < length; ++i)
            {
                ring.pcm[offset + i] = static_cast<u8>(pcm[s.format.channels == 2 ? i : i / 2 * 4 + i % 2]);
            }
        }
        auto& trb = ring.ring[c.next % 1023];
        trb.address = virtio::little(bus_.address(ring.pcm + offset));
        trb.size = virtio::little(static_cast<u32>(length));
        virtio::barrier();
        trb.control = virtio::little((5u << 10) | (1u << 31) | (notify ? 32 : 0) | c.cycle);
        ++c.pending;
        if (++c.next % 1023 == 0)
        {
            auto& link = ring.ring[1023];
            link.address = virtio::little(c.base);
            virtio::barrier();
            link.control = virtio::little((6u << 10) | 2 | c.cycle);
            c.cycle ^= 1;
        }
    }

    bool live(const Channel& c) const
    {
        return c.dma && !c.lost && bus_.attached(c.stream.index, c.stream.generation);
    }

    Stream* choice(bool in)
    {
        Stream* best = nullptr;
        for (auto& pair : offers_)
        {
            if (pair[in].generation && (!best || best->generation < pair[in].generation))
            {
                best = &pair[in];
            }
        }
        return best;
    }

    bool open(bool in)
    {
        auto& c = channels_[in];
        auto* s = choice(in);
        if (!s || c.dma)
        {
            return false;
        }
        c = {};
        c.stream = *s;
        auto* ring = bus_.open_stream(c.stream, c.slot);
        if (!ring)
        {
            return false;
        }
        c.dma = ring;
        c.base = bus_.address(ring->ring);
        return true;
    }

    void close(bool in)
    {
        auto& c = channels_[in];
        if (!c.dma)
        {
            return;
        }
        if (bus_.close_stream(c.stream))
        {
            c = {};
        }
        else
        {
            c.lost = true;
        }
    }

    Bus& bus_;
    Stream offers_[max_devices][2]{};
    Channel channels_[2]{};
    u16 lengths_[64]{};
    audio::PlaybackDevice* fallback_{};
    audio::Position position_{};
    audio::Token tokens_[audio::periods]{};
    u32 first_{}, submitted_{};
    bool running_{}, active_{}, delegated_{}, prefer_internal_{};
};
} // namespace os::drivers::usb
