#pragma once
#include "common.hpp"

namespace os::drivers::storage
{
// NVM Express Base 2.0e, PCIe transport 1.1 and NVM command set 1.0d.
template <class Io = Hardware>
class Nvme
{
    enum : u32
    {
        intms = 0x0c,
        intmc = 0x10,
        cc = 0x14,
        csts = 0x1c,
        aqa = 0x24,
        asq = 0x28,
        acq = 0x30,
        doors = 0x1000
    };

    static constexpr usize depth = 8, max_pairs = 16;
    static constexpr usize payload = 4 * page, prps = 2 * page, identify = 3 * page, active = 4 * page;
    static constexpr usize bounce = 5 * page;

    struct Command
    {
        u32 dw[16]{};

        void address(unsigned index, u64 value)
        {
            dw[index] = static_cast<u32>(value);
            dw[index + 1] = static_cast<u32>(value >> 32);
        }
    };

    struct Queue
    {
        u32 base{};
        u16 head{}, tail{}, next{};
        u32 phase{1};
    };

public:
    static constexpr std::string_view name{"nvme"}, prefix{"nvme"};
    static constexpr char separator = 'n';
    static constexpr u8 subclass = 8, interface = 2, bar = 0;
    Io io{};
    bool live{};
    Media media[disk_limit]{};
    usize count{};

    Status initialize(u32 size)
    {
        if (size < doors + 16)
        {
            return Status::unsupported("short NVMe BAR");
        }
        const u32 low = io.read(0), high = io.read(4);
        stride_ = 4u << (high & 15);
        if (low == ~u32{} || high == ~u32{} || !(low & 0xffff) || !(high & (1u << 5)) || (high & 0xf0000)
            || size - doors < 3 * stride_ + 4)
        {
            return Status::unsupported("NVMe requires NVM commands and 4 KiB pages");
        }
        entries_ = (low & 0xffff) < depth ? (low & 0xffff) + 1 : depth;
        ready_ns_ = (1 + (low >> 24)) * (500 * ms);
        capacity_ = (size - doors - 4 - stride_) / (2 * stride_);
        if (capacity_ > max_pairs)
        {
            capacity_ = max_pairs;
        }
        const usize bytes = bounce + batch * payload + capacity_ * 2 * page;
        if (auto status = dma_.allocate(io, bytes, 64); !status)
        {
            return status;
        }
        if ((io.read(cc) & 1) && !io.wait([&] { return (io.read(csts) & 3) != 0; }, ready_ns_))
        {
            return Status::io_error("NVMe firmware enable timeout");
        }
        if (auto status = disable(); !status)
        {
            return status;
        }
        if (auto status = io.pci.command(0x406); !status)
        {
            return status;
        }
        return start(false);
    }

    Status activate(u32 online)
    {
        if (pairs_ || !online)
        {
            return Status::invalid_argument("NVMe queue assignment");
        }
        u32 count = 0;
        for (u32 cpu = 0; cpu < 32; ++cpu)
        {
            if (online & (1u << cpu))
            {
                cpu_queue_[cpu] = ++count;
            }
        }
        wanted_ = count <= capacity_ ? count : 1;
        return create_pairs();
    }

    usize limit() const
    {
        return chunk_ * (entries_ > batch ? batch : entries_ - 1);
    }

    bool available(const Media&) const
    {
        return live;
    }

    u8* data(const Media&)
    {
        return dma_.data(bounce);
    }

    Status execute(const Media& disk, Op op, u64 lba, usize bytes)
    {
        const u32 assigned = cpu_queue_[io.cpu() & 31];
        const u32 qid = assigned && assigned <= pairs_ ? assigned : 1;
        auto& q = queues_[qid];
        u16 ids[batch]{};
        u32 issued = 0;
        const bool interrupts = io.bind();
        if (interrupts)
        {
            io.write(intmc, 1);
        }
        usize offset = 0;
        do
        {
            const usize size = bytes - offset < chunk_ ? bytes - offset : chunk_;
            Command cmd{};
            cmd.dw[0] = op == Op::flush ? 0 : op == Op::write ? 1 : 2;
            cmd.dw[1] = disk.id;
            if (size)
            {
                const u64 address = dma_.bus(bounce + offset);
                cmd.address(6, address);
                if (size > 2 * page)
                {
                    const usize list = prps + issued * 64;
                    auto* pointers = reinterpret_cast<u64*>(dma_.data(list));
                    for (usize next = page; next < size; next += page)
                    {
                        *pointers++ = little(address + next);
                    }
                    cmd.address(8, dma_.bus(list));
                }
                else if (size > page)
                {
                    cmd.address(8, address + page);
                }
                cmd.address(10, lba);
                const auto blocks = static_cast<u32>(size / disk.bytes);
                // BlockDevice has no per-write durability flag.
                cmd.dw[12] = (blocks - 1) | (op == Op::write ? 1u << 30 : 0);
                lba += blocks;
            }
            ids[issued++] = post(q, cmd);
            offset += size;
        } while (offset < bytes);
        auto result = complete(qid, ids, issued, interrupts);
        if (result)
        {
            return {};
        }
        // Never replay a write or recycle a timed-out buffer before RDY falls.
        live = false;
        if (disable())
        {
            static_cast<void>(start(true));
        }
        return Status::io_error("NVMe request failed");
    }

