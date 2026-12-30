// Hosted register models. Bus addresses never point at host objects.
#include "drivers/storage/ahci.hpp"
#include "drivers/storage/module.hpp"
#include "drivers/storage/nvme.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace
{
using namespace os::drivers::storage;
using os::drivers::DiskDriver;
DiskDriver* published{};
bool reject{};
unsigned slot_allocations{};

void put(u8* p, u64 value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i)
    {
        p[i] = static_cast<u8>(value);
        value >>= 8;
    }
}

struct Function
{
    inline static unsigned remaining{};
    u8 number{32};
    unsigned permissions{};
    bool window{}, refuse{}, gone{};

    ok::Status find_class(u8 base, u8 sub, u8 interface, usize index)
    {
        assert(base == 1 && sub == 8 && interface == 2 && index == 0);
        if (!remaining)
        {
            return Status::not_found();
        }
        number = 40 - 8 * --remaining;
        return {};
    }

    Status configure_bars()
    {
        window = true;
        return {};
    }

    u32 config32(unsigned offset) const
    {
        return gone ? ~u32{} : offset == 4 ? permissions : offset == 8 ? 0x1080200 : offset == 16 ? 0x1004 : 0;
    }

    bool pending_window() const
    {
        return window;
    }

    Status restore_window()
    {
        assert(!permissions);
        window = false;
        return {};
    }

    Status disable_bus_master()
    {
        return disable();
    }

    Status disable()
    {
        permissions = 0;
        return {};
    }

    u8 devfn() const
    {
        return number;
    }

    uptr bar(unsigned index) const
    {
        return index ? 0 : 0x1000;
    }

    u32 bar_size(unsigned) const
    {
        return 0x4000;
    }

    Status command(u16 value)
    {
        assert(value == 0x406);
        permissions = value;
        return refuse ? Status::fault() : Status{};
    }
};

enum class Fault
{
    none,
    error,
    timeout,
    wrong_id,
    remove
};

template <class Model>
struct Machine
{
    NativeModuleContext context{};
    Function pci{};
    uptr base{};
    Fault fault{};
    bool gate{}, high{}, stalled{};
    unsigned delay_ticks{}, reversed{}, late{}, flushes{}, resets{}, width{};
    inline static unsigned allocations{};
    std::vector<DmaCoherentBuffer> memory;

    bool irq{}, pending{}, refuse{}, remote_completion{};
    std::atomic<unsigned> notifications{};
    unsigned interrupts{};
    u64 time{};
    void* owner{};
    void (*handler)(void*){};

    Result<u64> now() const
    {
        return time;
    }

    template <class Controller>
    bool bind(Controller& controller)
    {
        assert(gate);
        owner = &controller;
        handler = [](void* context) { static_cast<Controller*>(context)->interrupt(); };
        return irq = !refuse;
    }

    Status detach()
    {
        pending = irq = false;
        return {};
    }

    bool service(const os::drivers::detail::DeviceSignal* = nullptr)
    {
        if (irq && pending)
        {
            ++interrupts;
            pending = false;
            handler(owner);
        }
        return true;
    }

    template <class Ready>
    bool service_queue(Ready ready)
    {
        if (remote_completion)
        {
            remote_completion = false;
            smp::ScopedHostedCpu remote(1);
            assert(pending && service());
            // The other poller consumed the signal. Only the slot is ready.
            assert(ready());
            return true;
        }
        return ready() || service();
    }

    bool service(const os::drivers::detail::DeviceSignal& signal)
    {
        return service(&signal);
    }

    Result<DmaCoherentBuffer> allocate(usize bytes, unsigned bits)
    {
        assert(!pci.permissions);
        width = bits;
        const u64 address = (bits == 64 || high ? 0x1'0000'0000ull : 0) + (memory.size() + 1) * 0x100000;
        auto* p = std::aligned_alloc(page, bytes);
        assert(p);
        ++allocations;
        memory.push_back({p, address, {}, bytes});
        return memory.back();
    }

    Status release(const DmaCoherentBuffer& buffer)
    {
        assert(!pci.permissions && allocations);
        --allocations;
        std::free(buffer.cpu);
        return {};
    }

    u8* pointer(u64 bus, usize bytes)
    {
        for (auto m : memory)
        {
            if (bus >= m.bus && bytes <= m.size && bus - m.bus <= m.size - bytes)
            {
                return static_cast<u8*>(m.cpu) + (bus - m.bus);
            }
        }
        std::abort();
    }

    template <class F>
    Status locked(F fn, bool = false)
    {
        if (gate)
        {
            return Status::busy();
        }
        gate = true;
        auto status = fn();
        gate = false;
        return status;
    }

