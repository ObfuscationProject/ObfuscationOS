#pragma once

#include <ok/arch/dma.hpp>
#include "../../virtio/io.hpp"
#include "cards.hpp"

#include <span>

namespace os::drivers::wired
{
using virtio::little;
constexpr usize rx_count = 32, tx_count = 16, tx_credit = 8, buffer_size = 2048, max_frame = 1514;
static_assert(tx_credit < tx_count); // Intel cannot distinguish a full ring from an empty one.

struct Descriptor
{
    volatile u32 words[4];

    u32 get(usize n) const
    {
        return little(words[n]);
    }

    void set(usize n, u32 value)
    {
        words[n] = little(value);
    }

    void address(usize n, u64 bus)
    {
        set(n, static_cast<u32>(bus));
        set(n + 1, static_cast<u32>(bus >> 32));
    }

    bool points_to(usize n, u64 bus) const
    {
        return get(n) == static_cast<u32>(bus) && get(n + 1) == bus >> 32;
    }
};

static_assert(sizeof(Descriptor) == 16);

struct alignas(256) Pool
{
    Descriptor rx[rx_count], tx[tx_count];
    std::byte input[rx_count][buffer_size], output[tx_count][buffer_size];
};

static_assert(offsetof(Pool, tx) % 256 == 0 && offsetof(Pool, input) % 256 == 0);

struct Statistics
{
    u64 transmitted{}, received{}, tx_bytes{}, rx_bytes{}, tx_errors{}, rx_errors{}, discarded{}, resets{},
        link_changes{};
};

enum class Completion
{
    pending,
    done,
    error,
    corrupt
};

template <Family family, auto fence = arch::dma_barrier>
class Rings
{
    static constexpr bool rtl = family == Family::rtl8168;
    static constexpr bool advanced = family == Family::igb;
    static constexpr u32 own = 1u << 31, end = 1u << 30, whole = 3u << 28;
    static constexpr u32 dd = 1, eop = 2;

public:
    static bool fits(const memory::DmaCoherentBuffer& dma, u64 mask)
    {
        return dma.cpu && !(reinterpret_cast<uptr>(dma.cpu) % alignof(Pool)) && !(dma.bus % alignof(Pool))
               && dma.size >= sizeof(Pool) && dma.bus <= mask && sizeof(Pool) - 1 <= mask - dma.bus;
    }

    // Called only with DMA stopped. The device never supplies an index or a CPU pointer.
    void initialize(Pool& pool, u64 bus)
    {
        pool_ = &pool;
        bus_ = bus;
        head_ = tail_ = pending_ = next_ = 0;
        fragment_ = false;
        for (usize i = 0; i < tx_count; ++i)
        {
            auto& d = pool.tx[i];
            for (auto& word : d.words)
            {
                word = 0;
            }
            if constexpr (rtl)
            {
                d.set(0, i == tx_count - 1 ? end : 0);
            }
        }
        for (usize i = 0; i < rx_count; ++i)
        {
            post(i);
        }
        fence();
    }

    usize pending() const
    {
        return pending_;
    }

    usize credit() const
    {
        return tx_credit - pending_;
    }

    template <class Device>
    Status submit(Device& device, std::span<const std::byte> frame)
    {
        if (frame.size() < 14 || frame.size() > max_frame)
        {
            return Status::invalid_argument();
        }
        if (!credit())
        {
            return Status::would_block();
        }
        const auto i = tail_;
        auto& d = pool_->tx[i];
        auto& data = pool_->output[i];
        for (usize j = 0; j < frame.size(); ++j)
        {
            data[j] = frame[j];
        }
        const auto length = static_cast<u32>(frame.size());
        lengths_[i] = length;
        const auto bus = output(i);
        if constexpr (rtl)
        {
            d.address(2, bus);
            d.set(1, 0);
            fence(); // OWN makes both the buffer and descriptor visible.
            d.set(0, own | whole | (i == tx_count - 1 ? end : 0) | length);
        }
        else
        {
            d.address(0, bus);
            // EOP, IFCS and RS. Advanced data descriptors also need DEXT, DTYP and PAYLEN.
            d.set(2, length | (advanced ? 0x2b300000u : 0x0b000000u));
            d.set(3, advanced ? length << 14 : 0);
        }
        tail_ = (i + 1) % tx_count;
        ++pending_;
        fence();
        device.kick(static_cast<u32>(tail_));
        return {};
    }