    bool idle() const
    {
        return live && (io.read(csts) & 15) == 1 && (io.read(cc) & 0xc001) == 1;
    }

    Status halt(bool shutdown)
    {
        live = false;
        if (!enabled_)
        {
            return {};
        }
        io.write(intms, 1);
        if (auto status = io.detach(); !status)
        {
            return status;
        }
        Status notified{};
        if (shutdown)
        {
            io.write(cc, io.read(cc) | (1u << 14));
            notified = io.wait([&] { return (io.read(csts) & 14) == 8; }, shutdown_ns_);
        }
        auto status = disable();
        return status ? notified : status;
    }

    Status release()
    {
        return dma_.release(io);
    }

private:
    Status disable()
    {
        io.write(cc, 0);
        auto status = io.wait([&] { return !(io.read(csts) & 1); }, ready_ns_);
        if (status)
        {
            enabled_ = false;
        }
        return status;
    }

    u16 post(Queue& q, Command& cmd)
    {
        const u16 id = ++q.next;
        cmd.dw[0] |= u32{id} << 16;
        auto* entry = reinterpret_cast<u32*>(dma_.data(q.base + q.tail * 64));
        for (auto value : cmd.dw)
        {
            *entry++ = little(value);
        }
        if (++q.tail == entries_)
        {
            q.tail = 0;
        }
        return id;
    }

    Result<u32> complete(u32 qid, const u16* ids, u32 issued, bool interrupts)
    {
        auto& q = queues_[qid];
        const u32 door = doors + 2 * qid * stride_;
        barrier();
        io.write(door, q.tail);
        u32 pending = (1u << issued) - 1, result = 0;
        bool failed = false;
        auto status = io.wait(
            [&]
            {
                if ((io.read(csts) & 3) != 1)
                {
                    failed = true;
                    return true;
                }
                while (pending)
                {
                    const auto* entry = reinterpret_cast<volatile u32*>(dma_.data(q.base + page + q.head * 16));
                    const u32 last = little(entry[3]);
                    if (((last >> 16) & 1) != q.phase)
                    {
                        if (interrupts)
                        {
                            io.write(intmc, 1);
                        }
                        return false;
                    }
                    barrier();
                    const u32 sq = little(entry[2]);
                    u32 bit = 0;
                    for (u32 slot = 0; slot < issued; ++slot)
                    {
                        if (ids[slot] == (last & 0xffff))
                        {
                            bit = 1u << slot;
                        }
                    }
                    if (!(pending & bit) || (sq >> 16) != qid || (sq & 0xffff) >= entries_ || (last & 0x0ffe0000))
                    {
                        failed = true;
                        return true;
                    }
                    pending &= ~bit;
                    result = little(entry[0]);
                    if (++q.head == entries_)
                    {
                        q.head = 0;
                        q.phase ^= 1;
                    }
                    io.write(door + stride_, q.head);
                }
                return true;
            },
            detail::request_deadline_ns,
            interrupts
        );
        barrier();
        if (!status || failed)
        {
            return Status::io_error("NVMe completion");
        }
        return result;
    }

    Result<u32> admin(u32 opcode, u32 ns, u64 pointer, u32 cdw10, u32 cdw11 = 0)
    {
        Command cmd{};
        cmd.dw[0] = opcode;
        cmd.dw[1] = ns;
        cmd.address(6, pointer);
        cmd.dw[10] = cdw10;
        cmd.dw[11] = cdw11;
        const u16 id = post(queues_[0], cmd);
        return complete(0, &id, 1, false);
    }

    char model_[40]{};