    template <class Ready>
    Status wait(Ready ready, u64 timeout, bool irq = false)
    {
        assert(timeout && (!irq || gate));
        for (unsigned i = 0; i < 12; ++i)
        {
            if (ready())
            {
                return {};
            }
            if (i > 1)
            {
                static_cast<Model*>(this)->step();
                if (irq)
                {
                    service();
                }
            }
            ++delay_ticks;
        }
        return Status::io_error("model deadline");
    }

    Status delay(u64 ns)
    {
        assert(ns >= ms);
        return {};
    }
};

struct Express : Machine<Express>
{
    struct Ring
    {
        u64 sq{}, cq{};
        u32 read{}, tail{}, write{}, phase{1};
    } queues[17]{};

    u32 regs[16]{};
    std::atomic<u32> current{}, last_queue{};
    u32 grants{16}, pairs{}, mdts{};
    bool notified{}, stuck_enable{}, new_identity{};
    unsigned fua{}, lists{}, wraps{};
    std::array<u8, 128 * 1024> contents{};

    Express()
    {
        regs[0] = 0x01000007;
        regs[1] = 0x21; // 8-byte doorbell stride
        regs[2] = 0x10400;
    }

    u32 cpu() const
    {
        return smp::current_cpu();
    }

    u32 read(u32 offset) const
    {
        return regs[offset / 4];
    }

    u64 addr(u32 offset) const
    {
        return read(offset) | (u64{read(offset + 4)} << 32);
    }

    void write(u32 offset, u32 value)
    {
        if (offset >= 0x1000)
        {
            assert(!(offset % 8));
            if (!(offset & 8))
            {
                const auto id = (offset - 0x1000) / 16;
                current = id;
                assert(id <= pairs && queues[id].sq && queues[id].cq);
                queues[id].tail = value;
                if (id)
                {
                    last_queue = id;
                    assert(irq || refuse);
                    ++notifications;
                }
            }
            return;
        }
        regs[offset / 4] = value;
        if (offset != 0x14)
        {
            return;
        }
        if (!value)
        {
            if (stalled)
            {
                return;
            }
            if (fault == Fault::timeout)
            {
                // DMA until RDY falls, including a very late completion.
                fault = Fault::none;
                step();
                ++late;
            }
            ++resets;
            regs[7] = 0;
            current = pairs = 0;
            for (auto& q : queues)
            {
                q = {};
            }
        }
        else if (value & 0x4000)
        {
            notified = true;
            regs[7] = 9;
        }
        else
        {
            assert(pci.permissions && value == 0x460001 && read(0x24) == 0x70007);
            assert(addr(0x28) > UINT32_MAX && addr(0x30) == addr(0x28) + page);
            queues[0].sq = addr(0x28);
            queues[0].cq = addr(0x30);
            if (!stuck_enable)
            {
                regs[7] = 1;
            }
        }
    }

    u32 admin(u8* command)
    {
        const auto op = command[0];
        const u32 spec = dword(command + 40), value = dword(command + 44);
        const auto target = qword(command + 24);
        if (op == 6)
        {
            auto* p = pointer(target, page);
            std::memset(p, 0, page);
            if (spec == 1)
            {
                std::memcpy(p + 24, "Test NVMe", 9);
                put(p + 516, 11, 4);
                p[77] = mdts;
            }
            else if (spec == 2)
            {
                put(p, 1, 4);
                put(p + 4, 7, 4);
                put(p + 8, 11, 4);
            }
            else
            {
                const auto id = dword(command + 4);
                assert(!spec && (id == 1 || id == 7 || id == 11));
                put(p, 1ull << 34, 8);
                put(p + 8, 1ull << 34, 8);
                p[104] = id + new_identity;
                p[130] = id == 7 ? 12 : 9;
                p[128] = id == 11 ? 8 : 0;
            }
        }
        else if (op == 9)
        {
            assert(spec == 7 && (value == 0x10001 || !value));
            return (grants - 1) * 0x10001;
        }
        else
        {
            auto id = spec & 0xffff;
            assert(id && id <= grants && (spec >> 16) == 7 && !(target % page));
            if (op == 5)
            {
                assert(value == 3);
                queues[id].cq = target;
            }
            else
            {
                assert(op == 1 && queues[id].cq && value == ((id << 16) | 1));
                queues[id].sq = target;
                pairs = id;
            }
        }
        return 0;
    }

