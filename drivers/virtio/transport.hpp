#pragma once

// Modern (version 1) Virtio transports for the display and input driver
// modules: virtio-mmio on the Arm and RISC-V virt boards, virtio-pci on the
// other profiles, the same split the block, entropy and network drivers use.
// Display queues are polled; input can also bind an interrupt line.
//
// Claiming: the kernel rescue console drives the first Virtio keyboard and
// mouse of a virt board itself (docs/modules/display-input.md in the kernel).
// A device whose status register is not zero belongs to someone else and is
// skipped, so a module only takes devices nobody has claimed.

#include <ok/arch/clock.hpp>
#include <ok/core/types.hpp>
#include <ok/interrupt/platform.hpp>
#include "../pci/config.hpp"
#include "../pci/window.hpp"
#include "poll.hpp"

#include <array>
#include <cstddef>

namespace os::drivers::virtio
{
using ok::u16;
using ok::u32;
using ok::u64;
using ok::u8;
using ok::uptr;
using ok::usize;

inline u64 physical(const void* pointer)
{
    const auto address = reinterpret_cast<uptr>(pointer);
#if defined(__mips__)
    return address & 0x1fffffff;
#else
    return address;
#endif
}

struct Descriptor
{
    u64 address;
    u32 length;
    u16 flags;
    u16 next;
};

inline constexpr u16 descriptor_next = 1, descriptor_write = 2;

struct UsedElement
{
    u32 id;
    u32 length;
};

// A split virtqueue of Size entries in one page-aligned block: descriptors and
// the available ring, then the used ring on the next page.
template <u16 Size>
struct alignas(4096) Ring
{
    static_assert(Size && (Size & (Size - 1)) == 0 && Size * sizeof(Descriptor) + 6 + 2 * Size <= 4096);
    Descriptor descriptors[Size]{};

    struct
    {
        u16 flags;
        u16 index;
        u16 ring[Size];
        u16 used_event;
    } available{};

    alignas(4096) struct
    {
        u16 flags;
        u16 index;
        UsedElement ring[Size];
        u16 available_event;
    } used{};
};

inline constexpr u8 status_acknowledge = 1, status_driver = 2, status_driver_ok = 4, status_features_ok = 8,
                    status_failed = 128;

class MmioTransport
{
public:
    // The `instance`-th unclaimed device with this Virtio device ID.
    ok::Status discover(u32 device_id, usize instance)
    {
        base_ = 0;
#if defined(__aarch64__) || defined(__arm__)
        constexpr uptr first = 0x0a000000, stride = 0x200;
        constexpr usize count = 32;
#elif defined(__riscv)
        constexpr uptr first = 0x10001000, stride = 0x1000;
        constexpr usize count = 8;
#else
        static_cast<void>(device_id);
        static_cast<void>(instance);
        return ok::Status::not_found("virtio-mmio is unavailable on this platform");
#endif
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
        usize seen = 0;
        for (usize i = 0; i < count; ++i)
        {
            const auto candidate = first + i * stride;
            if (read<u32>(candidate) != 0x74726976 || read<u32>(candidate + 8) != device_id)
            {
                continue;
            }
            if (read<u32>(candidate + 4) != 2 || read<u32>(candidate + 0x70) != 0)
            {
                continue; // Legacy, or claimed by the kernel or another module.
            }
            if (seen++ != instance)
            {
                continue;
            }
            base_ = candidate;
            slot_ = i;
            return ok::Status::success();
        }
        return ok::Status::not_found("no unclaimed virtio-mmio device of this type");
#endif
    }

    [[nodiscard]] u8 status() const
    {
        return static_cast<u8>(read<u32>(base_ + 0x70));
    }

    void status(u8 value)
    {
        write<u32>(base_ + 0x70, value);
    }

    u32 features(u32 bank)
    {
        write<u32>(base_ + 0x14, bank);
        return read<u32>(base_ + 0x10);
    }

    void features(u32 bank, u32 value)
    {
        write<u32>(base_ + 0x24, bank);
        write<u32>(base_ + 0x20, value);
    }

