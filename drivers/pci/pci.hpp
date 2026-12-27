#pragma once

// PCI configuration access and BAR placement for driver modules on the
// profiles whose distribution drivers use PCI (PC, LoongArch virt, Malta,
// ppce500): the same platform windows as the Virtio PCI transport
// (drivers/virtio/transport.hpp). Polled use only.

#include <ok/interrupt/platform.hpp>
#include "../virtio/transport.hpp"
#include "window.hpp"

namespace os::drivers::pci
{
using ok::u16;
using ok::u32;
using ok::u8;
using ok::uptr;
using ok::usize;
using virtio::barrier;
using virtio::read;
using virtio::write;

#if defined(__x86_64__) || defined(__i386__) || defined(__loongarch__) || defined(__mips__) || defined(__powerpc__)    \
    || defined(__PPC__)
inline constexpr bool available = true;
#else
inline constexpr bool available = false;
#endif

class Function
{
public:
    // The `instance`-th function with this class code (base, sub, interface).
    ok::Status find_class(u8 base, u8 sub, u8 interface, usize instance)
    {
        if constexpr (!available)
        {
            static_cast<void>(base);
            static_cast<void>(sub);
            static_cast<void>(interface);
            static_cast<void>(instance);
            return ok::Status::not_found("PCI is not used on this platform");
        }
        usize seen = 0;
        for (u8 slot = 0; slot < 32; ++slot)
        {
            for (u8 function = 0; function < 8; ++function)
            {
                slot_ = slot;
                function_ = function;
                if ((config32(0) & 0xffff) == 0xffff)
                {
                    continue;
                }
                const auto code = config32(8) >> 8;
                if (code != (u32{base} << 16 | u32{sub} << 8 | interface))
                {
                    continue;
                }
                if ((config32(4) & 0x406) == 0x406)
                {
                    continue; // Claimed by a driver of this distribution.
                }
                if (seen++ == instance)
                {
                    return ok::Status::success();
                }
            }
        }
        return ok::Status::not_found("no PCI function of this class");
    }

    // Places the memory BARs in the platform window of this slot.
    ok::Status configure_bars()
    {
        bars_ = {};
        sizes_ = {};
        const auto window = slot_window(
            slot_,
            function_,
            [this](u16 offset) { return config32(offset); },
            [this](u16 offset, u32 value) { config32(offset, value); }
        );
        if (!window)
        {
            return window.status();
        }
        config16(4, static_cast<u16>(config32(4)) & ~u16(7));
        uptr next = window.value();
        const auto end = next + ok::arch::pci_driver_slot_size;
        for (u8 bar = 0; bar < 6; ++bar)
        {
            const auto offset = static_cast<u16>(16 + bar * 4);
            const auto original = config32(offset);
            if (original & 1)
            {
                continue;
            }
            const bool wide = (original & 6) == 4;
            if ((original & 6) != 0 && !wide)
            {
                return ok::Status::unsupported("unsupported PCI BAR type");
            }
            u32 high_mask = 0xffffffff;
            if (wide)
            {
                if (bar == 5)
                {
                    return ok::Status::unsupported("PCI 64-bit BAR at the last slot");
                }
                config32(static_cast<u16>(offset + 4), 0xffffffff);
                high_mask = config32(static_cast<u16>(offset + 4));
                config32(static_cast<u16>(offset + 4), 0);
            }
            config32(offset, 0xffffffff);
            const auto mask = config32(offset) & ~u32(15);
            config32(offset, original);
            if (high_mask != 0xffffffff)
            {
                return ok::Status::unsupported("PCI BAR exceeds the 32-bit window");
            }
            if (!mask)
            {
                if (wide)
                {
                    ++bar;
                }
                continue;
            }
            const u32 size = ~mask + 1;
            if (!size || (size & (size - 1)) || size > 0x100000)
            {
                return ok::Status::unsupported("PCI BAR exceeds the platform window");
            }
            next = (next + size - 1) & ~uptr(size - 1);
            if (next > end || size > end - next)
            {
                return ok::Status::unsupported("PCI BARs exceed the platform window");
            }
            bars_[bar] = map(next);
            sizes_[bar] = size;
            config32(offset, static_cast<u32>(next) | (original & 15));
            if (wide)
            {
                config32(static_cast<u16>(16 + (++bar) * 4), 0);
            }
            next += size;
        }
        // Memory decoding, bus mastering, INTx masked (polled until a line is bound).
        config16(4, static_cast<u16>(config32(4)) | 6 | 0x400);
        return ok::Status::success();
    }

