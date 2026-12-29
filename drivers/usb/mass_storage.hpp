#pragma once

#include "../module_interfaces.hpp"
#include "configuration.hpp"

namespace os::drivers::usb
{
// Only one command outstanding. A stream ID is also the UAS task tag.
struct Pipes
{
    Endpoint command{}, status{}, input{}, output{};
    bool uas{}, streams{};
    u8 number{}, alternate{};

    bool select(const Interface& f, Speed speed)
    {
        if (f.kind != 8 || f.subclass != 6 || (f.protocol != 0x50 && f.protocol != 0x62))
        {
            return false;
        }
        *this = {};
        number = f.number;
        alternate = f.alternate;
        uas = f.protocol == 0x62;
        streams = uas && speed == Speed::super;
        for (usize i = 0; i < f.count; ++i)
        {
            auto e = f.endpoints[i];
            if ((e.attributes & 3) != 2)
            {
                continue;
            }
            if (!uas)
            {
                if (e.in())
                {
                    input = status = e;
                }
                else
                {
                    output = command = e;
                }
                continue;
            }
            if (e.pipe < 1 || e.pipe > 4 || e.in() != (e.pipe == 2 || e.pipe == 3)
                || (streams && e.pipe != 1 && (!e.streams || e.streams > 16)))
            {
                return false;
            }
            auto& target = e.pipe == 1 ? command : e.pipe == 2 ? status : e.pipe == 3 ? input : output;
            if (target.address)
            {
                return false;
            }
            target = e;
        }
        return command.address && status.address && input.address && output.address;
    }
};

using ok::u64;

template <class Bus>
class Disk final
    : public BlockDriver
    , public ok::driver::BlockDevice
{
    using Status = ok::Status;

public:
    ok::driver::BlockDevice& device() override
    {
        return *this;
    }

    Status shutdown_capability() const override
    {
        return {};
    }

    // Only the storage seal asks this. The disk then outlives the host's own
    // stop: the seal writes the last journal blocks and ends the disk itself.
    Status preflight_shutdown() const override
    {
        sealed_ = true;
        return {};
    }

    Status stop_shutdown() override
    {
        const auto status = eject();
        if (status.code() == ok::StatusCode::busy)
        {
            return status;
        }
        const auto host = bus_->disk_sealed();
        return status ? host : status;
    }

    bool sealed() const
    {
        return sealed_;
    }

    bool probe(Bus& bus, usize index, u64 generation, Pipes pipes)
    {
        bus_ = &bus;
        index_ = index;
        generation_ = generation;
        pipes_ = pipes;
        online_ = true;
        u8 capacity[32]{}, cdb[16]{};
        if (!command(cdb, 6, nullptr, 0, false))
        {
            u8 sense[18]{}, request[16]{3, 0, 0, 0, 18};
            if (!online_ || !command(request, 6, sense, 18, true))
            {
                return false;
            }
        }
        cdb[0] = 0x25;
        // Unit attention is common immediately after reset.
        for (unsigned n = 0; n < 3; ++n)
        {
            if (command(cdb, 10, capacity, 8, true))
            {
                break;
            }
            if (n == 2 || !online_)
            {
                return false;
            }
            u8 sense[18]{}, request[16]{3, 0, 0, 0, 18};
            if (!command(request, 6, sense, 18, true))
            {
                return false;
            }
        }
        u64 last = big(capacity, 4);
        u64 size = big(capacity + 4, 4);
        if (last == 0xffffffffu)
        {
            u8 read16[16]{0x9e, 0x10};
            read16[13] = 32;
            if (!command(read16, 16, capacity, 32, true))
            {
                return false;
            }
            last = big(capacity, 8);
            size = big(capacity + 8, 4);
        }
        if (!size || size < 512 || size > 4096 || (size & (size - 1)) || last == ~u64{})
        {
            return false;
        }
        geometry_ = {last + 1, static_cast<u32>(size), true};
        return present();
    }

    ok::driver::BlockGeometry geometry() const override
    {
        return geometry_;
    }

    void removed()
    {
        online_ = false;
    }

    Status read_blocks(u64 first, std::span<std::byte> bytes) override
    {
        return transfer(first, bytes.data(), nullptr, bytes.size());
    }

    Status write_blocks(u64 first, std::span<const std::byte> bytes) override
    {
        return transfer(first, nullptr, bytes.data(), bytes.size());
    }

    Status flush() override
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        return sync();
    }

    Status eject()
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (!online_)
        {
            return {};
        }
        if (auto status = sync(); !status)
        {
            return status;
        }
        removed();
        return {};
    }