    ok::Status setup(u16 number, u16 size, const void* descriptors, const void* available, const void* used)
    {
        write<u32>(base_ + 0x30, number);
        if (read<u32>(base_ + 0x44) || read<u32>(base_ + 0x34) < size)
        {
            return ok::Status::unsupported("virtio-mmio queue unavailable or too small");
        }
        write<u32>(base_ + 0x38, size);
        write_address(base_ + 0x80, descriptors);
        write_address(base_ + 0x90, available);
        write_address(base_ + 0xa0, used);
        write<u32>(base_ + 0x44, 1);
        return read<u32>(base_ + 0x44) == 1 ? ok::Status::success()
                                            : ok::Status::fault("virtio-mmio queue activation failed");
    }

    void notify(u16 number)
    {
        write<u32>(base_ + 0x50, number);
    }

    bool acknowledge()
    {
        const auto pending = read<u32>(base_ + 0x60);
        if (pending)
        {
            write<u32>(base_ + 0x64, pending);
        }
        return pending != 0;
    }

    [[nodiscard]] ok::Result<ok::interrupt::PlatformLine> interrupt_line() const
    {
        return ok::interrupt::virtio_mmio_line(slot_);
    }

    void enable_interrupts()
    {
    }

    [[nodiscard]] u8 config8(u32 offset) const
    {
        return *reinterpret_cast<volatile u8*>(base_ + 0x100 + offset);
    }

    void config8(u32 offset, u8 value)
    {
        barrier();
        *reinterpret_cast<volatile u8*>(base_ + 0x100 + offset) = value;
        barrier();
    }

private:
    void write_address(uptr address, const void* pointer)
    {
        const auto value = physical(pointer);
        write<u32>(address, static_cast<u32>(value));
        write<u32>(address + 4, static_cast<u32>(value >> 32));
    }

    uptr base_{};
    usize slot_{};
};

class PciTransport : private pci::Configuration
{
public:
    // The `instance`-th unclaimed function with this modern Virtio PCI device
    // ID (0x1040 + the Virtio device ID).
    ok::Status discover(u16 pci_device_id, usize instance)
    {
#if !defined(__x86_64__) && !defined(__i386__) && !defined(__loongarch__) && !defined(__mips__)                        \
    && !defined(__powerpc__) && !defined(__PPC__)
        static_cast<void>(pci_device_id);
        static_cast<void>(instance);
        return ok::Status::not_found("virtio-pci is unavailable on this platform");
#else
        usize seen = 0;
        for (u8 slot = 0; slot < 32; ++slot)
        {
            for (u8 function = 0; function < 8; ++function)
            {
                slot_ = slot;
                function_ = function;
                const auto id = config32(0);
                if ((id & 0xffff) != 0x1af4 || (id >> 16) != pci_device_id)
                {
                    continue;
                }
                // Drivers of this distribution leave memory decoding, bus
                // mastering and the INTx mask on (discover below does too).
                if ((config32(4) & 0x406) == 0x406)
                {
                    continue;
                }
#if defined(__loongarch__)
                // The kernel's rescue console drives Virtio PCI input here
                // and leaves its BARs in the kernel window: a function with
                // memory decoding on and a nonzero status is claimed.
                if ((config32(4) & 2) && adopt_bars() && load_caps() && status() != 0)
                {
                    continue;
                }
#endif
                if (seen++ != instance)
                {
                    continue;
                }
                if (auto status = configure_bars(); !status)
                {
                    return status;
                }
                if (auto status = load_caps(); !status)
                {
                    return status;
                }
                // Polled transport: memory decoding and bus mastering, INTx masked.
                config16(4, static_cast<u16>(config32(4)) | 6 | 0x400);
                return ok::Status::success();
            }
        }
        return ok::Status::not_found("no unclaimed virtio-pci device of this type");
#endif
    }

    [[nodiscard]] u8 status() const
    {
        return read<u8>(common_ + 20);
    }

    void status(u8 value)
    {
        write<u8>(common_ + 20, value);
    }

    u32 features(u32 bank)
    {
        write<u32>(common_, bank);
        return read<u32>(common_ + 4);
    }

    void features(u32 bank, u32 value)
    {
        write<u32>(common_ + 8, bank);
        write<u32>(common_ + 12, value);
    }