    // Ends decoding and bus mastering. The function can start no more DMA, and
    // the read returns after the writes it had on their way (PCI ordering).
    void disable()
    {
        config16(4, 0x400);
        static_cast<void>(config32(4));
    }

    [[nodiscard]] uptr bar(u8 index) const
    {
        return index < 6 ? bars_[index] : 0;
    }

    [[nodiscard]] u32 bar_size(u8 index) const
    {
        return index < 6 ? sizes_[index] : 0;
    }

    [[nodiscard]] u16 vendor() const
    {
        return static_cast<u16>(config32(0));
    }

    [[nodiscard]] u16 device() const
    {
        return static_cast<u16>(config32(0) >> 16);
    }

    [[nodiscard]] ok::Result<ok::interrupt::PlatformLine> interrupt_line() const
    {
        const auto value = config32(0x3c);
        return ok::interrupt::pci_intx_line(slot_, static_cast<u8>(value >> 8), static_cast<u8>(value));
    }

    void enable_interrupts()
    {
        config16(4, static_cast<u16>(config32(4)) & ~u16{0x400});
    }

    [[nodiscard]] u32 config32(u16 offset) const
    {
#if defined(__x86_64__) || defined(__i386__)
        const u32 address = config_address(offset);
        u32 result;
        asm volatile("outl %0, %1" ::"a"(address), "Nd"(u16{0xcf8}));
        asm volatile("inl %1, %0" : "=a"(result) : "Nd"(u16{0xcfc}));
        return result;
#elif defined(__loongarch__)
        return read<u32>(0x20000000 + (uptr{slot_} << 15) + (uptr{function_} << 12) + (offset & 0xfc));
#elif defined(__mips__)
        write<u32>(malta_bridge() + 0xcf8, config_address(offset));
        const u32 value = *reinterpret_cast<volatile u32*>(malta_bridge() + 0xcfc);
        barrier();
        return value;
#elif defined(__powerpc__) || defined(__PPC__)
        *reinterpret_cast<volatile u32*>(0xe0008000) = config_address(offset);
        barrier();
        return read<u32>(0xe0008004);
#else
        static_cast<void>(offset);
        return 0xffffffff;
#endif
    }

    void config32(u16 offset, u32 value)
    {
#if defined(__x86_64__) || defined(__i386__)
        const u32 address = config_address(offset);
        asm volatile("outl %0, %1" ::"a"(address), "Nd"(u16{0xcf8}));
        asm volatile("outl %0, %1" ::"a"(value), "Nd"(u16{0xcfc}));
#elif defined(__loongarch__)
        write<u32>(0x20000000 + (uptr{slot_} << 15) + (uptr{function_} << 12) + (offset & 0xfc), value);
#elif defined(__mips__)
        write<u32>(malta_bridge() + 0xcf8, config_address(offset));
        *reinterpret_cast<volatile u32*>(malta_bridge() + 0xcfc) = value;
        barrier();
#elif defined(__powerpc__) || defined(__PPC__)
        *reinterpret_cast<volatile u32*>(0xe0008000) = config_address(offset);
        barrier();
        write<u32>(0xe0008004, value);
#else
        static_cast<void>(offset);
        static_cast<void>(value);
#endif
    }

    void config16(u16 offset, u16 value)
    {
        // Read-modify-write of the dword; the status half of the command
        // register is write-one-to-clear, so it is written as zero there.
        const u32 prior = offset == 4 ? 0 : config32(offset);
        const auto shift = (offset & 2) * 8;
        config32(static_cast<u16>(offset & ~3), (prior & ~(0xffffu << shift)) | (u32{value} << shift));
    }

private:
    [[nodiscard]] u32 config_address(u16 offset) const
    {
        return 0x80000000 | (u32{slot_} << 11) | (u32{function_} << 8) | (offset & 0xfc);
    }

    static uptr malta_bridge()
    {
        return static_cast<uptr>(static_cast<ok::i32>(0xbbe00000u));
    }

    static uptr map(uptr address)
    {
#if defined(__mips__)
        return static_cast<uptr>(static_cast<ok::i32>(address | 0xa0000000u));
#else
        return address;
#endif
    }

    u8 slot_{}, function_{};
    std::array<uptr, 6> bars_{};
    std::array<u32, 6> sizes_{};
};

} // namespace os::drivers::pci