    void transfer(u8* cmd)
    {
        if (!cmd[0])
        {
            ++flushes;
            return;
        }
        const usize bytes = dword(cmd + 4) == 7 ? 4096 : 512;
        const usize length = (word(cmd + 48) + 1) * bytes;
        const auto block = qword(cmd + 40);
        const auto start = block * bytes % contents.size();
        assert(length <= (mdts == 1 ? 8192 : 16384));
        if (cmd[0] == 1 && (dword(cmd + 48) & (1u << 30)))
        {
            ++fua;
        }
        if (length > 8192)
        {
            ++lists;
        }
        for (usize at = 0; at < length; at += page)
        {
            const auto p2 = qword(cmd + 32);
            const auto address = !at              ? qword(cmd + 24)
                                 : length <= 8192 ? p2
                                                  : qword(pointer(p2 + (at / page - 1) * 8, 8));
            auto n = std::min(length - at, page);
            assert(start + at + n <= contents.size() && !(address % page));
            auto* data = pointer(address, n);
            if (cmd[0] == 1)
            {
                std::memcpy(contents.data() + start + at, data, n);
            }
            else
            {
                assert(cmd[0] == 2);
                std::memcpy(data, contents.data() + start + at, n);
            }
        }
    }

    void step()
    {
        auto& q = queues[current];
        if (fault == Fault::timeout || q.read == q.tail)
        {
            return;
        }
        const auto pending = (q.tail + 8 - q.read) % 8;
        reversed += pending > 1;
        for (u32 i = pending; i; --i)
        {
            auto* cmd = pointer(q.sq + 64 * ((q.read + i - 1) % 8), 64);
            auto* entry = pointer(q.cq + 16 * q.write, 16);
            if (!current)
            {
                put(entry, admin(cmd), 4);
            }
            else if (fault == Fault::none)
            {
                transfer(cmd);
            }
            put(entry + 8, q.tail | (current << 16), 4);
            put(entry + 12, word(cmd + 2) + (fault == Fault::wrong_id), 2);
            put(entry + 14, (fault == Fault::error ? 4 : 0) | q.phase, 2);
            fault = Fault::none;
            if (++q.write == 8)
            {
                ++wraps;
                q.phase ^= 1;
                q.write = 0;
            }
        }
        q.read = q.tail;
        if (current && irq)
        {
            this->pending = true;
        }
    }
};

void nvme_tests()
{
    smp::ScopedHostedCpu cpu(2);
    using Device = Nvme<Express>;
    Device device;
    auto& io = device.io;
    assert(!device.initialize(0x1008) && !io.pci.permissions);
    assert(device.initialize(0x4000) && device.activate(5));
    assert(device.count == 2 && io.pairs == 2 && io.width == 64);
    Volume<Device> first, second;
    assert(first.attach(device, device.media[0]).name == "nvme32n1");
    const auto disk = second.attach(device, device.media[1]);
    assert(disk.model.starts_with("Test NVMe"));
    assert(disk.name == "nvme32n7" && disk.logical_bytes == 4096 && second.geometry().block_count == 1ull << 37);
    std::array<std::byte, 65536> data{}, out{};
    for (usize i = 0; i < data.size(); ++i)
    {
        data[i] = std::byte(i / 512);
    }
    assert(first.write_blocks(0, data) && first.read_blocks(0, out) && data == out);
    assert(io.fua == 4 && io.lists == 8 && io.reversed == 2 && io.last_queue == 2 && io.wraps);
    std::array<std::byte, 512> part{};
    part.fill(std::byte{99});
    assert(second.write_blocks(2, part) && second.flush());
    assert(io.contents[511] == 0 && io.contents[1023] == 1 && io.contents[1024] == 99 && io.contents[1536] == 3);
    assert(!first.write_blocks(~u64{}, data) && !second.read_blocks(0, std::span(part).first(511)));
    assert(first.read_blocks(1ull << 33, part) && io.flushes == 1);
    for (auto fault : {Fault::error, Fault::wrong_id, Fault::timeout})
    {
        const auto resets = io.resets;
        io.fault = fault;
        part.fill(std::byte{42});
        assert(!first.read_blocks(0, part) && part[0] == std::byte{42});
        assert(io.resets == resets + 1 && device.idle() && first.read_blocks(0, part) && part[0] == std::byte{});
    }
    assert(io.late == 1 && device.halt(true) && io.notified && !io.irq && !first.flush());
    assert(io.pci.disable() && device.release());
    Device single;
    single.io.grants = 1;
    single.io.mdts = 1;
    assert(single.initialize(0x4000) && single.activate(5) && single.io.pairs == 1);
    first.attach(single, single.media[0]);
    assert(first.write_blocks(0, data) && !single.io.lists);
    single.io.new_identity = true;
    single.io.fault = Fault::timeout;
    assert(!first.flush() && !single.live && !first.flush());
    assert(single.halt(false) && single.io.pci.disable() && single.release());
    Device stuck;
    stuck.io.stuck_enable = true;
    assert(!stuck.initialize(0x4000) && !stuck.live);
    assert(stuck.halt(false) && stuck.io.pci.disable() && stuck.release());
    Device dead;
    assert(dead.initialize(0x4000) && dead.activate(1));
    first.attach(dead, dead.media[0]);
    dead.io.stalled = true;
    dead.io.fault = Fault::timeout;
    assert(!first.flush() && !dead.live && !dead.halt(false) && Express::allocations);
    dead.io.stalled = false;
    assert(dead.halt(false) && dead.io.pci.disable() && dead.release() && !Express::allocations);
}