private:
    Status sync()
    {
        if (!present())
        {
            return Status::no_device();
        }
        u8 cdb[16]{0x35};
        return command(cdb, 10, nullptr, 0, false) ? Status{} : Status::io_error();
    }

    bool present() const
    {
        return online_ && bus_->attached(index_, generation_);
    }

    static u64 big(const u8* data, usize length)
    {
        u64 v = 0;
        for (usize i = 0; i < length; ++i)
        {
            v = (v << 8) | data[i];
        }
        return v;
    }

    Status transfer(u64 first, std::byte* out, const std::byte* in, usize bytes)
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (!present())
        {
            return Status::no_device();
        }
        const auto size = geometry_.block_size;
        if (!bytes || bytes % size || bytes > 1024 * 1024 || first >= geometry_.block_count
            || bytes / size > geometry_.block_count - first)
        {
            return Status::invalid_argument();
        }
        for (usize at = 0; at < bytes;)
        {
            const u32 n = bytes - at > sizeof(buffer_) ? sizeof(buffer_) : bytes - at;
            const bool wide = first + n / size - 1 > 0xffffffffull;
            u8 cdb[16]{};
            cdb[0] = wide ? (out ? 0x88 : 0x8a) : (out ? 0x28 : 0x2a);
            auto lba = first;
            for (usize i = wide ? 9 : 5; i >= 2; --i)
            {
                cdb[i] = static_cast<u8>(lba);
                lba >>= 8;
            }
            cdb[wide ? 13 : 8] = n / size;
            if (in)
            {
                for (usize i = 0; i < n; ++i)
                {
                    buffer_[i] = static_cast<u8>(in[at + i]);
                }
            }
            if (!command(cdb, wide ? 16 : 10, buffer_, n, out != nullptr))
            {
                return Status::io_error();
            }
            if (out)
            {
                for (usize i = 0; i < n; ++i)
                {
                    out[at + i] = std::byte{buffer_[i]};
                }
            }
            first += n / size;
            at += n;
        }
        return {};
    }

    bool command(const u8* cdb, u8 length, u8* data, u32 size, bool read)
    {
        const auto& p = pipes_;
        auto send = [&](Endpoint ep, u8* bytes, usize n) -> usize
        {
            if (!present())
            {
                return 0;
            }
            auto result = bus_->bulk(
                index_,
                ep,
                {bytes, n},
                p.streams && ep.pipe != 1,
                geometry_.block_count ? disk_request_ns : disk_probe_ns
            );
            if (!result || !present() || result > n)
            {
                removed();
                return 0;
            }
            return result;
        };
        auto failed = [&]
        {
            removed();
            return false;
        };
        u8 header[32]{}, response[64]{};
        auto payload = [&] { return !size || send(read ? p.input : p.output, data, size) == size; };
        if (p.uas)
        {
            header[0] = header[3] = 1;
            for (usize i = 0; i < length; ++i)
            {
                header[16 + i] = cdb[i];
            }
            if (send(p.command, header, 32) != 32)
            {
                return failed();
            }
            if (size && !p.streams)
            {
                const auto got = send(p.status, response, sizeof(response));
                if (got < 4 || big(response + 2, 2) != 1)
                {
                    return failed();
                }
                if (response[0] == 3 && got >= 16 && response[6])
                {
                    return false;
                }
                if (got != 4 || response[0] != (read ? 6 : 7))
                {
                    return failed();
                }
            }
            if (!payload())
            {
                return failed();
            }
            const auto got = send(p.status, response, sizeof(response));
            if (got < 16 || response[0] != 3 || big(response + 2, 2) != 1 || big(response + 14, 2) > got - 16)
            {
                return failed();
            }
            return !response[6] && !response[7];
        }
        header[0] = 0x55;
        header[1] = 0x53;
        header[2] = 0x42;
        header[3] = 0x43;
        ++tag_;
        auto t = tag_, s = size;
        for (unsigned i = 0; i < 4; ++i)
        {
            header[4 + i] = static_cast<u8>(t);
            t >>= 8;
            header[8 + i] = static_cast<u8>(s);
            s >>= 8;
        }
        header[12] = read ? 128 : 0;
        header[14] = length;
        for (usize i = 0; i < length; ++i)
        {
            header[15 + i] = cdb[i];
        }
        if (send(p.command, header, 31) != 31)
        {
            return failed();
        }
        const auto moved = size ? send(read ? p.input : p.output, data, size) : 0;
        if (send(p.status, response, 13) != 13 || big(response, 4) != 0x55534253
            || big(response + 4, 4) != big(header + 4, 4) || response[12] > 1)
        {
            return failed();
        }
        const auto residue = le16(response + 8) + (u32{le16(response + 10)} << 16);
        if (residue > size)
        {
            return failed();
        }
        return response[12] == 0 && !residue && moved == size;
    }

    Bus* bus_{};
    usize index_{};
    u64 generation_{};
    bool online_{};
    mutable bool sealed_{};
    u32 tag_{};
    Pipes pipes_{};
    ok::driver::BlockGeometry geometry_{};
    u8 buffer_[4096]{};
};
} // namespace os::drivers::usb