    Completion completion(usize offset) const
    {
        if (offset >= pending_)
        {
            return Completion::pending;
        }
        const usize i = (head_ + offset) % tx_count;
        const auto& d = pool_->tx[i];
        const auto status = d.get(rtl ? 0 : 3);
        if (rtl ? (status & own) != 0 : !(status & dd))
        {
            return Completion::pending;
        }
        fence(); // No reuse before completion, even on a different CPU.
        if constexpr (advanced)
        {
            // The advanced writeback overlays the address, the length and the error bits.
            return Completion::done;
        }
        if (!d.points_to(rtl ? 2 : 0, output(i)))
        {
            return Completion::corrupt;
        }
        if constexpr (rtl)
        {
            if ((status & end) != (i == tx_count - 1 ? end : 0))
            {
                return Completion::corrupt;
            }
        }
        else
        {
            if ((d.get(2) & 0xffff) != lengths_[i])
            {
                return Completion::corrupt;
            }
            if (status & 0xe)
            {
                return Completion::error;
            }
        }
        return Completion::done;
    }

    Result<usize> reap(usize budget, Statistics& stats)
    {
        if (!budget || budget > tx_credit)
        {
            return Status::invalid_argument();
        }
        usize count = 0;
        while (count < budget && pending_)
        {
            auto state = completion(0);
            if (state == Completion::pending)
            {
                break;
            }
            if (state == Completion::corrupt)
            {
                return Status::fault("TX descriptor changed");
            }
            if (state == Completion::error)
            {
                ++stats.tx_errors;
            }
            else
            {
                ++stats.transmitted;
                stats.tx_bytes += lengths_[head_];
            }
            head_ = (head_ + 1) % tx_count;
            --pending_;
            ++count;
        }
        return count;
    }

    template <class Device>
    Result<usize> receive(Device& device, std::span<std::byte> frame, Statistics& stats)
    {
        for (usize scanned = 0; scanned < rx_count; ++scanned)
        {
            const usize i = next_;
            const auto& d = pool_->rx[i];
            const auto flags = d.get(rtl ? 0 : advanced ? 2 : 3);
            if (rtl ? (flags & own) != 0 : !(flags & dd))
            {
                return Status::not_found();
            }
            fence(); // DD/!OWN precedes length, other writeback fields and data.
            if constexpr (!advanced)
            {
                if (!d.points_to(rtl ? 2 : 0, input(i)))
                {
                    return Status::fault("RX address changed");
                }
            }
            if constexpr (rtl)
            {
                if ((flags & end) != (i == rx_count - 1 ? end : 0))
                {
                    return Status::fault("RX ring end changed");
                }
            }
            const auto length = rtl ? flags & 0x3fff : d.get(advanced ? 3 : 2) & 0xffff;
            const bool last = flags & (rtl ? 1u << 28 : eop);
            const bool error = flags & (rtl ? 0x00780000u : advanced ? 0x97000000u : 0x9700u);
            constexpr usize crc = rtl ? 4 : 0;
            const bool valid = last && !fragment_ && (!rtl || (flags & whole) == whole) && !error && length >= 14 + crc
                               && length <= max_frame + crc;
            if (valid)
            {
                if (frame.size() < length - crc)
                {
                    return Status::overflow();
                }
                for (usize j = 0; j < length - crc; ++j)
                {
                    frame[j] = pool_->input[i][j];
                }
                ++stats.received;
                stats.rx_bytes += length - crc;
            }
            else
            {
                ++stats.rx_errors;
            }
            fragment_ = !last;
            fence(); // Finish the copy before returning this buffer.
            post(i);
            next_ = (i + 1) % rx_count;
            fence();
            device.release(static_cast<u32>(i));
            if (valid)
            {
                return usize{length - crc};
            }
        }
        return Status::not_found();
    }

private:
    u64 output(usize i) const
    {
        return bus_ + offsetof(Pool, output) + i * buffer_size;
    }

    u64 input(usize i) const
    {
        return bus_ + offsetof(Pool, input) + i * buffer_size;
    }

    void post(usize i)
    {
        auto& d = pool_->rx[i];
        if constexpr (rtl)
        {
            d.address(2, input(i));
            d.set(1, 0);
            fence();
            d.set(0, own | (i == rx_count - 1 ? end : 0) | buffer_size);
        }
        else
        {
            // The advanced writeback overlays both read addresses.
            d.address(0, input(i));
            d.set(2, 0);
            d.set(3, 0);
        }
    }

    Pool* pool_{};
    u64 bus_{};
    usize head_{}, tail_{}, pending_{}, next_{};
    u32 lengths_[tx_count]{};
    bool fragment_{};
};
} // namespace os::drivers::wired