    ok::Status setup(u16 number, u16 size, const void* descriptors, const void* available, const void* used)
    {
        if (number >= queue_notify_.size())
        {
            return ok::Status::invalid_argument("virtio-pci queue index");
        }
        write<u16>(common_ + 22, number);
        if (read<u16>(common_ + 24) < size || read<u16>(common_ + 28))
        {
            return ok::Status::unsupported("virtio-pci queue unavailable or too small");
        }
        write<u16>(common_ + 24, size);
        const u64 offset = u64{read<u16>(common_ + 30)} * notify_multiplier_;
        if (offset > notify_length_ || 2 > notify_length_ - offset)
        {
            return ok::Status::invalid_argument("virtio-pci notification exceeds its capability");
        }
        queue_notify_[number] = notify_ + static_cast<uptr>(offset);
        write_address(common_ + 32, descriptors);
        write_address(common_ + 40, available);
        write_address(common_ + 48, used);
        write<u16>(common_ + 28, 1);
        return read<u16>(common_ + 28) == 1 ? ok::Status::success()
                                            : ok::Status::fault("virtio-pci queue activation failed");
    }

    void notify(u16 number)
    {
        write<u16>(queue_notify_[number], number);
    }

    // Reading the ISR deasserts INTx; true when this function had raised it.
    bool acknowledge()
    {
        return read<u8>(isr_) != 0;
    }

    [[nodiscard]] ok::Result<ok::interrupt::PlatformLine> interrupt_line() const
    {
        return ok::interrupt::pci_intx_line(slot_, config_byte(0x3d), config_byte(0x3c));
    }

    // Clears the command register's INTx mask set at discovery.
    void enable_interrupts()
    {
        config16(4, static_cast<u16>(config32(4)) & ~u16{0x400});
    }

    [[nodiscard]] u8 config8(u32 offset) const
    {
        return *reinterpret_cast<volatile u8*>(device_ + offset);
    }

    void config8(u32 offset, u8 value)
    {
        barrier();
        *reinterpret_cast<volatile u8*>(device_ + offset) = value;
        barrier();
    }

private:
    // The BARs as someone else programmed them (32-bit memory BARs only).
    bool adopt_bars()
    {
        bars_ = {};
        bar_sizes_ = {};
        for (u8 bar = 0; bar < 6; ++bar)
        {
            const auto offset = static_cast<u16>(16 + bar * 4);
            const auto value = config32(offset);
            if (value & 1)
            {
                continue;
            }
            const bool wide = (value & 6) == 4;
            if (wide && (bar == 5 || config32(static_cast<u16>(offset + 4))))
            {
                return false;
            }
            const auto base = value & ~u32{15};
            if (base)
            {
                bars_[bar] = map_bar(base);
                bar_sizes_[bar] = 0x100000; // Bounded by the capability check below.
            }
            if (wide)
            {
                ++bar;
            }
        }
        return true;
    }

    ok::Status configure_bars()
    {
        bars_ = {};
        bar_sizes_ = {};
        const auto window = os::drivers::pci::slot_window(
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
                return ok::Status::unsupported("unsupported virtio-pci BAR type");
            }
            u32 high_mask = 0xffffffff;
            if (wide)
            {
                if (bar == 5)
                {
                    return ok::Status::unsupported("virtio-pci 64-bit BAR at the last slot");
                }
                const auto high_offset = static_cast<u16>(offset + 4);
                config32(high_offset, 0xffffffff);
                high_mask = config32(high_offset);
                config32(high_offset, 0);
            }
            config32(offset, 0xffffffff);
            const auto mask = config32(offset) & ~u32(15);
            config32(offset, original);
            if (high_mask != 0xffffffff)
            {
                return ok::Status::unsupported("virtio-pci BAR size exceeds the 32-bit window");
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
                return ok::Status::unsupported("virtio-pci BAR exceeds the platform window");
            }
            next = (next + size - 1) & ~uptr(size - 1);
            if (next > end || size > end - next)
            {
                return ok::Status::unsupported("virtio-pci BARs exceed the platform window");
            }
            bars_[bar] = map_bar(next);
            bar_sizes_[bar] = size;
            config32(offset, static_cast<u32>(next) | (original & 15));
            if (wide)
            {
                config32(static_cast<u16>(16 + (++bar) * 4), 0);
            }
            next += size;
        }
        return ok::Status::success();
    }

