#pragma once
#include "../../apps/setupd/media.h"
#include "driver_modules.hpp"
#include "partitions.hpp"
#include "recovery_disk.hpp"

namespace os::boot::setup
{
inline constinit RawDiskFileSystem volumes[SETUP_DISKS];
inline ok::usize published{};
inline setup_disk record{};

inline ok::Status select(std::span<std::byte, 1024> super)
{
    ok::usize live = disks.count;
    std::array<std::byte, 512> boot{};
    for (ok::usize i = 0; i < disks.count; ++i)
    {
        auto& device = *disks.entries[i].device;
        if (!device.read_blocks(0, boot) || __builtin_memcmp(boot.data(), SETUP_LIVE, sizeof(SETUP_LIVE)))
        {
            continue;
        }
        if (live != disks.count)
        {
            return ok::Status::invalid_argument("attach only one installation image");
        }
        live = i;
    }
    if (live == disks.count)
    {
        return ok::Status::not_found("no installation image");
    }
    disks.selected = live;
    disks.root = disks.entries[live].device;
    if (!disks.root->read_blocks(2, super) || super[56] != std::byte{0x53} || super[57] != std::byte{0xef}
        || !(std::to_integer<unsigned>(super[92]) & 4))
    {
        return ok::Status::unsupported("installation image requires journalled ext4");
    }
    return {};
}

inline ok::Status describe(const drivers::Disk& disk, bool mounted, setup_disk& out)
{
    const auto geometry = disk.device->geometry();
    out = {};
    out.sectors = geometry.block_count;
    out.mounted = mounted;
    if (disk.name.size() >= sizeof(out.name) || disk.source.size() >= sizeof(out.model))
    {
        return ok::Status::invalid_argument("installation drive name");
    }
    __builtin_memcpy(out.name, disk.name.data(), disk.name.size());
    ok::usize used = 0;
    for (auto c : disk.model)
    {
        if (used == 40 || !c)
        {
            break;
        }
        out.model[used++] = c >= 32 && c <= 126 ? c : '?';
    }
    while (used && out.model[used - 1] == ' ')
    {
        out.model[--used] = 0;
    }
    if (!used)
    {
        const auto model = disk.source == "virtio" ? std::string_view("Virtio Block") : disk.source;
        __builtin_memcpy(out.model, model.data(), model.size());
    }
    if (mounted || !geometry.writable || geometry.block_size != 512 || !raw::fits<ok::usize>(geometry.block_count))
    {
        return {};
    }
    std::array<std::byte, 512> boot{};
    if (!disk.device->read_blocks(0, boot))
    {
        return {};
    }
    out.writable = 1;
    Partitions table;
    if (!table.read(disk, boot))
    {
        out.invalid = 1;
        return {};
    }
    __builtin_memcpy(out.boot, boot.data(), sizeof(out.boot));
    if (table.count && boot[450] == std::byte{0xee})
    {
        out.gpt_sector = disk.logical_bytes / 512;
        if (!disk.device->read_blocks(out.gpt_sector, boot))
        {
            out.writable = 0;
            return {};
        }
        __builtin_memcpy(out.gpt, boot.data(), sizeof(out.gpt));
    }
    for (ok::usize j = 0; j < table.count; ++j)
    {
        const auto& e = table.entries[j];
        out.parts[out.count++] = {e.first, e.sectors, e.number, e.linux_data};
    }
    return {};
}

inline ok::Status publish(ok::fs::VirtualFileSystem& vfs, const ok::fs::ResolveContext& context)
{
    static_assert(sizeof(record) <= 4096);
    for (ok::usize i = 0; i < disks.count; ++i)
    {
        const auto& disk = disks.entries[i];
        // No other storage is mounted by the installation kernel.
        if (auto status = describe(disk, disk.device == disks.root, record); !status)
        {
            return status;
        }
        if (record.writable)
        {
            if (auto status = volumes[published].attach(*disk.device, disk.name, published + 2); !status)
            {
                return status;
            }
            if (published)
            {
                volumes[published - 1].next = &volumes[published];
            }
            ++published;
        }
        char path[16];
        setup_inventory_path(path, i);
        if (auto status = vfs.create(context, path, ok::fs::NodeType::regular, 0600, 0, 0); !status)
        {
            return status;
        }
        if (auto status = vfs.write_file(path, std::as_bytes(std::span{&record, 1})); !status)
        {
            return status;
        }
    }
    if (published)
    {
        if (auto status = vfs.mount("/disk", volumes[0].root()); !status)
        {
            return status;
        }
    }
    return vfs.create(context, SETUP_SESSION, ok::fs::NodeType::regular, 0644, 0, 0);
}

inline ok::Status drain(bool seal)
{
    for (ok::usize i = 0; i < published; ++i)
    {
        if (seal && volumes[i].dirty())
        {
            return ok::Status::busy("installation write after preflight");
        }
        if (!seal)
        {
            if (auto status = volumes[i].flush(true); !status)
            {
                return status;
            }
        }
    }
    return {};
}
} // namespace os::boot::setup
