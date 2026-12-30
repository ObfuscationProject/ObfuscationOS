#pragma once

#include "drivers/net/wired/module.hpp"

#include <cassert>
#include <cstring>

namespace
{
using namespace os::drivers::wired;
using os::drivers::EthernetDriver;
namespace pci = os::drivers::pci;
constexpr u64 bus = 0x1'2345'0000;
constexpr Mac station_mac{2, 0x11, 0x22, 0x33, 0x44, 0x55};
alignas(Pool) std::byte allocation[sizeof(Pool)];
Pool* pool;

struct Model
{
    u32 config[64]{}, mmio[0x6000 / 4]{}, table[8]{};
    u64 now{};
    u32 interrupts{}, posts{}, resets{}, doorbells{}, link_changes{}, negotiations{};
    u8 bar{};
    bool charged{}, published{}, refuse_publish{}, stuck_reset{}, stuck_queue{}, restore_failure{}, dma_failure{},
        irq_failure{}, unbind_failure{}, freeze{}, reject_message{}, bad_bus{}, idle_phy{};
    interrupt::DeviceBinding* binding{};
    KernelTimer* timer{};
    ModuleShutdown shutdown{};
    EthernetDriver* device{};

    void init(u16 id, u8 revision = 1)
    {
        assert(!charged && !published && !binding && !timer);
        *this = {};
        bar = id == 0x8168 ? 2 : 0;
        config[0] = (u32{id} << 16) | (bar ? 0x10ec : 0x8086);
        config[2] = 0x02000000 | revision;
        config[15] = 0x107;
        config[4 + bar] = 0x90000000;
        if (bar)
        {
            mmio[0] = 0x33221102;
            mmio[1] = 0x5544;
            mmio[0x40 / 4] = 0x30000000;
        }
        else
        {
            mmio[0x5400 / 4] = 0x33221102;
            mmio[0x5404 / 4] = 0x80005544;
        }
        link(true);
    }

    void link(bool up)
    {
        mmio[(bar ? 0x6c : 8) / 4] = up ? 2 : 0;
    }

    void fire(u32 cause)
    {
        assert(binding);
        if (bar)
        {
            mmio[0x3c / 4] |= cause << 16;
        }
        else
        {
            mmio[0xc0 / 4] |= cause;
        }
        binding->handler_(binding->device_, binding->line_);
    }

    void tick()
    {
        assert(timer);
        auto* current = timer;
        timer = nullptr;
        now = current->deadline;
        current->callback(current);
    }
} m;

struct Io
{
    uptr base{};

    Result<u64> now() const
    {
        return m.now;
    }

    void pause() const
    {
        if (!m.freeze)
        {
            m.now += 1'000'000;
        }
    }

    u32 read(u32 offset) const
    {
        assert(m.config[1] & 2);
        if (base != m.config[4 + m.bar])
        {
            return m.table[offset / 4];
        }
        auto& reg = m.mmio[offset / 4];
        auto value = reg;
        if (!m.bar && offset == 0xc0)
        {
            reg = 0;
        }
        if (!m.bar && offset == 0x5b50)
        {
            reg |= 1; // SWSM.SMBI is taken by reading it.
        }
        return value;
    }

    u16 read16(u32 offset) const
    {
        return read(offset & ~3u) >> ((offset & 2) * 8);
    }

    u8 read8(u32 offset) const
    {
        return read(offset & ~3u) >> ((offset & 3) * 8);
    }

    void write(u32 offset, u32 value)
    {
        assert(m.charged && (m.config[1] & 2));
        if (base != m.config[4 + m.bar])
        {
            assert(base == m.config[7] && offset < sizeof(m.table) && (m.config[16] >> 30) == 3);
            m.table[offset / 4] = value;
            return;
        }
        if (!m.bar && !offset && (value & (1u << 26)))
        {
            ++m.resets;
            if (!m.stuck_reset)
            {
                value = 0;
                if (m.idle_phy)
                {
                    m.link(false);
                }
            }
        }
        if (!m.bar && offset == 0x20)
        {
            // MDIC: PHY 1, register 0, write enable and restart. Port 0 owns the PHY.
            assert(value == 0x04201200 && (m.mmio[0x5b5c / 4] & 0x20002) == 2 && !(m.mmio[0x5b50 / 4] & 3));
            ++m.negotiations;
            m.link(true);
            value |= 1u << 28;
        }
        if (!m.bar && offset == 0x2828 && m.stuck_queue)
        {
            value = 0;
        }
        if (!m.bar && offset == 0x3818 && (m.config[1] & 4))
        {
            ++m.doorbells;
        }
        if (!m.bar && offset == 0x14 && (value & 1))
        {
            const auto pos = (value >> 8) * 2;
            value = 16 | (u32{station_mac[pos]} << 16) | (u32{station_mac[pos + 1]} << 24);
        }
        m.mmio[offset / 4] = value;
    }

    void write8(u32 offset, u8 value)
    {
        if (offset == 0x37)
        {
            if (value == 0x10)
            {
                ++m.resets;
                if (!m.stuck_reset)
                {
                    value = 0;
                }
            }
            else
            {
                assert(!(m.config[1] & 4));
            }
        }
        if (offset == 0x38)
        {
            assert(value == 0x40 && (m.config[1] & 4));
            ++m.doorbells;
        }
        auto shift = (offset & 3) * 8;
        write(offset & ~3u, (read(offset & ~3u) & ~(255u << shift)) | (u32{value} << shift));
    }

