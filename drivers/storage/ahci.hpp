#pragma once
#include "common.hpp"

namespace os::drivers::storage
{
// Serial ATA AHCI 1.3.1, sections 3, 4, 5.5 and 10.
template <class Io = Hardware>
class Ahci
{
    enum : u32
    {
        cap = 0,
        ghc = 4,
        is = 8,
        pi = 12,
        cap2 = 0x24,
        bohc = 0x28,
        clb = 0,
        fb = 8,
        pis = 0x10,
        ie = 0x14,
        cmd = 0x18,
        tfd = 0x20,
        sig = 0x24,
        ssts = 0x28,
        sctl = 0x2c,
        serr = 0x30,
        sact = 0x34,
        ci = 0x38
    };

    static constexpr u32 ae = 1u << 31, errors = 0x7f800000, changed = (1u << 22) | (1u << 6);
    static constexpr usize fis = 1024, tables = 1280;

    struct Port
    {
        Memory memory{};
        u32 base{}, depth{};
        bool online{}, started{}, extended{};
        u8 flush{};
        u8 serial[20]{};
    };

public:
    static constexpr std::string_view name{"ahci"}, prefix{"sata"};
    static constexpr char separator = 'p';
    static constexpr u8 subclass = 6, interface = 1, bar = 5;
    Io io{};
    bool live{};
    Media media[disk_limit]{};
    usize count{};

    Status initialize(u32 size)
    {
        if (size < 0x180 || io.read(cap) == ~u32{})
        {
            return Status::unsupported("invalid AHCI BAR");
        }
        if (io.read(cap2) & 1)
        {
            io.write(bohc, io.read(bohc) | 2);
            if (!io.wait([&] { return (io.read(bohc) & 19) == 2; }, 2500 * ms))
            {
                return Status::busy("AHCI BIOS ownership");
            }
        }
        io.write(ghc, ae);
        io.write(ghc, ae | 1);
        if (!io.wait([&] { return !(io.read(ghc) & 1); }, 1000 * ms))
        {
            return Status::io_error("AHCI reset");
        }
        io.write(ghc, ae);
        if (!(io.read(ghc) & ae))
        {
            return Status::unsupported("AHCI mode unavailable");
        }
        caps_ = io.read(cap);
        const auto ports = io.read(pi);
        for (u32 n = 0; n < 32; ++n)
        {
            if (!(ports & (1u << n)))
            {
                continue;
            }
            auto& p = ports_[n];
            p.base = 0x100 + n * 128;
            if (size < p.base + 128)
            {
                return Status::fault("AHCI port outside BAR");
            }
            if (auto status = stop(p); !status)
            {
                return status;
            }
            io.write(p.base + ie, 0);
            io.write(p.base + cmd, io.read(p.base + cmd) | 6);
            if (!io.wait([&] { return connected(p); }, 1000 * ms))
            {
                continue;
            }
            const unsigned bits = (caps_ & (1u << 31)) ? 64 : 32;
            if (auto status = p.memory.allocate(io, page + limit(), bits); !status)
            {
                return status;
            }
        }
        if (auto status = io.pci.command(0x406); !status)
        {
            return status;
        }
        for (u32 n = 0; n < 32 && count < disk_limit; ++n)
        {
            auto& p = ports_[n];
            if (!p.memory.buffer.cpu)
            {
                continue;
            }
            Media disk{n};
            if (!start(p, false) || !identify(p, disk, false))
            {
                if (auto status = stop(p); !status)
                {
                    return status;
                }
                continue;
            }
            p.online = true;
            media[count++] = disk;
        }
        live = true;
        return {};
    }

    static constexpr usize limit()
    {
        return batch * page;
    }

    bool available(const Media& disk) const
    {
        return live && ports_[disk.id].online;
    }

    u8* data(const Media& disk)
    {
        return ports_[disk.id].memory.data(page);
    }

    Status execute(const Media& disk, Op op, u64 lba, usize bytes)
    {
        auto& p = ports_[disk.id];
        if (!p.online || removed(p))
        {
            p.online = false;
            return Status::io_error("SATA disk removed");
        }
        const bool write = op == Op::write;
        const u8 opcode = op == Op::flush ? p.flush
                          : p.depth       ? (write ? 0x61 : 0x60)
                          : p.extended    ? (write ? 0x35 : 0x25)
                                          : (write ? 0xca : 0xc8);
        if (issue(p, opcode, lba, bytes, disk.bytes, write))
        {
            return {};
        }
        p.online = false;
        const bool lost = removed(p);
        // A queued error invalidates the batch. Fence old tags before reuse.
        Media current = disk;
        if (stop(p) && !lost && start(p, true) && identify(p, current, true) && current == disk)
        {
            p.online = true;
        }
        return Status::io_error("SATA request failed");
    }

