// The recovery image's raw disks (docs/PACKAGES.md) appear as
// regular files under /disk with their stable names, sized
// to the disk, so the guest mke2fs can format it. Recovery and installation images
// expose only unmounted targets. Ordinary images never expose a disk.
//
// Reads and writes go straight to the block device in 512-byte sectors;
// unaligned edges are read, patched and written back. The file cannot grow
// or shrink. sync() flushes the device and clears the dirty mark that halt
// checks. Timestamps are fixed (like devfs) so
// the Linux personality answers stat for it.
#pragma once

#include <ok/driver/driver.hpp>
#include <ok/fs/vfs.hpp>
#include <ok/smp/gate.hpp>
#include "raw_device.hpp"
#include "recovery_transfer.hpp"

#include <array>
#include <cstddef>
#include <span>
#include <string_view>

extern "C" void ok_platform_console_write_char(char);

namespace os::boot
{
// Constant-initialized (constexpr constructors): the boot image runs no
// dynamic initializers, so the nodes' vtables must be in place statically.
class RawDiskFileSystem final
{
public:
    static constexpr ok::usize sector = raw::sector_size;
    constexpr RawDiskFileSystem() = default;

    ok::Status attach(ok::driver::BlockDevice& device, std::string_view name = "vda", ok::u64 inode = 2)
    {
        if (device_)
        {
            return ok::Status::busy("raw recovery disk already attached");
        }
        const auto geometry = device.geometry();
        if (geometry.block_size != sector || !raw::fits<ok::usize>(geometry.block_count) || !geometry.writable)
        {
            return ok::Status::unsupported(
                "raw recovery requires writable 512-byte sectors and a representable byte length"
            );
        }
        if (name.empty() || name == "." || name == ".." || name.find('/') != name.npos)
        {
            return ok::Status::invalid_argument("raw disk name");
        }
        name_ = name;
        inode_ = inode;
        device_ = &device;
        sectors_ = geometry.block_count;
        return {};
    }

    RawDiskFileSystem* next{};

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
        return transfer_.dirty();
    }

    ok::Status flush(bool only_dirty = false)
    {
        // Without FLUSH the disk cannot promise anything: the error stays.
        return transfer_.flush([this] { return raw::Device{*device_}.flush(); }, only_dirty);
    }

    bool lost{};

    // Only at drained preflight. A vanished raw target has no filesystem
    // seal, and a flush refusal from a present device is still an error.
    ok::Status drain()
    {
        if (lost)
        {
            return {};
        }
        auto st = flush();
        if (st.code() != ok::StatusCode::no_device)
        {
            return st;
        }
        for (auto part :
             {std::string_view("OK_MEDIA_LOST disk="),
              name_,
              dirty() ? std::string_view(" unwritten=1\n") : std::string_view(" unwritten=0\n")})
        {
            for (char c : part)
            {
                ok_platform_console_write_char(c);
            }
        }
        transfer_.forget();
        lost = true;
        return {};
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
            return owner_.name_;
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
            fixed_attributes(result.attributes, owner_.inode_);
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
            if (auto status =
                    owner_.transfer_.read(raw::Device{*owner_.device_}, offset, std::span(bytes.data).first(count));
                !status)
            {
                return status;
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
            return owner_.transfer_.write(raw::Device{*owner_.device_}, offset, data);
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
            for (auto* volume = &owner_; volume; volume = volume->next)
            {
                if (result.value().count == std::size(result.value().entries))
                {
                    return ok::Status::no_space("raw disk directory full");
                }
                auto& entry = result.value().entries[result.value().count++];
                if (auto status = entry.name.assign(volume->disk_.name()); !status)
                {
                    return status;
                }
                entry.metadata = volume->disk_.metadata();
            }
            return result;
        }

        const void* filesystem_identity() const override
        {
            return &owner_;
        }

        Node* lookup(std::string_view child) override
        {
            for (auto* volume = &owner_; volume; volume = volume->next)
            {
                if (child == volume->disk_.name())
                {
                    return &volume->disk_;
                }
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

    std::string_view name_{};
    ok::u64 inode_{};
    ok::driver::BlockDevice* device_{};
    ok::u64 sectors_{};
    using ProviderGate = ok::smp::ServingGate<ok::smp::LockRank::fs_provider>;
    raw::Transfer<ProviderGate, ok::Status> transfer_{};
    Disk disk_{*this};
    Directory root_{*this};
};
} // namespace os::boot
