#pragma once
#include "../../drivers/module_interfaces.hpp"

namespace os::boot
{
struct Extent
{
    ok::u64 first{}, sectors{};
    ok::u32 number{};
    bool linux_data{};
};

// Normalize native LBAs once. All subsequent filesystem offsets are relative.
class Partition final
    : public ok::driver::BlockDevice
    , public ok::driver::BlockQueue
{
public:
    void bind(ok::driver::BlockDevice& parent, Extent extent)
    {
        parent_ = &parent;
        extent_ = extent;
    }

    ok::driver::BlockGeometry geometry() const override
    {
        const auto disk = parent_->geometry();
        return {
            extent_.sectors,
            512,
            disk.writable && disk.block_size == 512 && extent_.first <= disk.block_count
                && extent_.sectors <= disk.block_count - extent_.first
        };
    }

    ok::driver::BlockQueue* block_queue() override
    {
        return parent_->block_queue() ? this : nullptr;
    }

    ok::driver::BlockLimits limits() const override
    {
        return parent_->block_queue()->limits();
    }

    ok::Result<ok::u64> submit(ok::driver::BlockTransfer request) override
    {
        using Kind = ok::driver::BlockTransfer::Kind;
        if (request.kind != Kind::flush)
        {
            const auto bytes = request.kind == Kind::read ? request.out.size() : request.in.size();
            if (!fits(request.first_block, bytes))
            {
                return ok::Status::invalid_argument("partition transfer");
            }
            request.first_block += extent_.first;
        }
        return parent_->block_queue()->submit(request);
    }

    ok::Result<bool> poll_tag(ok::u64 tag) override
    {
        return parent_->block_queue()->poll_tag(tag);
    }

    ok::Status read_blocks(ok::u64 first, std::span<std::byte> out) override
    {
        return fits(first, out.size()) ? parent_->read_blocks(extent_.first + first, out)
                                       : ok::Status::invalid_argument("partition read");
    }

    ok::Status write_blocks(ok::u64 first, std::span<const std::byte> in) override
    {
        return fits(first, in.size()) ? parent_->write_blocks(extent_.first + first, in)
                                      : ok::Status::invalid_argument("partition write");
    }

    ok::Status flush() override
    {
        return parent_->flush();
    }

private:
    bool fits(ok::u64 first, ok::usize size) const
    {
        return size && size % 512 == 0 && first < extent_.sectors && size / 512 <= extent_.sectors - first;
    }

    ok::driver::BlockDevice* parent_{};
    Extent extent_{};
};

class Partitions
{
    using u32 = ok::u32;
    using u64 = ok::u64;
    using usize = ok::usize;
    using Status = ok::Status;

public:
    std::array<Extent, 128> entries{};
    usize count{};
    bool partitioned{};

    Status read(const drivers::Disk& disk, std::span<const std::byte, 512> boot)
    {
        if (boot[510] != std::byte{0x55} || boot[511] != std::byte{0xaa})
        {
            return {};
        }
        scale_ = disk.logical_bytes == 4096 ? 8 : 1;
        capacity_ = disk.device->geometry().block_count / scale_;
        for (u32 i = 0; i < 4; ++i)
        {
            const auto* entry = boot.data() + 446 + 16 * i;
            const auto type = std::to_integer<unsigned>(entry[4]);
            if (!type)
            {
                continue;
            }
            partitioned = true;
            if (type == 0xee)
            {
                return i == 0 ? gpt(*disk.device) : Status::unsupported("hybrid MBR");
            }
            if ((entry[0] != std::byte{} && entry[0] != std::byte{0x80})
                || !append(le32(entry + 8), le32(entry + 12), i + 1, type == 0x83))
            {
                return Status::unsupported("invalid MBR");
            }
        }
        return {};
    }

private:
    static u32 le32(const std::byte* data)
    {
        return std::to_integer<u32>(data[0]) | (std::to_integer<u32>(data[1]) << 8)
               | (std::to_integer<u32>(data[2]) << 16) | (std::to_integer<u32>(data[3]) << 24);
    }

    static u64 le64(const std::byte* data)
    {
        return le32(data) | (u64{le32(data + 4)} << 32);
    }

    static u32 crc(u32 value, std::span<const std::byte> data)
    {
        for (auto byte : data)
        {
            value ^= std::to_integer<u32>(byte);
            for (unsigned i = 0; i < 8; ++i)
            {
                value = (value >> 1) ^ ((value & 1) ? 0xedb88320 : 0);
            }
        }
        return value;
    }

    bool append(u64 start, u64 length, u32 number, bool data)
    {
        if (!start || !length || start >= capacity_ || length > capacity_ - start || count == entries.size())
        {
            return false;
        }
        start *= scale_;
        length *= scale_;
        for (usize i = 0; i < count; ++i)
        {
            const auto& e = entries[i];
            if (start < e.first + e.sectors && e.first < start + length)
            {
                return false;
            }
        }
        entries[count++] = {start, length, number, data};
        return true;
    }

    Status gpt(ok::driver::BlockDevice& device)
    {
        constexpr auto invalid = Status::unsupported("invalid or unsupported GPT");
        std::array<std::byte, 512> buffer{};
        auto* h = buffer.data();
        if (auto status = device.read_blocks(scale_, buffer); !status)
        {
            return status;
        }
        const auto checksum = le32(h + 16);
        __builtin_memset(h + 16, 0, 4);
        const auto first = le64(h + 40), last = le64(h + 48), table = le64(h + 72);
        const u32 total = le32(h + 80), expected = le32(h + 88);
        const u32 blocks = (total + 4 * scale_ - 1) / (4 * scale_);
        if (__builtin_memcmp(h, "EFI PART", 8) || le32(h + 8) != 0x10000 || le32(h + 12) != 92
            || ~crc(~0u, std::span(buffer).first(92)) != checksum || le64(h + 24) != 1 || le64(h + 32) != capacity_ - 1
            || first > last || last >= capacity_ - 1 || !total || total > entries.size() || le32(h + 84) != 128
            || table < 2 || first < table || first - table < blocks || capacity_ - 2 - last < blocks)
        {
            return invalid;
        }
        constexpr ok::u8 filesystem
            [16]{0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4};
        constexpr ok::u8 empty[16]{};
        u32 sum = ~0u;
        for (u32 i = 0; i < total; ++i)
        {
            if (!(i % 4))
            {
                if (auto status = device.read_blocks(table * scale_ + i / 4, buffer); !status)
                {
                    return status;
                }
            }
            const auto* e = buffer.data() + (i % 4) * 128;
            sum = crc(sum, {e, 128});
            if (!__builtin_memcmp(e, empty, 16))
            {
                continue;
            }
            const auto start = le64(e + 32), end = le64(e + 40);
            if (start < first || end > last || start > end
                || !append(
                    start,
                    end - start + 1,
                    i + 1,
                    !__builtin_memcmp(e, filesystem, 16) && !(le64(e + 48) & (u64{1} << 60))
                ))
            {
                return invalid;
            }
        }
        return ~sum == expected ? Status{} : invalid;
    }

    u32 scale_{};
    u64 capacity_{};
};
} // namespace os::boot
