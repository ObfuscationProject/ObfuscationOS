// The recovery image's raw disk (docs/PACKAGES.md): when the Virtio disk
// holds no filesystem, it is published as the regular file /disk/vda, sized
// to the disk, so the guest mke2fs can format it. Only the recovery image
// (OS_RECOVERY_TARGET) includes this; ordinary images never expose a disk.
//
// Reads and writes go straight to the block device in 512-byte sectors;
// unaligned edges are read, patched and written back. The file cannot grow
// or shrink. sync() flushes the device and clears the dirty mark that halt
// checks. Timestamps are fixed (like devfs) so
// the Linux personality answers stat for it.
#pragma once

#include <ok/driver/driver.hpp>
#include <ok/fs/vfs.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace os::boot
{
// Constant-initialized (constexpr constructors): the boot image runs no
// dynamic initializers, so the nodes' vtables must be in place statically.
class RawDiskFileSystem final
{
public:
    static constexpr ok::usize sector = 512;
    constexpr RawDiskFileSystem() = default;

    ok::Status attach(ok::driver::BlockDevice& device)
    {
        if (device_)
        {
            return ok::Status::busy("raw recovery disk already attached");
        }
        const auto geometry = device.geometry();
        if (geometry.block_size != sector || !geometry.block_count || !geometry.writable)
        {
            return ok::Status::unsupported("the raw recovery disk needs a writable 512-byte-sector device");
        }
        if (geometry.block_count > ~ok::usize{0} / sector)
        {
            return ok::Status::unsupported("raw recovery disk exceeds the file size limit");
        }
        device_ = &device;
        sectors_ = geometry.block_count;
        return {};
    }

    ok::fs::Node& root()
    {
        return root_;
    }

    [[nodiscard]] ok::u64 sectors() const
    {
        return sectors_;
    }

    [[nodiscard]] ok::driver::BlockDevice* device() const
    {
        return device_;
    }

    // Written since the last successful flush (fsync, or flush()).
    [[nodiscard]] bool dirty() const
    {
        return dirty_;
    }

    ok::Status flush()
    {
        auto status = device_->flush();
        if (status)
        {
            dirty_ = false;
        }
        return status;
    }

private:
    static void fixed_attributes(ok::fs::FileAttributes& attributes, ok::u64 inode)
    {
        attributes.inode = inode;
        attributes.mark(ok::fs::Attribute::inode);
        attributes.mark(ok::fs::Attribute::blocks512);
        for (auto* time : {&attributes.access, &attributes.modification, &attributes.change})
        {
            *time = {.seconds = 0, .nanoseconds = 0, .source = ok::fs::TimestampSource::kernel_fixed};
        }
        attributes.mark(ok::fs::Attribute::access_time);
        attributes.mark(ok::fs::Attribute::modification_time);
        attributes.mark(ok::fs::Attribute::change_time);
    }

    class Disk final : public ok::fs::Node
    {
    public:
        constexpr explicit Disk(RawDiskFileSystem& owner)
            : owner_(owner)
        {
        }

        std::string_view name() const override
        {
            return "vda";
        }

        ok::fs::Metadata metadata() const override
        {
            const auto bytes = owner_.sectors_ * sector;
            ok::fs::Metadata result{
                .type = ok::fs::NodeType::regular,
                .size = static_cast<ok::usize>(bytes),
                .mode = ok::fs::mode_for(ok::fs::NodeType::regular, 0600u),
                .uid = 0,
                .gid = 0,
                .link_count = 1,
                .block_size = 4096,
                .blocks = owner_.sectors_
            };
            fixed_attributes(result.attributes, 2);
            return result;
        }

        ok::Result<ok::fs::FileBuffer> read(ok::usize offset, ok::usize count) const override
        {
            ok::fs::FileBuffer bytes{};
            const ok::u64 size = owner_.sectors_ * sector;
            if (offset >= size)
            {
                return bytes;
            }
            if (count > bytes.data.size())
            {
                count = bytes.data.size();
            }
            if (count > size - offset)
            {
                count = static_cast<ok::usize>(size - offset);
            }
            const ok::u64 first = offset / sector;
            const ok::u64 last = (ok::u64{offset} + count + sector - 1) / sector;
            auto window = std::span<std::byte>(owner_.scratch_).first(static_cast<ok::usize>((last - first) * sector));
            if (auto status = owner_.device_->read_blocks(first, window); !status)
            {
                return status;
            }
            const auto skip = static_cast<ok::usize>(offset - first * sector);
            for (ok::usize i = 0; i < count; ++i)
            {
                bytes.data[i] = window[skip + i];
            }
            bytes.size = count;
            return bytes;
        }

        ok::Status write(ok::usize offset, std::span<const std::byte> data) override
        {
            const ok::u64 size = owner_.sectors_ * sector;
            if (offset > size || data.size() > size - offset)
            {
                return ok::Status::no_space("write beyond the end of the raw recovery disk");
            }
            while (!data.empty())
            {
                const ok::u64 first = offset / sector;
                const auto skip = static_cast<ok::usize>(offset - first * sector);
                ok::usize take = owner_.scratch_.size() - skip;
                if (take > data.size())
                {
                    take = data.size();
                }
                const ok::u64 last = (ok::u64{offset} + take + sector - 1) / sector;
                auto window =
                    std::span<std::byte>(owner_.scratch_).first(static_cast<ok::usize>((last - first) * sector));
                // Read the partial edge sectors before patching them.
                if (skip)
                {
                    if (auto status = owner_.device_->read_blocks(first, window.first(sector)); !status)
                    {
                        return status;
                    }
                }
                if ((skip + take) % sector && !(skip && last - first == 1))
                {
                    if (auto status = owner_.device_->read_blocks(last - 1, window.last(sector)); !status)
                    {
                        return status;
                    }
                }
                for (ok::usize i = 0; i < take; ++i)
                {
                    window[skip + i] = data[i];
                }
                owner_.dirty_ = true;
                if (auto status = owner_.device_->write_blocks(first, window); !status)
                {
                    return status;
                }
                offset += take;
                data = data.subspan(take);
            }
            return {};
        }

        ok::Status truncate(ok::usize length) override
        {
            return length == owner_.sectors_ * sector
                       ? ok::Status{}
                       : ok::Status::unsupported("the raw recovery disk has a fixed size");
        }

        ok::Status sync() override
        {
            return owner_.flush();
        }

        const void* filesystem_identity() const override
        {
            return &owner_;
        }

        Node* lookup(std::string_view) override
        {
            return nullptr;
        }

        ok::Status create(std::string_view, ok::fs::NodeType) override
        {
            return ok::Status::not_directory("raw disk");
        }

        ok::Status chmod(ok::u32) override
        {
            return ok::Status::permission("the raw disk is fixed");
        }

        ok::Status chown(ok::u32, ok::u32) override
        {
            return ok::Status::permission("the raw disk is fixed");
        }

    private:
        RawDiskFileSystem& owner_;
    };

    class Directory final : public ok::fs::Node
    {
    public:
        constexpr explicit Directory(RawDiskFileSystem& owner)
            : owner_(owner)
        {
        }

        std::string_view name() const override
        {
            return "/";
        }

        ok::fs::Metadata metadata() const override
        {
            ok::fs::Metadata result{
                .type = ok::fs::NodeType::directory,
                .size = 0,
                .mode = ok::fs::mode_for(ok::fs::NodeType::directory, 0700u),
                .uid = 0,
                .gid = 0,
                .link_count = 2,
                .block_size = ok::fs::metadata_block_size,
                .blocks = 0
            };
            fixed_attributes(result.attributes, 1);
            return result;
        }

        ok::Result<ok::fs::FileBuffer> read(ok::usize, ok::usize) const override
        {
            return ok::Status::is_directory("raw disk directory");
        }

        ok::Status write(ok::usize, std::span<const std::byte>) override
        {
            return ok::Status::is_directory("raw disk directory");
        }

        ok::Result<ok::fs::DirectoryListing> list(ok::fs::DirectoryReadIntent) const override
        {
            ok::Result<ok::fs::DirectoryListing> result{std::in_place};
            auto& entry = result.value().entries[result.value().count++];
            if (auto status = entry.name.assign(owner_.disk_.name()); !status)
            {
                return status;
            }
            entry.metadata = owner_.disk_.metadata();
            return result;
        }

        const void* filesystem_identity() const override
        {
            return &owner_;
        }

        Node* lookup(std::string_view child) override
        {
            if (child == owner_.disk_.name())
            {
                return &owner_.disk_;
            }
            if (child == "." || child == "..")
            {
                return this;
            }
            return nullptr;
        }

        ok::Status create(std::string_view, ok::fs::NodeType) override
        {
            return ok::Status::permission("raw disk directory is fixed");
        }

        ok::Status chmod(ok::u32) override
        {
            return ok::Status::permission("raw disk directory is fixed");
        }

        ok::Status chown(ok::u32, ok::u32) override
        {
            return ok::Status::permission("raw disk directory is fixed");
        }

    private:
        RawDiskFileSystem& owner_;
    };

    ok::driver::BlockDevice* device_{};
    ok::u64 sectors_{};
    bool dirty_{};
    // One window: 4096 bytes of data plus a partial sector at each edge.
    mutable std::array<std::byte, 4096 + 2 * sector> scratch_{};
    Disk disk_{*this};
    Directory root_{*this};
};
} // namespace os::boot