    ok::Status load_caps()
    {
        common_ = notify_ = isr_ = device_ = 0;
        notify_multiplier_ = notify_length_ = 0;
        if (!(config32(4) & (1u << 20)))
        {
            return ok::Status::unsupported("virtio-pci function lacks capabilities");
        }
        std::array<bool, 64> seen{};
        u8 cap = config_byte(0x34) & 0xfc;
        for (usize guard = 0; cap && guard < 48; ++guard)
        {
            if (cap < 0x40 || cap > 0xf0 || seen[cap / 4])
            {
                return ok::Status::invalid_argument("invalid virtio-pci capability chain");
            }
            seen[cap / 4] = true;
            const u8 next = config_byte(cap + 1) & 0xfc;
            const u8 length = config_byte(cap + 2);
            if (config_byte(cap) == 9 && length >= 16 && static_cast<u16>(cap) + length <= 0x100)
            {
                const auto type = config_byte(cap + 3);
                const auto bar = config_byte(cap + 4);
                const auto offset = config32(cap + 8);
                const auto size = config32(cap + 12);
                if (type >= 1 && type <= 4)
                {
                    if (bar >= 6 || !bars_[bar] || offset > bar_sizes_[bar] || size > bar_sizes_[bar] - offset)
                    {
                        return ok::Status::invalid_argument("virtio-pci capability exceeds its BAR");
                    }
                    const auto address = bars_[bar] + offset;
                    if (type == 1 && size >= 56)
                    {
                        common_ = address;
                    }
                    if (type == 2 && size >= 2 && length >= 20)
                    {
                        notify_ = address;
                        notify_length_ = size;
                        notify_multiplier_ = config32(cap + 16);
                    }
                    if (type == 3 && size >= 1)
                    {
                        isr_ = address;
                    }
                    if (type == 4)
                    {
                        device_ = address;
                    }
                }
            }
            cap = next;
        }
        if (cap || !common_ || !notify_ || !isr_)
        {
            return ok::Status::unsupported("incomplete virtio-pci capabilities");
        }
        return ok::Status::success();
    }

    void write_address(uptr address, const void* pointer)
    {
        const auto value = physical(pointer);
        write<u32>(address, static_cast<u32>(value));
        write<u32>(address + 4, static_cast<u32>(value >> 32));
    }

    static uptr map_bar(uptr address)
    {
#if defined(__mips__)
        return static_cast<uptr>(static_cast<ok::i32>(address | 0xa0000000u));
#else
        return address;
#endif
    }

    std::array<uptr, 6> bars_{};
    std::array<u32, 6> bar_sizes_{};
    uptr common_{}, notify_{}, isr_{}, device_{};
    std::array<uptr, 2> queue_notify_{};
    u32 notify_multiplier_{}, notify_length_{};
};

#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
using Transport = MmioTransport;

inline ok::Status discover(Transport& transport, u32 device_id, usize instance)
{
    return transport.discover(device_id, instance);
}
#else
using Transport = PciTransport;

inline ok::Status discover(Transport& transport, u32 device_id, usize instance)
{
    return transport.discover(static_cast<u16>(0x1040 + device_id), instance);
}
#endif

template <class Device>
ok::Status reset(Device& transport)
{
    transport.status(0);
    auto start = ok::arch::monotonic_nanoseconds();
    detail::PollLimit limit{start ? start.value() : 0};
    while (transport.status())
    {
        auto now = ok::arch::monotonic_nanoseconds();
        if (!start || !now || limit.expired(now.value()) || now.value() - start.value() >= 2'000'000'000)
        {
            return ok::Status::io_error("Virtio reset did not complete");
        }
    }
    barrier();
    return ok::Status::success();
}

// Negotiate only after observing status zero.
inline ok::Status negotiate(Transport& transport)
{
    transport.status(status_acknowledge | status_driver);
    transport.features(0, 0);
    if (!(transport.features(1) & 1))
    {
        return ok::Status::unsupported("Virtio device does not offer VERSION_1");
    }
    transport.features(1, 1);
    transport.status(status_acknowledge | status_driver | status_features_ok);
    if (!(transport.status() & status_features_ok))
    {
        return ok::Status::unsupported("Virtio feature negotiation failed");
    }
    return ok::Status::success();
}

} // namespace os::drivers::virtio
