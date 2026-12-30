#pragma once
#include "../../drivers/module_interfaces.hpp"
#include "partition_table.h"
#include "raw_device.hpp"

namespace os::boot
{
using Extent = setup_extent;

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
        return fits(first, out.size()) ? raw::Device{*parent_}.read_blocks(extent_.first + first, out)
                                       : ok::Status::invalid_argument("partition read");
    }

    ok::Status write_blocks(ok::u64 first, std::span<const std::byte> in) override
    {
        return fits(first, in.size()) ? raw::Device{*parent_}.write_blocks(extent_.first + first, in)
                                      : ok::Status::invalid_argument("partition write");
    }

    ok::Status flush() override
    {
        return raw::Device{*parent_}.flush();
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
public:
    std::array<Extent, SETUP_PARTS> entries{};
    ok::usize count{};
    bool partitioned{};

    ok::Status read(
        const drivers::Disk& disk,
        std::span<const std::byte, 512> boot,
        uint8_t* header = nullptr,
        uint8_t* readonly = nullptr
    )
    {
        table_reader t{};

        struct Reader
        {
            raw::Device device;
            ok::Status status{};
        } reader{{*disk.device}};

        t.context = &reader;
        t.read = [](void* context, uint64_t sector, uint8_t* dst) -> int
        {
            auto& source = *static_cast<Reader*>(context);
            source.status = source.device.read_blocks(sector, {reinterpret_cast<std::byte*>(dst), 512});
            return source.status.ok();
        };
        t.scale = disk.logical_bytes == 4096 ? 8 : 1;
        t.capacity = disk.device->geometry().block_count / t.scale;
        t.parts = entries.data();
        t.readonly = readonly;
        int result = table_read(&t, reinterpret_cast<const uint8_t*>(boot.data()));
        count = result == 1 ? t.count : 0;
        partitioned = t.partitioned;
        if (header)
        {
            __builtin_memcpy(header, t.header, sizeof(t.header));
        }
        if (result < 0)
        {
            return reader.status ? ok::Status::io_error("partition table read") : reader.status;
        }
        return result ? ok::Status{} : ok::Status::unsupported("invalid partition table");
    }
};
} // namespace os::boot
