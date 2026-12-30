#pragma once
#include <ok/fs/ext4/layout.hpp>
#include <ok/fs/fat_fs.hpp>
#include "removable.hpp"
#if __has_include(<ok/fs/volume.hpp>)
#include <ok/fs/iso9660.hpp>
#include <ok/fs/volume.hpp>
#endif
#include <optional>

namespace os::boot::media
{
inline std::optional<FatFileSystem> fat_fs{};
inline std::optional<Ext4FileSystem> ext_fs{};
#if __has_include(<ok/fs/volume.hpp>)
inline std::optional<IsoFileSystem> iso_fs{};
#endif

inline Status open_volume(const media_command& cmd)
{
    owner = cmd.uid;
    View::fat = cmd.fs == FS_FAT32 || cmd.fs == FS_EXFAT;
    if (View::fat)
    {
        fat_fs.emplace();
    }
    else if (cmd.fs == FS_EXT4)
    {
        std::array<std::byte, 512> super{};
        if (auto st = partition.read_blocks(2, super); !st)
        {
            return st;
        }
        if (std::to_integer<unsigned>(super[92]) & 4)
        {
            return Status::unsupported("removable ext4 requires the legacy profile");
        }
        ext_fs.emplace();
    }
#if __has_include(<ok/fs/volume.hpp>)
    else if (cmd.fs == FS_ISO)
    {
        iso_fs.emplace();
    }
    VolumeProviders providers{
        .fat = View::fat ? &*fat_fs : nullptr,
        .iso = cmd.fs == FS_ISO ? &*iso_fs : nullptr,
        .ext4 = cmd.fs == FS_EXT4 ? &*ext_fs : nullptr
    };
    auto result = mount_volume(partition, providers, !readonly, {.uid = owner, .gid = owner, .mask = 0077});
    if (!result)
    {
        return result.status();
    }
    volume = result.value();
#else
    if (View::fat)
    {
        if (auto st = fat_fs->mount(partition, !readonly); !st)
        {
            return st;
        }
        volume = fat_fs->root();
    }
    else if (cmd.fs == FS_EXT4)
    {
        if (auto st = ext_fs->mount(partition, !readonly); !st)
        {
            return st;
        }
        volume = ext_fs->root();
    }
    else
    {
        return Status::unsupported();
    }
#endif
    return volume ? Status{} : Status::io_error();
}

} // namespace os::boot::media