    bool idle() const
    {
        if (!live || (io.read(ghc) & (ae | 1)) != ae)
        {
            return false;
        }
        for (usize i = 0; i < count; ++i)
        {
            const auto& p = ports_[media[i].id];
            if (!p.online || removed(p) || io.read(p.base + ci) || io.read(p.base + sact)
                || (io.read(p.base + cmd) & 17) != 17 || (io.read(p.base + pis) & errors))
            {
                return false;
            }
        }
        return true;
    }

    Status halt(bool)
    {
        live = false;
        for (auto& p : ports_)
        {
            if (p.started)
            {
                if (auto status = stop(p); !status)
                {
                    return status;
                }
            }
        }
        return {};
    }

    Status release()
    {
        for (auto& p : ports_)
        {
            if (auto status = p.memory.release(io); !status)
            {
                return status;
            }
        }
        return {};
    }

private:
    bool connected(const Port& p) const
    {
        return (io.read(p.base + ssts) & 15) == 3;
    }

    bool removed(const Port& p) const
    {
        return !connected(p) || (io.read(p.base + pis) & changed);
    }

    Status stop(Port& p)
    {
        const auto reg = p.base + cmd;
        io.write(reg, io.read(reg) & ~1u);
        if (auto status = io.wait([&] { return !(io.read(reg) & (1u << 15)); }, 500 * ms); !status)
        {
            return status;
        }
        io.write(reg, io.read(reg) & ~16u);
        if (auto status = io.wait([&] { return !(io.read(reg) & (1u << 14)); }, 500 * ms); !status)
        {
            return status;
        }
        p.started = false;
        return {};
    }

