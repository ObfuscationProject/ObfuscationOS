#pragma once

#include <ok/driver/driver.hpp>
#include "../../drivers/storage/block_wait.hpp"

namespace os::boot::raw
{
// A synchronous view only. Keep the original device for identity, geometry
// and tagged I/O, where the caller must be able to reap its own tags.
struct Device
{
    ok::driver::BlockDevice& disk;

    ok::Status read_blocks(ok::u64 first, std::span<std::byte> out) const
    {
        return drivers::wait_for_slot([&] { return disk.read_blocks(first, out); });
    }

    ok::Status write_blocks(ok::u64 first, std::span<const std::byte> in) const
    {
        return drivers::wait_for_slot([&] { return disk.write_blocks(first, in); });
    }

    ok::Status flush() const
    {
        return drivers::wait_for_slot([&] { return disk.flush(); });
    }
};
} // namespace os::boot::raw
