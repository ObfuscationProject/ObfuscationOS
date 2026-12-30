#pragma once

#include "recovery_geometry.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <span>

namespace os::boot::raw
{
// This gate protects only this file's scratch space, read-modify-write
// and dirty flag. No device owner or parked filesystem needs it to finish.
// The supplied device waits per request, never restarting a completed chunk.
template <class Gate, class Status>
class Transfer final
{
public:
    bool dirty() const
    {
        return dirty_.load();
    }

    Status flush(auto flush_device, bool only_dirty)
    {
        const typename Gate::Guard guard(gate_);
        if (!guard.status())
        {
            return guard.status();
        }
        if (only_dirty && !dirty())
        {
            return {};
        }
        auto status = flush_device();
        if (status)
        {
            dirty_ = false;
        }
        return status;
    }

    // The medium is gone, and what it had not stored went with it.
    void forget()
    {
        dirty_ = false;
    }

    Status read(auto&& device, std::size_t offset, std::span<std::byte> data)
    {
        const typename Gate::Guard guard(gate_);
        if (!guard.status())
        {
            return guard.status();
        }
        const auto first = offset / sector;
        const auto last = end_sector(offset, data.size());
        auto window = std::span(scratch_).first(static_cast<std::size_t>((last - first) * sector));
        if (auto status = device.read_blocks(first, window); !status)
        {
            return status;
        }
        for (std::size_t i = 0; i < data.size(); ++i)
        {
            data[i] = window[offset % sector + i];
        }
        return {};
    }

    Status write(auto&& device, std::size_t offset, std::span<const std::byte> data)
    {
        const typename Gate::Guard guard(gate_);
        if (!guard.status())
        {
            return guard.status();
        }
        while (!data.empty())
        {
            const unsigned long long first = offset / sector;
            const auto skip = static_cast<std::size_t>(offset - first * sector);
            std::size_t take = scratch_.size() - skip;
            if (take > data.size())
            {
                take = data.size();
            }
            const unsigned long long last = end_sector(offset, take);
            auto window = std::span<std::byte>(scratch_).first(static_cast<std::size_t>((last - first) * sector));
            // Read the partial edge sectors before patching them.
            if (skip)
            {
                if (auto status = device.read_blocks(first, window.first(sector)); !status)
                {
                    return status;
                }
            }
            if ((skip + take) % sector && !(skip && last - first == 1))
            {
                if (auto status = device.read_blocks(last - 1, window.last(sector)); !status)
                {
                    return status;
                }
            }
            for (std::size_t i = 0; i < take; ++i)
            {
                window[skip + i] = data[i];
            }
            dirty_ = true;
            if (auto status = device.write_blocks(first, window); !status)
            {
                return status;
            }
            offset += take;
            data = data.subspan(take);
        }
        return {};
    }

private:
    static constexpr std::size_t sector = sector_size;
    Gate gate_{};
    // The final shutdown check cannot wait for a device.
    std::atomic<bool> dirty_{};
    std::array<std::byte, 4096 + 2 * sector> scratch_{};
};
} // namespace os::boot::raw
