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

    static constexpr usize lane_bytes = 2 * page + (depth - 1) * payload;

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

    using Lock = smp::RankedSpinLock<smp::LockRank::device>;

    struct Slot : Transfer
    {
        u16 cid{};
        bool merged{};
    };

    struct Lane
    {
        mutable Lock lock{};
        Slot slots[depth - 1]{};
        u64 generation{};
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
        const usize bytes = bounce + batch * payload + capacity_ * lane_bytes;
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
        auto status = create_pairs();
        if (status)
        {
            assigned_ = pairs_;
            maximum_ = chunk_;
        }
        return status;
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

    BlockLimits limits(const Media& disk) const
    {
        if (!assigned_)
        {
            return {};
        }
        return {assigned_ * (entries_ - 1), maximum_ - (disk.bytes == page ? page : 0), disk.writable};
    }

    template <class Action>
    Status synchronous(const Media&, Action action)
    {
        return io.locked(
            [&]
            {
                close();
                auto status = admission();
                if (status)
                {
                    status = occupied() ? contended() : action();
                }
                open();
                return status;
            }
        );
    }

    Result<u64> submit(Transfer transfer)
    {
        auto now = io.now();
        if (!now)
        {
            return now.status();
        }
        if (transfer.exclusive)
        {
            Result<u64> result{Status::busy()};
            auto status = io.locked(
                [&]
                {
                    close();
                    if (auto st = admission(); !st)
                    {
                        result = st;
                    }
                    else if (occupied())
                    {
                        result = contended();
                    }
                    else
                    {
                        bind();
                        result = enqueue(transfer, now.value(), true);
                    }
                    open();
                    return Status{};
                },
                true
            );
            return status ? result : status;
        }
        if (!interrupts_.load())
        {
            auto status = io.locked(
                [&]
                {
                    bind();
                    return Status{};
                },
                true
            );
            if (!status)
            {
                return status;
            }
        }
        return enqueue(transfer, now.value(), false);
    }

    Result<bool> poll_tag(const Media& disk, u64 tag)
    {
        const u32 index = (tag >> 3) & 31;
        const usize slot = tag & 7;
        if (!tag || index >= assigned_ || slot >= entries_ - 1)
        {
            return Status::invalid_argument("invalid NVMe tag");
        }
        auto& lane = lanes_[index];
        auto& item = lane.slots[slot];
        bool driven = interrupts_.load();
        if (driven)
        {
            // A different poller can consume the controller latch after the IRQ
            // finishes our slot. Check the slot again after sampling the line.
            const auto ready = [&]
            {
                const Lock::Guard guard(lane.lock);
                return closed_.load() || item.tag != tag || item.disk != disk || !item.pending || item.merged
                       || fault_.load();
            };
            if (!ready())
            {
                driven = io.service_queue(ready);
            }
        }
        auto now = io.now();
        {
            const Lock::Guard guard(lane.lock);
            if (closed_.load())
            {
                return false;
            }
            if (item.tag != tag || item.disk != disk)
            {
                return Status::invalid_argument("unknown NVMe tag");
            }
            const bool timeout = item.pending && item.expired(now);
            if (item.pending && (!driven || timeout))
            {
                harvest(index);
            }
            if (!item.pending)
            {
                if (item.exclusive)
                {
                    exclusive_.store(0);
                }
                return item.take(dma_.data(buffer(index, slot) + item.skip));
            }
            if (!fault_.load() && !timeout)
            {
                if (item.merged)
                {
                    item.merged = item.merging = false;
                    send(index, slot);
                }
                return false;
            }
        }
        // A concurrent reset may already have retired this generation.
        Result<bool> result{false};
        static_cast<void>(io.locked(
            [&]
            {
                close();
                if (item.tag != tag)
                {
                    result = Status::invalid_argument("retired NVMe tag");
                }
                else
                {
                    if (item.pending)
                    {
                        live = false;
                        if (disable())
                        {
                            static_cast<void>(start(true));
                        }
                        retire();
                    }
                    if (item.exclusive)
                    {
                        exclusive_.store(0);
                    }
                    result = item.take(dma_.data(buffer(index, slot) + item.skip));
                }
                open();
                return Status{};
            }
        ));
        return result;
    }

    void interrupt()
    {
        io.write(intms, 1);
        if (closed_.load())
        {
            return;
        }
        for (u32 index = 0; index < assigned_; ++index)
        {
            const Lock::Guard guard(lanes_[index].lock);
            if (closed_.load() || !live)
            {
                return;
            }
            harvest(index);
        }
        if (!fault_.load())
        {
            io.write(intmc, 1);
        }
    }

    Status execute(const Media& disk, Op op, u64 lba, usize bytes)
    {
        const u32 assigned = cpu_queue_[io.cpu() & 31];
        const u32 qid = assigned && assigned <= pairs_ ? assigned : 1;
        auto& q = queues_[qid];
        u16 ids[batch]{};
        u32 issued = 0;
        const bool interrupts = bind();
        if (interrupts)
        {
            io.write(intmc, 1);
        }
        usize offset = 0;
        do
        {
            const usize size = bytes - offset < chunk_ ? bytes - offset : chunk_;
            auto cmd = command(disk, op, lba, size, bounce + offset, prps + issued * 64, true);
            lba += size / disk.bytes;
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
        // A controller that failed or left has no work. It must not hold back the
        // shutdown of another one.
        return !closed_.load() && !occupied();
    }

    Status halt(bool shutdown)
    {
        close();
        live = false;
        auto result = halt_closed(shutdown);
        retire();
        closed_.store(0);
        return result;
    }

    Status halt_closed(bool shutdown)
    {
        if (!enabled_)
        {
            return {};
        }
        io.write(intms, 1);
        if (auto status = io.detach(); !status)
        {
            return status;
        }
        interrupts_.store(0);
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
    bool bind()
    {
        if (!interrupts_.load() && live && io.bind(*this))
        {
            interrupts_.store(1);
            io.write(intmc, 1);
        }
        return interrupts_.load();
    }

    // Only control operations take the binding gate. Drain each short
    // critical section separately so no two device locks nest.
    void close()
    {
        closed_.store(1);
        for (u32 i = 0; i < assigned_; ++i)
        {
            const Lock::Guard guard(lanes_[i].lock);
        }
    }

    void open()
    {
        closed_.store(0);
        if (live && interrupts_.load() && !fault_.load())
        {
            io.write(intmc, 1);
        }
    }

    bool occupied() const
    {
        for (u32 i = 0; i < assigned_; ++i)
        {
            const Lock::Guard guard(lanes_[i].lock);
            for (const auto& item : lanes_[i].slots)
            {
                if (item.tag)
                {
                    return true;
                }
            }
        }
        return false;
    }

    void retire()
    {
        fault_.store(0);
        for (auto& lane : lanes_)
        {
            for (auto& item : lane.slots)
            {
                if (item.pending)
                {
                    item.finish(Status::io_error("NVMe queue retired"));
                }
            }
        }
    }

    // Under the control gate or an open lane. A retired tag or fence
    // can outlive the controller that owned it.
    Status admission() const
    {
        if (!live)
        {
            return Status::no_device("NVMe offline");
        }
        return fault_.load() ? Status::io_error("NVMe controller fault") : Status{};
    }

    // An owner may not yet have harvested the fault. Only sample CSTS
    // on contention, keeping the ordinary submission path free of MMIO reads.
    Status contended() const
    {
        const auto state = io.read(csts);
        if (state == ~u32{})
        {
            return Status::no_device("NVMe removed");
        }
        return (state & 3) == 1 ? Status::busy("NVMe queue in use") : Status::io_error("NVMe controller fault");
    }

    Result<u64> enqueue(Transfer transfer, u64 now, bool control)
    {
        const u32 cpu = cpu_queue_[io.cpu() & 31];
        u32 index = cpu && cpu <= assigned_ ? cpu - 1 : 0;
        for (u32 n = 0; n < assigned_; ++n)
        {
            auto& lane = lanes_[index];
            const Lock::Guard guard(lane.lock);
            if (!control && closed_.load())
            {
                return Status::busy("NVMe control operation");
            }
            if (auto st = admission(); !st)
            {
                return st;
            }
            if (lane.generation == (~u64{} >> 8))
            {
                return Status::overflow("NVMe tags exhausted");
            }
            if (exclusive_.load())
            {
                return contended();
            }
            for (usize slot = 0; slot < entries_ - 1; ++slot)
            {
                auto& item = lane.slots[slot];
                if (!item.tag)
                {
                    if (control)
                    {
                        exclusive_.store(1);
                    }
                    static_cast<Transfer&>(item) = transfer;
                    item.merged = false;
                    item.begin((++lane.generation << 8) | (index << 3) | slot, transfer.request, now);
                    send(index, slot);
                    return item.tag;
                }
            }
            if (n + 1 == assigned_)
            {
                return contended();
            }
            if (++index == assigned_)
            {
                index = 0;
            }
        }
        return Status::not_initialized("NVMe queues unavailable");
    }

    usize buffer(u32 index, usize slot) const
    {
        return queues_[index + 1].base + 2 * page + slot * payload;
    }

    Command command(const Media& disk, Op op, u64 lba, usize size, usize offset, usize list, bool fua)
    {
        Command cmd{};
        cmd.dw[0] = op == Op::flush ? 0 : op == Op::write ? 1 : 2;
        cmd.dw[1] = disk.id;
        if (size)
        {
            const u64 address = dma_.bus(offset);
            cmd.address(6, address);
            if (size > 2 * page)
            {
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
            cmd.dw[12] = (blocks - 1) | (op == Op::write && fua ? 1u << 30 : 0);
        }
        return cmd;
    }

    void send(u32 index, usize slot)
    {
        auto& q = queues_[index + 1];
        auto& item = lanes_[index].slots[slot];
        const auto offset = buffer(index, slot);
        auto kind = item.command(dma_.data(offset));
        auto op = kind == Kind::read ? Op::read : kind == Kind::write ? Op::write : Op::flush;
        auto cmd =
            command(item.disk, op, item.lba, item.bytes, offset, q.base + depth * 64 + slot * 64, item.request.fua);
        // A long-lived tag may span a full wrap of the CID counter.
        item.cid = static_cast<u16>(slot);
        post(q, cmd, item.cid);
        barrier();
        io.write(doors + 2 * (index + 1) * stride_, q.tail);
    }

    void harvest(u32 index)
    {
        auto& lane = lanes_[index];
        auto& q = queues_[index + 1];
        if ((io.read(csts) & 3) != 1)
        {
            fault_.store(1);
            return;
        }
        while (!fault_.load())
        {
            const auto* entry = reinterpret_cast<volatile u32*>(dma_.data(q.base + page + q.head * 16));
            const u32 last = little(entry[3]);
            if (((last >> 16) & 1) != q.phase)
            {
                break;
            }
            barrier();
            const u32 sq = little(entry[2]);
            Slot* found{};
            for (auto& item : lane.slots)
            {
                if (item.pending && !item.merged && item.cid == (last & 0xffff))
                {
                    found = &item;
                }
            }
            if (!found || (sq >> 16) != index + 1 || (sq & 0xffff) >= entries_)
            {
                fault_.store(1);
                break;
            }
            if (last & 0x0ffe0000)
            {
                found->finish(Status::io_error("NVMe command failed"));
            }
            else if (found->merging)
            {
                found->merged = true;
            }
            else
            {
                found->finish();
            }
            if (++q.head == entries_)
            {
                q.head = 0;
                q.phase ^= 1;
            }
            io.write(doors + (2 * index + 3) * stride_, q.head);
        }
    }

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
        post(q, cmd, id);
        return id;
    }

    void post(Queue& q, Command& cmd, u16 id)
    {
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
            q.base = id ? bounce + batch * payload + (id - 1) * lane_bytes : 0;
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
        if (recovering && (maximum_ != chunk_ || !create_pairs() || assigned_ != pairs_))
        {
            live = false;
            return Status::io_error("NVMe limits changed");
        }
        return {};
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

    Lane lanes_[max_pairs]{};
    std::atomic<u32> fault_{}, closed_{}, exclusive_{}, interrupts_{};
    u32 assigned_{};
    usize maximum_{};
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