struct Sata : Machine<Sata>
{
    u32 regs[0x300 / 4]{};
    bool wrong_serial{}, stuck_stop{}, short_dma{}, no_flush{}, lba28{};
    unsigned queued{}, plain{}, identifies{}, handoffs{}, busy{}, outstanding{};
    std::array<u8, 65536> contents{};

    Sata()
    {
        regs[0] = (1u << 30) | (3u << 8) | 2;
        regs[3] = 7;
        regs[9] = regs[10] = 1;
        for (u32 base : {0x100, 0x180, 0x200})
        {
            regs[(base + 0x28) / 4] = 3;
            regs[(base + 0x24) / 4] = base == 0x180 ? 0xeb140101 : 0x101;
        }
    }

    u32 read(u32 offset) const
    {
        return regs[offset / 4];
    }

    u64 address(u32 reg) const
    {
        return read(reg) | (u64{read(reg + 4)} << 32);
    }

    void write(u32 offset, u32 value)
    {
        auto& reg = regs[offset / 4];
        if (offset == 0x28)
        {
            assert(value & 2);
            reg = 2;
            ++handoffs;
        }
        else if (offset == 4)
        {
            assert(value & 0x80000000);
            reg = value & ~1u;
        }
        else if (offset == 8 || offset % 128 == 16 || offset % 128 == 48)
        {
            reg &= ~value;
        }
        else if (offset % 128 == 0x18)
        {
            const auto base = offset - 0x18;
            if ((value & 1))
            {
                assert((value & 16) && pci.permissions && address(base + 8) == address(base) + 1024);
            }
            if (!(value & 1) && !stuck_stop)
            {
                if (fault == Fault::timeout && outstanding)
                {
                    // A late device write is possible until CR clears.
                    const auto table = qword(pointer(address(base) + 8, 8));
                    std::memset(pointer(qword(pointer(table + 128, 8)), 512), 0xee, 512);
                    ++late;
                    fault = Fault::none;
                }
                regs[(base + 0x38) / 4] = regs[(base + 0x34) / 4] = outstanding = 0;
                value &= ~0x8000u;
            }
            assert((value & 16) || !(value & 0x8000));
            reg = (value & ~0x4000u) | ((value & 16) ? 0x4000u : 0) | ((value & 1) ? 0x8000u : 0);
        }
        else if (offset % 128 == 0x2c)
        {
            if (value & 1)
            {
                assert(!(read(offset - 0x14) & 1));
                ++resets;
            }
            regs[(offset - 4) / 4] = (value & 1) ? 1 : 3;
            regs[(offset - 12) / 4] = 0;
            reg = value;
        }
        else if (offset % 128 == 0x34 || offset % 128 == 0x38)
        {
            assert(value && !(value & (value - 1)) && !(reg & value));
            reg |= value;
            if (offset % 128 == 0x38)
            {
                busy = offset - 0x38;
                outstanding |= value;
                ++notifications;
                assert(busy != 0x180);
                if (read(offset - 4) & value)
                {
                    reg &= ~value;
                }
            }
        }
        else
        {
            reg = value;
        }
    }

