#pragma once

#include <ok/interrupt/platform.hpp>
#if __has_include(<ok/interrupt/pci_message.hpp>)
#include <ok/interrupt/pci_message.hpp>
#endif
#include "../../pci/pci.hpp"
#include "hardware.hpp"

namespace os::drivers::wired
{
// ABI 107 exports line binding only. A vector belongs to the interrupt router.
struct Message
{
    u64 address;
    u16 data;
};

struct Router
{
    static Result<Message> allocate(interrupt::DeviceBinding& irq, arch::PciFunction function, bool wide)
    {
#if __has_include(<ok/interrupt/pci_message.hpp>)
        auto message = interrupt::bind_pci_message(irq, function, wide);
        if (!message)
        {
            return message.status();
        }
        return Message{message.value().address, message.value().data};
#else
        static_cast<void>(irq);
        static_cast<void>(function);
        static_cast<void>(wide);
        return Status::unsupported();
#endif
    }
};

// One queue pair needs only vector zero. Leave unused table entries masked.
template <class Pci, class Io = Registers, class Allocator = Router>
class Route
{
public:
    Status inspect(Pci& pci)
    {
        msi_ = msix_ = 0;
        if (!(pci.config32(4) & (1u << 20)))
        {
            return {};
        }
        u32 at = pci.config32(0x34) & 255;
        for (unsigned i = 0; at && i < 48; ++i)
        {
            if (at < 0x40 || at > 0xfc || (at & 3))
            {
                return Status::unsupported("invalid PCI capability offset");
            }
            auto cap = pci.config32(at);
            const auto kind = cap & 255;
            if (kind == 5 || kind == 0x11)
            {
                const bool table = kind == 0x11;
                const u32 last = table ? 8 : 8 + ((cap & (1u << 23)) ? 4 : 0) + ((cap & (1u << 24)) ? 8 : 0);
                if (at + last > 0xfc || (cap & (table ? 1u << 31 : 1u << 16)))
                {
                    return Status::unsupported("invalid or active PCI message capability");
                }
                (table ? msix_ : msi_) = static_cast<u16>(at);
            }
            if (kind == 1 && (at == 0xfc || (pci.config32(at + 4) & 3)))
            {
                return Status::unsupported("NIC outside D0");
            }
            at = (cap >> 8) & 255;
        }
        return at ? Status::unsupported("cyclic PCI capabilities") : Status{};
    }

    Mode mode() const
    {
        return mode_;
    }

    Status attach(Pci& pci, interrupt::DeviceBinding& irq, bool allow_msix)
    {
        if (irq.bound() || !interrupt::platform_irqs_started())
        {
            return {};
        }
        if (msix_ && allow_msix)
        {
            const u32 table = pci.config32(msix_ + 4);
            const u8 bar = table & 7;
            const u32 offset = table & ~u32{7};
            const u32 entries = 1 + ((pci.config32(msix_) >> 16) & 0x7ff);
            if (bar < 6 && pci.bar(bar) && offset <= pci.bar_size(bar) && entries * 16 <= pci.bar_size(bar) - offset)
            {
                auto msg = Allocator::allocate(irq, pci.selector(), true);
                if (msg)
                {
                    mode_ = Mode::msix;
                    saved_ = pci.config32(msix_) >> 16;
                    table_.base = pci.bar(bar) + offset;
                    pci.config16(msix_ + 2, saved_ | 0xc000);
                    if ((pci.config32(msix_) >> 30) != 3)
                    {
                        return Status::fault("MSI-X mask refused");
                    }
                    for (u32 i = 0; i < entries; ++i)
                    {
                        table_.write(i * 16 + 12, 1);
                    }
                    table_.write(0, static_cast<u32>(msg.value().address));
                    table_.write(4, static_cast<u32>(msg.value().address >> 32));
                    table_.write(8, msg.value().data);
                    table_.write(12, 0);
                    if (table_.read(12) & 1)
                    {
                        return Status::fault("MSI-X table masked");
                    }
                    pci.config16(msix_ + 2, (saved_ & ~0x4000) | 0x8000);
                    return (pci.config32(msix_) >> 30) == 2 ? Status{} : Status::fault("MSI-X enable failed");
                }
            }
        }
        if (msi_)
        {
            saved_ = pci.config32(msi_) >> 16;
            const bool wide = saved_ & 0x80;
            auto msg = Allocator::allocate(irq, pci.selector(), wide);
            if (msg)
            {
                mode_ = Mode::msi;
                if (saved_ & 0x100)
                {
                    saved_mask_ = pci.config32(mask_offset());
                }
                if (!wide && (msg.value().address >> 32))
                {
                    return Status::overflow("MSI target above 4 GiB");
                }
                pci.config32(msi_ + 4, static_cast<u32>(msg.value().address));
                if (wide)
                {
                    pci.config32(msi_ + 8, static_cast<u32>(msg.value().address >> 32));
                }
                pci.config16(msi_ + (wide ? 12 : 8), msg.value().data);
                if (saved_ & 0x100)
                {
                    pci.config32(mask_offset(), saved_mask_ & ~1u);
                    if (pci.config32(mask_offset()) & 1)
                    {
                        return Status::fault("MSI vector masked");
                    }
                }
                pci.config16(msi_ + 2, (saved_ & ~0x70) | 1);
                return (pci.config32(msi_) & (1u << 16)) ? Status{} : Status::fault("MSI enable failed");
            }
        }
        auto line = pci.interrupt_line();
        if (line && interrupt::bind_device_irq(irq, line.value().line, line.value().trigger))
        {
            mode_ = Mode::intx;
            return pci.command(6);
        }
        return {};
    }

    Status detach(Pci& pci, interrupt::DeviceBinding& irq)
    {
        if (!irq.bound())
        {
            return {};
        }
        if (mode_ == Mode::intx)
        {
            pci.update_command(0, 0x400);
            if (!(pci.config32(4) & 0x400))
            {
                return Status::fault("INTx mask refused");
            }
        }
        else
        {
            const bool table = mode_ == Mode::msix;
            const auto at = table ? msix_ : msi_;
            pci.config16(at + 2, saved_);
            if (pci.config32(at) & (table ? 1u << 31 : 1u << 16))
            {
                return Status::fault("PCI messages still enabled");
            }
            if (!table && (saved_ & 0x100))
            {
                pci.config32(mask_offset(), saved_mask_);
            }
        }
        if (auto s = interrupt::unbind_device_irq(irq); !s)
        {
            return s;
        }
        mode_ = Mode::poll;
        return {};
    }

private:
    u16 mask_offset() const
    {
        return msi_ + ((saved_ & 0x80) ? 16 : 12);
    }

    Io table_{};
    u32 saved_mask_{};
    u16 msix_{}, msi_{}, saved_{};
    Mode mode_{};
};
} // namespace os::drivers::wired
