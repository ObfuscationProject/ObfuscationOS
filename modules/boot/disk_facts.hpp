#pragma once
#include "../../apps/disks/device.h"
#include "driver_modules.hpp"
#include "partitions.hpp"

namespace os::boot::media
{
using namespace ok;
static_assert(sizeof(media_info) <= 4096);
static_assert(DISK_MAX == disks.entries.size());

inline void describe(const drivers::Disk& disk, media_info& info, bool system)
{
    info = {};
    auto geometry = disk.device->geometry();
    info.sectors = geometry.block_count;
    info.logical = disk.logical_bytes;
    info.flags = (system ? DISK_SYSTEM : 0) | (geometry.writable ? 0 : DISK_READONLY);
    info.errors = disk.device->io_stats().errors;
    __builtin_memcpy(info.name, disk.name.data(), disk.name.size());
    usize n = 0;
    for (char c : disk.model)
    {
        if (!c || n == sizeof(info.model) - 1)
        {
            break;
        }
        info.model[n++] = c >= 32 && c <= 126 ? c : '?';
    }
    while (n && info.model[n - 1] == ' ')
    {
        info.model[--n] = 0;
    }
    if (!n)
    {
        auto model = disk.source == "virtio" ? std::string_view("Virtio Block") : disk.source;
        if (model.size() < sizeof(info.model))
        {
            __builtin_memcpy(info.model, model.data(), model.size());
        }
    }
}

// Read the boot snapshot before any filesystem acquires the device.
inline Status inspect(const drivers::Disk& disk, media_info& info, bool system)
{
    describe(disk, info, system);
    const raw::Device device{*disk.device};
    std::array<std::byte, 512> boot{};
    if (auto st = device.read_blocks(0, boot); !st)
    {
        return st;
    }
    Partitions parts;
    if (auto st = parts.read(disk, boot, nullptr, info.readonly); !st)
    {
        if (st.code() == StatusCode::unsupported)
        {
            info.flags |= DISK_BAD_TABLE;
        }
        return st;
    }
    const auto count = parts.count ? parts.count : 1;
    // A bad sector in one partition leaves the others usable.
    const auto fatal = [&](Status st) { return !st && !(parts.count && st.code() == StatusCode::io_error); };
    for (unsigned i = 0; i < count; i++)
    {
        auto e = parts.count ? parts.entries[i] : Extent{0, info.sectors, 0, 0};
        info.start[i] = e.first;
        info.length[i] = e.sectors;
        info.number[i] = static_cast<uint8_t>(e.number);
        info.available[i] = DISK_UNKNOWN;
        if (e.first)
        {
            if (auto st = device.read_blocks(e.first, boot); !st)
            {
                if (fatal(st))
                {
                    return st;
                }
                continue;
            }
        }
        auto* p = reinterpret_cast<const uint8_t*>(boot.data());
        if (disk_le16(p + 510) == 0xaa55 && !__builtin_memcmp(p + 3, "EXFAT   ", 8))
        {
            info.fs[i] = FS_EXFAT;
        }
        else if (disk_le16(p + 510) == 0xaa55 && !__builtin_memcmp(p + 82, "FAT32   ", 8))
        {
            info.fs[i] = FS_FAT32;
        }
        else if (e.sectors <= 2)
        {
            continue;
        }
        else if (auto st = device.read_blocks(e.first + 2, boot); !st)
        {
            if (fatal(st))
            {
                return st;
            }
        }
        else if (disk_le16(p + 56) == 0xef53)
        {
            info.fs[i] = FS_EXT4;
            if (disk_le32(p + 24) <= 6)
            {
                u64 free = u64{disk_le32(p + 12)} << (10 + disk_le32(p + 24));
                if (free / 512 <= e.sectors)
                {
                    info.available[i] = free;
                }
            }
        }
        else if (e.sectors > 64)
        {
            if (auto read = device.read_blocks(e.first + 64, boot); !read)
            {
                if (fatal(read))
                {
                    return read;
                }
                continue;
            }
            if (!__builtin_memcmp(p + 1, "CD001", 5))
            {
                info.fs[i] = FS_ISO;
                info.readonly[i] = 1;
            }
        }
    }
    // A failed probe must not publish a partly filled inventory at boot.
    info.count = count;
    return {};
}

inline media_info snapshots[DISK_MAX]{};

inline void collect()
{
    for (usize i = 0; i < disks.count; i++)
    {
        auto& info = snapshots[i];
        (void)inspect(disks.entries[i], info, i == disks.selected);
        info.flags |= DISK_SNAPSHOT;
    }
}

inline void publish(fs::VirtualFileSystem& vfs, const fs::ResolveContext& context)
{
    for (unsigned i = 0; i < disks.count; i++)
    {
        if (!snapshots[i].sectors)
        {
            continue;
        }
        char path[] = "/run/disk-info00";
        media_path(path, i);
        if (vfs.create(context, path, fs::NodeType::regular, 0600, 0, 0))
        {
            (void)vfs.write_file(path, std::as_bytes(std::span{&snapshots[i], 1}));
        }
    }
}
} // namespace os::boot::media