    void step()
    {
        if (!outstanding || fault == Fault::timeout)
        {
            return;
        }
        const u32 status = fault == Fault::remove ? 64 : fault == Fault::error ? 1u << 30 : read(busy + 0x34) ? 8 : 1;
        regs[(busy + 16) / 4] |= status;
        if ((read(4) & 2) && (read(busy + 20) & status))
        {
            regs[2] |= 1u << ((busy - 0x100) / 128);
            pending = true;
        }
        if (fault == Fault::remove)
        {
            regs[(busy + 0x28) / 4] = 0;
            fault = Fault::none;
            return;
        }
        if (fault == Fault::error)
        {
            regs[(busy + 16) / 4] |= 1u << 30;
            fault = Fault::none;
            return;
        }
        unsigned slot = 31 - __builtin_clz(outstanding);
        reversed += slot > 0;
        const u32 bit = 1u << slot;
        auto* header = pointer(address(busy) + 32 * slot, 32);
        const auto* f = pointer(qword(header + 8), 144);
        assert(f[0] == 0x27 && f[1] == 0x80 && (header[0] & 31) == 5);
        const auto op = f[2];
        if (op == 0xe7 || op == 0xea)
        {
            assert(!word(header + 2) && !(read(busy + 0x34) & bit) && op == (lba28 ? 0xe7 : 0xea));
            ++flushes;
        }
        else
        {
            assert(word(header + 2) == 1);
            const usize length = dword(f + 140) + 1;
            auto* data = pointer(qword(f + 128), length);
            if (op == 0xec)
            {
                ++identifies;
                assert(length == 512);
                std::memset(data, 0, 512);
                std::memcpy(data + 54, "eTtsASAT", 8);
                put(data, busy == 0x100 ? 0x40 : 0x80, 2);
                put(data + 20, 123 + wrong_serial, 2);
                put(data + 98, 0x300, 2);
                put(data + 166, 0x4000 | (lba28 ? 0 : 0x400) | (no_flush ? 0 : 0x3000), 2);
                put(data + 200, 1ull << 34, 8);
                put(data + 120, 1u << 28, 4);
                put(data + 152, busy == 0x100 ? 256 : 0, 2);
                put(data + 150, 3, 2);
            }
            else
            {
                const bool writing = header[0] & 64;
                if (op == 0x60 || op == 0x61)
                {
                    ++queued;
                    assert((read(busy + 0x34) & bit) && !(read(busy + 0x38) & bit));
                    assert(f[12] == slot * 8 && f[3] * 512u == length && !f[11] && op == (writing ? 0x61 : 0x60));
                }
                else
                {
                    ++plain;
                    assert(!read(busy + 0x34) && !slot && word(f + 12) * 512u == length);
                    assert(op == (lba28 ? (writing ? 0xca : 0xc8) : (writing ? 0x35 : 0x25)));
                }
                const auto start = f[4] * 512u;
                assert(start + length <= contents.size() && f[7] & 64);
                if (writing)
                {
                    std::memcpy(contents.data() + start, data, length);
                }
                else
                {
                    std::memcpy(data, contents.data() + start, length);
                }
            }
            put(header + 4, length - short_dma, 4);
        }
        outstanding &= ~bit;
        regs[(busy + 0x34) / 4] &= ~bit;
        regs[(busy + 0x38) / 4] &= ~bit;
    }
};

void sata_tests()
{
    using Device = Ahci<Sata>;
    Device device;
    auto& io = device.io;
    assert(device.initialize(0x280) && device.idle() && device.count == 2);
    assert(io.handoffs == 1 && io.width == 32 && io.identifies == 2);
    Volume<Device> first, second;
    assert(first.attach(device, device.media[0]).name == "sata32p0");
    const auto sata = second.attach(device, device.media[1]);
    assert(sata.name == "sata32p2" && sata.model.starts_with("TestSATA"));
    assert(sata.removable && !device.media[0].removable);
    std::array<std::byte, 16384> bytes{}, out{};
    for (usize i = 0; i < bytes.size(); ++i)
    {
        bytes[i] = std::byte(i / 1024);
    }
    assert(first.write_blocks(0, bytes) && first.read_blocks(0, out) && bytes == out);
    assert(io.queued == 8 && io.reversed && !io.plain && first.flush());
    assert(second.write_blocks(0, bytes) && second.read_blocks(0, out) && second.flush());
    assert(io.plain == 2 && io.flushes == 2);
    for (auto fault : {Fault::error, Fault::timeout})
    {
        io.fault = fault;
        const auto before = io.resets;
        out.fill(std::byte{0x77});
        assert(!first.read_blocks(0, out) && out.front() == std::byte{0x77});
        assert(io.resets == before + 1 && device.idle() && first.read_blocks(0, out) && out == bytes);
    }
    assert(io.late == 1);
    io.fault = Fault::remove;
    assert(!first.flush() && !first.read_blocks(0, out));
    io.regs[0x128 / 4] = 3;
    const auto held = io.pointer(io.address(0x100) + page, 512);
    held[0] = 0xa5;
    assert(!first.write_blocks(0, bytes) && held[0] == 0xa5);
    assert(first.flush().code() == StatusCode::no_device && second.flush());
    // The disk that left has no work, and the other may hold the root.
    assert(device.idle());
    io.wrong_serial = true;
    io.fault = Fault::error;
    assert(!second.flush() && !second.flush());
    assert(device.halt(true) && io.pci.disable() && device.release());
    Device old;
    old.io.regs[0] = 0x80000002;
    old.io.lba28 = true;
    assert(old.initialize(0x280) && old.io.width == 64);
    first.attach(old, old.media[0]);
    assert(first.write_blocks(0, bytes) && old.io.plain && first.flush());
    old.io.short_dma = true;
    assert(!first.read_blocks(0, bytes));
    old.io.stuck_stop = true;
    assert(!old.halt(true));
    old.io.stuck_stop = false;
    assert(old.halt(true) && old.io.pci.disable() && old.release());
    Device above;
    above.io.high = true;
    assert(!above.initialize(0x280) && !above.io.pci.permissions && above.release());
    Device readonly;
    readonly.io.no_flush = true;
    assert(readonly.initialize(0x280));
    first.attach(readonly, readonly.media[0]);
    assert(!first.geometry().writable && !first.write_blocks(0, bytes) && !first.flush());
    assert(readonly.halt(true) && readonly.io.pci.disable() && readonly.release() && !Sata::allocations);
}