    void write16(u32 offset, u16 value)
    {
        auto shift = (offset & 2) * 8;
        if (offset == 0x3e)
        {
            value = read16(offset) & ~value;
        }
        write(offset & ~3u, (read(offset & ~3u) & ~(65535u << shift)) | (u32{value} << shift));
    }
};

struct Vectors
{
    static Result<Message> allocate(interrupt::DeviceBinding& irq, arch::PciFunction fn, bool wide)
    {
        assert(fn.slot == 3 && fn.function == 0);
        if (m.reject_message)
        {
            return Status::unsupported();
        }
        if (auto s = interrupt::bind_device_irq(irq, 8, interrupt::IrqTrigger::level); !s)
        {
            return s;
        }
        return Message{wide ? 0x1'fee00000ULL : 0xfee00000, 0x51};
    }
};
} // namespace

namespace ok::arch
{
Status initialize_clock()
{
    return {};
}

u32 pci_config_read(PciFunction fn, u16 offset)
{
    if (fn.function)
    {
        return ~u32{};
    }
    if (fn.slot == 1)
    {
        if (offset == 0)
        {
            return 0x813910ec;
        }
        return offset == 8 ? 0x02000000 : 0;
    }
    if (fn.slot != 3)
    {
        return ~u32{};
    }
    auto value = m.config[offset / 4];
    if (offset >= 16 && offset < 40 && value == ~u32{})
    {
        if (offset == 16 + 4 * m.bar)
        {
            return m.bar ? 0xffffff00 : 0xfffe0000;
        }
        if (offset == 28)
        {
            return 0xffffc000;
        }
        return 0;
    }
    return value;
}

void pci_config_write(PciFunction fn, u16 offset, u32 value)
{
    assert(fn.slot == 3 && !fn.function && offset < 256);
    if (m.restore_failure && value == 0x90000000)
    {
        return;
    }
    m.config[offset / 4] = value;
}

void pci_config_update(PciFunction fn, u16 offset, u32 clear, u32 set)
{
    pci_config_write(fn, offset, (pci_config_read(fn, offset) & ~clear) | set);
}
} // namespace ok::arch

namespace ok
{
Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(const NativeModuleContext&, usize size, u64 mask)
{
    assert(!m.charged && size == sizeof(Pool) && mask >= bus);
    if (m.dma_failure)
    {
        return Status::no_memory();
    }
    m.charged = true;
    pool = reinterpret_cast<Pool*>(allocation);
    return DmaCoherentBuffer{allocation, m.bad_bus ? ~u64{} - 255 : bus, {}, size};
}

Status native_module_dma_free_coherent(const DmaCoherentBuffer& dma)
{
    assert(m.charged && dma.cpu == allocation && !m.binding && !m.timer && !(m.config[1] & 4));
    assert(m.config[4 + m.bar] == 0x90000000);
    m.charged = false;
    return {};
}

Status native_module_register_shutdown(const NativeModuleContext&, ModuleShutdown fn)
{
    m.shutdown = fn;
    return {};
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass kind,
    std::string_view name,
    std::string_view interface,
    void* device
)
{
    assert(kind == ModuleDeviceClass::network && interface == os::drivers::ethernet_interface && m.shutdown);
    assert(name == names(identify(m.config[0], m.config[0] >> 16, m.config[2])->family).device);
    if (m.refuse_publish)
    {
        return Status::io_error();
    }
    m.published = true;
    m.device = static_cast<os::drivers::EthernetDriver*>(device);
    return {};
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    assert(!m.charged && m.published);
    m.published = false;
    return {};
}

void native_module_log(const NativeModuleContext&, std::string_view line)
{
    if (line.starts_with("OK_WIRED link="))
    {
        ++m.link_changes;
    }
}

bool native_module_timer_arm(const NativeModuleContext&, KernelTimer& timer, u64 deadline)
{
    assert(deadline > m.now);
    timer.deadline = deadline;
    m.timer = &timer;
    return false;
}

bool native_module_timer_cancel(KernelTimer& timer)
{
    assert(!m.timer || m.timer == &timer);
    m.timer = nullptr;
    return true;
}

namespace interrupt
{
bool platform_irqs_started()
{
    return true;
}

Result<PlatformLine> pci_intx_line(u8 slot, u8 pin, u8 line)
{
    assert(slot == 3 && pin == 1 && line == 7);
    return PlatformLine{line, IrqTrigger::level};
}

Status bind_device_irq(DeviceBinding& irq, IrqLine line, IrqTrigger)
{
    assert(!irq.bound_ && !m.binding && irq.kind() == DeviceWait::transmit);
    if (m.irq_failure)
    {
        return Status::unsupported();
    }
    m.binding = &irq;
    irq.bound_ = true;
    irq.line_ = line;
    return {};
}

Status unbind_device_irq(DeviceBinding& irq)
{
    assert(m.binding == &irq && irq.bound_);
    if (m.unbind_failure)
    {
        return Status::busy();
    }
    m.binding = nullptr;
    irq.bound_ = false;
    return {};
}

void drive_events(EventSource source)
{
    assert(source == EventSource::network && m.binding);
}

void post_event(EventSource source)
{
    assert(source == EventSource::network);
    ++m.posts;
}
} // namespace interrupt
} // namespace ok

namespace
{
template <Family family>
using Nic = Driver<family, Io, pci::Function, Route<pci::Function, Io, Vectors>>;
NativeModuleContext context{};
} // namespace