    Status discover(bool recovering)
    {
        u32 previous = 0;
        usize found = 0;
        const bool lists = io.read(8) >= 0x10100;
        for (usize index = 0; index < disk_limit && index < namespaces_; ++index)
        {
            u32 id = static_cast<u32>(index + 1);
            if (lists)
            {
                if (!index && !admin(6, 0, dma_.bus(active), 2))
                {
                    return Status::io_error("NVMe active namespaces");
                }
                id = dword(dma_.data(active + index * 4));
                if (!id)
                {
                    break;
                }
                if (id <= previous || id == ~u32{})
                {
                    return Status::fault("invalid NVMe namespace list");
                }
                previous = id;
            }
            if (!admin(6, id, dma_.bus(identify), 0))
            {
                return Status::io_error("NVMe identify namespace");
            }
            const auto* ns = dma_.data(identify);
            const u32 format = (ns[26] & 15) | ((ns[26] >> 1) & 48);
            const auto* descriptor = ns + 128 + 4 * format;
            const auto blocks = qword(ns);
            if (!blocks || !qword(ns + 8) || format > ns[25] || word(descriptor) || (ns[29] & 7)
                || (descriptor[2] != 9 && descriptor[2] != 12) || (descriptor[2] == 12 && blocks > (~u64{} >> 3)))
            {
                continue;
            }
            Media item{id, 1u << descriptor[2], blocks, !(ns[99] & 1)};
            __builtin_memcpy(item.model, model_, sizeof(model_));
            if (recovering
                && (found >= count || media[found] != item || __builtin_memcmp(identity_[found], ns + 104, 24)))
            {
                return Status::io_error("NVMe namespace changed");
            }
            if (!recovering)
            {
                media[found] = item;
                __builtin_memcpy(identity_[found], ns + 104, 24);
            }
            ++found;
        }
        if (recovering && found != count)
        {
            return Status::io_error("NVMe namespace disappeared");
        }
        count = found;
        return {};
    }

    Status start(bool recovering)
    {
        for (u32 id = 0; id <= capacity_; ++id)
        {
            auto& q = queues_[id];
            const u16 next = q.next;
            q = {};
            q.next = next;
            q.base = id ? bounce + batch * payload + (id - 1) * 2 * page : 0;
            __builtin_memset(dma_.data(q.base), 0, 2 * page);
        }
        io.write(aqa, (entries_ - 1) * 0x10001);
        for (u32 reg : {asq, acq})
        {
            const auto addr = dma_.bus(reg == asq ? 0 : page);
            io.write(reg, static_cast<u32>(addr));
            io.write(reg + 4, static_cast<u32>(addr >> 32));
        }
        enabled_ = true;
        io.write(intms, 1);
        io.write(cc, 0x460001);
        if (!io.wait([&] { return (io.read(csts) & 3) != 0; }, ready_ns_) || (io.read(csts) & 3) != 1)
        {
            return Status::io_error("NVMe enable");
        }
        if (!admin(6, 0, dma_.bus(identify), 1))
        {
            return Status::io_error("NVMe identify controller");
        }
        const auto* ctrl = dma_.data(identify);
        __builtin_memcpy(model_, ctrl + 24, sizeof(model_));
        namespaces_ = dword(ctrl + 516);
        const auto mdts = ctrl[77];
        chunk_ = mdts == 1 ? 2 * page : payload;
        const u32 rtd3 = dword(ctrl + 88);
        shutdown_ns_ = rtd3 > 5'000'000 ? u64{rtd3} * 1000 : 5000 * ms;
        if (auto status = discover(recovering); !status)
        {
            return status;
        }
        return recovering ? create_pairs() : Status{};
    }

    Status create_pairs()
    {
        auto granted = admin(9, 0, 0, 7, (wanted_ - 1) * 0x10001);
        if (!granted)
        {
            return granted.status();
        }
        pairs_ = (granted.value() & 0xffff) >= wanted_ - 1 && (granted.value() >> 16) >= wanted_ - 1 ? wanted_ : 1;
        for (u32 id = 1; id <= pairs_; ++id)
        {
            const u32 spec = id | ((entries_ - 1) << 16);
            if (!admin(5, 0, dma_.bus(queues_[id].base + page), spec, 3)
                || !admin(1, 0, dma_.bus(queues_[id].base), spec, (id << 16) | 1))
            {
                return Status::io_error("NVMe create I/O queues");
            }
        }
        live = true;
        return {};
    }

    Memory dma_{};
    Queue queues_[max_pairs + 1]{};
    u8 identity_[disk_limit][24]{};
    u32 cpu_queue_[32]{}, capacity_{};
    u32 entries_{}, stride_{}, wanted_{}, pairs_{}, namespaces_{};
    usize chunk_{};
    u64 ready_ns_{}, shutdown_ns_{};
    bool enabled_{};
};
} // namespace os::drivers::storage