void done(driver::BlockQueue& queue, u64 tag)
{
    auto result = queue.poll_tag(tag);
    assert(result && result.value());
    assert(!queue.poll_tag(tag));
}

void pending(driver::BlockQueue& queue, u64 tag)
{
    auto result = queue.poll_tag(tag);
    assert(result && !result.value());
}

void nvme_tags()
{
    using Device = Nvme<Express>;
    Device controller;
    auto& io = controller.io;
    assert(controller.initialize(0x4000) && controller.activate(5));
    Volume<Device> first, second;
    first.attach(controller, controller.media[0]);
    second.attach(controller, controller.media[1]);
    auto& queue = *first.block_queue();
    auto& large = *second.block_queue();
    assert(queue.limits().depth == 14 && queue.limits().bytes == 16384 && queue.limits().fua);
    std::array<std::byte, 512> buffers[14]{};
    u64 tags[14]{};
    for (unsigned i = 0; i < 14; ++i)
    {
        smp::ScopedHostedCpu cpu(i % 2 ? 2 : 0);
        io.contents[i * 512] = i + 1;
        // Once bound, the control gate is not on the enqueue path.
        io.gate = i != 0;
        auto tag = queue.submit({Kind::read, i, buffers[i]});
        io.gate = false;
        assert(tag && io.last_queue == (i % 2) + 1);
        tags[i] = tag.value();
        pending(queue, tags[i]);
    }
    assert(!queue.submit({Kind::read, 0, buffers[0]}) && !large.poll_tag(tags[0]));
    assert(!first.flush() && !controller.idle() && !queue.submit({Kind::flush}));
    io.fault = Fault::error;
    io.step();
    smp::ScopedHostedCpu another(3);
    pending(queue, tags[0]);
    assert(io.notifications == 14 && io.interrupts == 1);
    done(queue, tags[1]);
    assert(!queue.poll_tag(tags[13]) && buffers[13][0] == std::byte{});
    io.current = 1;
    io.step();
    for (unsigned i = 0; i < 13; ++i)
    {
        if (i != 1)
        {
            done(queue, tags[i]);
        }
        assert(buffers[i][0] == std::byte(i + 1));
    }
    assert(io.interrupts == 2 && controller.idle());
    std::printf("NVMe requests=14 notifications=%u interrupts=%u\n", io.notifications.load(), io.interrupts);
    std::atomic<unsigned> waiting{};
    auto submit = [&](unsigned i)
    {
        smp::ScopedHostedCpu cpu(i * 2);
        ++waiting;
        while (waiting.load() != 2)
        {
            std::this_thread::yield();
        }
        tags[i] = queue.submit({Kind::read, i, buffers[i]}).value();
    };
    io.gate = true;
    std::thread remote(submit, 1);
    submit(0);
    remote.join();
    io.gate = false;
    for (u32 i : {1, 0})
    {
        assert(((tags[i] >> 3) & 31) == i);
        io.current = i + 1;
        io.step();
        done(queue, tags[i]);
    }
    std::array<std::byte, 16384> big{};
    auto write = queue.submit({Kind::write, 0, {}, big, true});
    assert(write && !queue.submit({Kind::read, 0, buffers[0]}) && !large.submit({Kind::flush}));
    io.step();
    io.remote_completion = true;
    done(queue, write.value());
    assert(!io.remote_completion && io.lists == 1 && io.fua == 1);
    auto partial = large.submit({Kind::write, 1, {}, buffers[0]});
    assert(partial && !large.submit({Kind::write, 2, {}, buffers[1]}));
    io.step();
    pending(large, partial.value());
    io.step();
    done(large, partial.value());
    assert(io.contents[512] == 1 && !io.contents[513] && !io.contents[1024] && io.fua == 1);
    auto flush = queue.submit({Kind::flush});
    assert(flush && !queue.submit({Kind::write, 2, {}, buffers[0]}));
    io.step();
    done(queue, flush.value());
    auto lost = queue.submit({Kind::read, 0, buffers[0]});
    auto other = queue.submit({Kind::read, 1, buffers[1]});
    io.time += os::drivers::detail::request_deadline_ns;
    io.fault = Fault::timeout;
    assert(!queue.poll_tag(lost.value()));
    assert(io.late == 1 && !queue.poll_tag(other.value()) && !queue.poll_tag(lost.value()));
    assert(buffers[0][0] == std::byte{1} && buffers[1][0] == std::byte{2});
    auto next = queue.submit({Kind::read, 1, buffers[0]});
    assert(next && next.value() != lost.value());
    pending(queue, next.value());
    io.step();
    done(queue, next.value());
    auto last = queue.submit({Kind::read, 1, buffers[0]});
    assert(last && second.flush().code() == StatusCode::busy);
    // A controller failure or disconnect is visible before the next poll.
    io.regs[0x1c / 4] = 3;
    assert(second.flush().code() == StatusCode::io_error);
    io.regs[0x1c / 4] = ~u32{};
    assert(large.submit({Kind::flush}).status().code() == StatusCode::no_device);
    io.regs[0x1c / 4] = 1;
    assert(controller.halt(true));
    assert(second.flush().code() == StatusCode::no_device);
    assert(queue.submit({Kind::flush}).status().code() == StatusCode::no_device);
    assert(!queue.poll_tag(last.value()));
    assert(io.pci.disable() && controller.release());
}