    bool start(Port& p, bool reset)
    {
        const auto base = p.base;
        for (u32 reg : {clb, fb})
        {
            const auto address = p.memory.bus(reg == clb ? 0 : fis);
            io.write(base + reg, static_cast<u32>(address));
            io.write(base + reg + 4, static_cast<u32>(address >> 32));
        }
        p.started = true;
        io.write(base + cmd, io.read(base + cmd) | 16);
        if (reset || (io.read(base + tfd) & 0x88))
        {
            const auto control = io.read(base + sctl) & ~15u;
            io.write(base + sctl, control | 1);
            static_cast<void>(io.read(base + sctl));
            auto delay = io.delay(ms);
            io.write(base + sctl, control);
            if (!delay || !io.wait([&] { return connected(p); }, 1000 * ms))
            {
                return false;
            }
        }
        io.write(base + serr, ~u32{});
        if (!io.wait([&] { return !(io.read(base + tfd) & 0x88) && io.read(base + sig) != ~u32{}; }, 10'000 * ms)
            || io.read(base + sig) != 0x101 || !connected(p))
        {
            return false;
        }
        io.write(base + pis, ~u32{});
        io.write(is, 1u << ((base - 0x100) / 128));
        io.write(base + cmd, io.read(base + cmd) | 1);
        return true;
    }

    bool identify(Port& p, Media& disk, bool recovering)
    {
        if (!issue(p, 0xec, 0, 512, 512, false))
        {
            return false;
        }
        const auto* id = p.memory.data(page);
        const auto w = [&](usize i) { return word(id + 2 * i); };
        if ((w(0) & 0x8000) || (w(49) & 0x300) != 0x300 || (w(83) & 0xc000) != 0x4000)
        {
            return false;
        }
        p.extended = w(83) & (1 << 10);
        disk.blocks = p.extended ? qword(id + 200) : dword(id + 120);
        disk.bytes = 512;
        if ((w(106) & 0xd000) == 0x5000)
        {
            if (dword(id + 234) != 2048)
            {
                return false;
            }
            disk.bytes = page;
        }
        if (!disk.blocks || disk.blocks > (p.extended ? u64{1} << 48 : u64{1} << 28)
            || (recovering && __builtin_memcmp(p.serial, id + 20, 20)))
        {
            return false;
        }
        __builtin_memcpy(p.serial, id + 20, 20);
        p.flush = p.extended && (w(83) & (1 << 13)) ? 0xea : w(83) & (1 << 12) ? 0xe7 : 0;
        disk.writable = p.flush != 0;
        disk.removable = (w(0) & 0xc0) == 0x80;
        for (usize i = 0; i < sizeof(disk.model); ++i)
        {
            disk.model[i] = static_cast<char>(id[54 + (i ^ 1)]);
        }
        p.depth = 0;
        if (p.extended && (caps_ & (1u << 30)) && w(76) != 0xffff && (w(76) & 256))
        {
            const u32 slots = 1 + ((caps_ >> 8) & 31);
            p.depth = 1 + (w(75) & 31);
            if (slots < p.depth)
            {
                p.depth = slots;
            }
        }
        return true;
    }

    bool issue(Port& p, u8 opcode, u64 lba, usize size, u32 bytes, bool write)
    {
        const auto base = p.base;
        if (!opcode || removed(p) || io.read(base + ci) || io.read(base + sact) || (io.read(base + tfd) & 0x88))
        {
            return false;
        }
        const bool ncq = opcode == 0x60 || opcode == 0x61;
        const usize tags = ncq ? p.depth : 1;
        usize offset = 0;
        do
        {
            u32 pending = 0;
            for (usize slot = 0; slot < tags && slot < batch; ++slot)
            {
                const usize length = ncq && size - offset > page ? page : size - offset;
                const u32 sectors = static_cast<u32>(length / bytes);
                const usize table = tables + slot * 256;
                auto* header = reinterpret_cast<u32*>(p.memory.data(slot * 32));
                auto* f = p.memory.data(table);
                __builtin_memset(header, 0, 32);
                __builtin_memset(f, 0, 256);
                header[0] = little(5u | (write ? 64u : 0) | (length ? 65536u : 0));
                header[2] = little(static_cast<u32>(p.memory.bus(table)));
                header[3] = little(static_cast<u32>(p.memory.bus(table) >> 32));
                f[0] = 0x27;
                f[1] = 0x80;
                f[2] = opcode;
                if (opcode != 0xec && length)
                {
                    f[4] = static_cast<u8>(lba);
                    f[5] = static_cast<u8>(lba >> 8);
                    f[6] = static_cast<u8>(lba >> 16);
                    f[7] = 0x40 | (p.extended ? 0 : static_cast<u8>(lba >> 24));
                    if (p.extended)
                    {
                        f[8] = static_cast<u8>(lba >> 24);
                        f[9] = static_cast<u8>(lba >> 32);
                        f[10] = static_cast<u8>(lba >> 40);
                    }
                    f[ncq ? 3 : 12] = static_cast<u8>(sectors);
                    f[ncq ? 11 : 13] = static_cast<u8>(sectors >> 8);
                    if (ncq)
                    {
                        f[12] = static_cast<u8>(slot << 3);
                    }
                }
                if (length)
                {
                    const auto address = p.memory.bus(page + offset);
                    auto* prd = reinterpret_cast<u32*>(f + 128);
                    prd[0] = little(static_cast<u32>(address));
                    prd[1] = little(static_cast<u32>(address >> 32));
                    prd[3] = little(static_cast<u32>(length - 1));
                }
                const u32 bit = 1u << slot;
                pending |= bit;
                barrier();
                if (ncq)
                {
                    io.write(base + sact, bit);
                }
                io.write(base + ci, bit);
                offset += length;
                lba += sectors;
                if (offset == size)
                {
                    break;
                }
            }
            if (!io.wait(
                    [&]
                    {
                        return removed(p) || (io.read(base + pis) & errors)
                               || !((io.read(base + ci) | io.read(base + sact)) & pending);
                    },
                    detail::request_deadline_ns
                ))
            {
                return false;
            }
            barrier();
            if (removed(p) || (io.read(base + pis) & errors) || (io.read(base + tfd) & 0x89))
            {
                return false;
            }
            if (!ncq && little(reinterpret_cast<volatile u32*>(p.memory.data())[1]) != size)
            {
                return false;
            }
            io.write(base + pis, 0x3f);
        } while (offset < size);
        return true;
    }

    Port ports_[32]{};
    u32 caps_{};
};
} // namespace os::drivers::storage