void sata_tags()
{
    using Device = Ahci<Sata>;
    Device controller;
    auto& io = controller.io;
    assert(controller.initialize(0x280));
    Volume<Device> first, second;
    first.attach(controller, controller.media[0]);
    second.attach(controller, controller.media[1]);
    auto& queue = *first.block_queue();
    auto& plain = *second.block_queue();
    assert(
        queue.limits().depth == 4 && queue.limits().bytes == 8192 && !queue.limits().fua && plain.limits().depth == 1
    );
    std::array<std::byte, 512> buffers[4]{};
    u64 tags[4]{};
    assert(!queue.submit({Kind::write, 1, {}, buffers[0], true}));
    io.notifications = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        smp::ScopedHostedCpu cpu(i);
        io.contents[i * 512] = i + 1;
        auto tag = queue.submit({Kind::read, i, buffers[i]});
        assert(tag && (tag.value() & 31) == i);
        tags[i] = tag.value();
    }
    assert(io.outstanding == 15 && !io.read(0x138) && !controller.idle());
    assert(!queue.submit({Kind::read, 0, buffers[0]}) && !queue.submit({Kind::flush}) && !first.flush());
    pending(queue, tags[3]);
    io.step();
    io.step();
    pending(queue, tags[0]);
    done(queue, tags[2]);
    done(queue, tags[3]);
    io.step();
    io.step();
    done(queue, tags[0]);
    done(queue, tags[1]);
    assert(io.notifications == 4 && io.interrupts == 2);
    std::printf("AHCI requests=4 notifications=%u interrupts=%u\n", io.notifications.load(), io.interrupts);
    for (unsigned i = 0; i < 4; ++i)
    {
        assert(buffers[i][0] == std::byte(i + 1));
    }
    auto write = plain.submit({Kind::write, 0, {}, buffers[2]});
    assert(write && !plain.submit({Kind::read, 0, buffers[0]}));
    io.step();
    done(plain, write.value());
    assert(io.contents[0] == 3);
    auto flush = queue.submit({Kind::flush});
    assert(flush && !queue.submit({Kind::read, 0, buffers[0]}));
    io.step();
    done(queue, flush.value());
    for (auto fault : {Fault::error, Fault::timeout, Fault::remove})
    {
        auto a = queue.submit({Kind::read, 0, buffers[0]});
        auto b = queue.submit({Kind::read, 0, buffers[1]});
        assert(a && b);
        io.fault = fault;
        io.step();
        if (fault == Fault::timeout)
        {
            io.time += os::drivers::detail::request_deadline_ns;
        }
        if (fault == Fault::remove)
        {
            assert(first.flush().code() == StatusCode::no_device);
        }
        if (fault == Fault::error)
        {
            assert(first.flush().code() == StatusCode::io_error);
        }
        assert(!queue.poll_tag(b.value()) && !queue.poll_tag(a.value()));
        assert(buffers[0][0] == std::byte{1} && buffers[1][0] == std::byte{2});
    }
    assert(io.late == 1 && !queue.submit({Kind::flush}));
    auto last = plain.submit({Kind::read, 0, buffers[0]});
    assert(last && controller.halt(true));
    assert(second.flush().code() == StatusCode::no_device);
    assert(!plain.poll_tag(last.value()));
    assert(io.pci.disable() && controller.release());
}

template <class Device>
void unbound()
{
    Device device;
    auto& io = device.io;
    io.refuse = true;
    assert(device.initialize(0x4000));
    if constexpr (requires { device.activate(1); })
    {
        assert(device.activate(1));
    }
    Volume<Device> disk;
    disk.attach(device, device.media[0]);
    std::array<std::byte, 512> bytes{};
    io.contents[0] = 123;
    auto tag = disk.submit({Kind::read, 0, bytes});
    assert(tag);
    pending(disk, tag.value());
    io.step();
    done(disk, tag.value());
    assert(bytes[0] == std::byte{123} && !io.interrupts);
    assert(device.halt(true) && io.pci.disable() && device.release());
}

void module_tests()
{
    Module<Nvme<Express>> owner;
    Function::remaining = 2;
    reject = true;
    assert(!owner.probe({}) && !published && owner.rollback() && !Express::allocations);
    Module<Nvme<Express>> accepted;
    Function::remaining = 2;
    reject = false;
    assert(accepted.probe({}) && published && published->activate(1));
    auto list = published->disks();
    assert(list.size() == 4 && list[0].name == "nvme32n1" && list[2].name == "nvme40n1");
    assert(published->shutdown_capability() && published->preflight_shutdown());
    auto& queue = *list[0].device->block_queue();
    auto tag = queue.submit({Kind::flush});
    assert(tag && !published->preflight_shutdown());
    assert(published->stop_shutdown() && !list[0].device->flush() && !list[2].device->flush());
    assert(!queue.poll_tag(tag.value()));
    assert(accepted.rollback() && !Express::allocations);
    // One controller is pulled and one has died. Neither stops the shutdown of
    // the third, and the stop reaches each of them.
    Module<Nvme<Express>> three;
    Function::remaining = 3;
    assert(three.probe({}) && published->activate(1));
    list = published->disks();
    assert(list.size() == 6);
    auto& dead = three.controllers[1].io;
    dead.stalled = true;
    dead.fault = Fault::timeout;
    assert(!list[2].device->flush() && list[2].device->flush().code() == StatusCode::no_device);
    three.controllers[0].io.pci.gone = true;
    assert(list[4].device->flush() && published->shutdown_capability() && published->preflight_shutdown());
    // A controller that may still write is part of the verdict.
    assert(!published->stop_shutdown() && three.controllers[2].io.notified && !list[4].device->flush());
    dead.stalled = false;
    three.controllers[0].io.pci.gone = false;
    assert(three.rollback() && !Express::allocations);
}
} // namespace

ok::Status ok::arch::initialize_clock()
{
    return {};
}

ok::Result<void*> ok::native_module_allocate(const NativeModuleContext&, usize bytes, AllocationContext)
{
    assert(bytes == sizeof(Transfer) || bytes == 4 * sizeof(Transfer));
    ++slot_allocations;
    return std::calloc(1, bytes);
}

ok::Status ok::native_module_free(const NativeModuleContext&, void* memory, usize bytes)
{
    assert(slot_allocations && bytes && memory);
    --slot_allocations;
    std::free(memory);
    return {};
}

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass kind,
    std::string_view name,
    std::string_view interface,
    void* object
)
{
    assert(kind == ModuleDeviceClass::block && name == "nvme" && interface == "os.driver.disks.v4");
    if (reject)
    {
        return Status::fault();
    }
    published = static_cast<DiskDriver*>(object);
    return {};
}

int main()
{
    nvme_tests();
    sata_tests();
    nvme_tags();
    sata_tags();
    unbound<Nvme<Express>>();
    unbound<Ahci<Sata>>();
    module_tests();
    assert(!slot_allocations);
}
