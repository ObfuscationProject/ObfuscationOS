#pragma once

// Modern (version 1) Virtio transports for the display, input and sound driver
// modules: virtio-mmio on the Arm and RISC-V virt boards, virtio-pci on the
// other profiles, the same split the block, entropy and network drivers use.
// Input can bind an interrupt after startup.
//
// Claiming: the kernel rescue console drives the first Virtio keyboard and
// mouse of a virt board itself (docs/modules/display-input.md in the kernel).
// A device whose status register is not zero belongs to someone else and is
// skipped, so a module only takes devices nobody has claimed.

#include <ok/arch/clock.hpp>
#include <ok/core/types.hpp>
#include <ok/interrupt/platform.hpp>
#include "../pci/window.hpp"
#include "reset.hpp"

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

inline void barrier()
{
#if defined(__aarch64__) || defined(__arm__)
    asm volatile("dmb sy" ::: "memory");
#elif defined(__riscv)
    asm volatile("fence iorw, iorw" ::: "memory");
#elif defined(__loongarch__)
    asm volatile("dbar 0" ::: "memory");
#elif defined(__mips__) || defined(__powerpc__) || defined(__PPC__)
    asm volatile("sync" ::: "memory");
#else
    asm volatile("mfence" ::: "memory");
#endif
}

template <typename T>
constexpr T little(T value)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    if constexpr (sizeof(T) == 2)
    {
        return static_cast<T>(__builtin_bswap16(static_cast<u16>(value)));
    }
    if constexpr (sizeof(T) == 4)
    {
        return static_cast<T>(__builtin_bswap32(static_cast<u32>(value)));
    }
    if constexpr (sizeof(T) == 8)
    {
        return static_cast<T>(__builtin_bswap64(static_cast<u64>(value)));
    }
#endif
    return value;
}

template <typename T>
T read(uptr address)
{
    const auto value = *reinterpret_cast<volatile T*>(address);
    barrier();
    return little(value);
}

template <typename T>
void write(uptr address, T value)
{
    barrier();
    *reinterpret_cast<volatile T*>(address) = little(value);
    barrier();
}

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

template <typename Device>
bool start_device(Device& device, bool legacy = false)
{
    const u8 expected = status_acknowledge | status_driver | (legacy ? 0 : status_features_ok);
    if (device.status() != expected)
    {
        return false;
    }
    device.status(expected | status_driver_ok);
    return device.status() == (expected | status_driver_ok);
}

// Publish a multi-field snapshot only when it belongs to one generation.
template <typename Values, typename Generation, typename Sample>
bool read_stable(Values& out, Generation generation, Sample sample)
{
    for (usize attempt = 0; attempt < 8; ++attempt)
    {
        const auto before = generation();
        const auto values = sample();
        if (before == generation())
        {
            out = values;
            return true;
        }
    }
    return false;
}

// Version 1 MMIO has no configuration generation register.
template <typename Values, typename Sample>
bool read_legacy(Values& out, Sample sample)
{
    for (usize attempt = 0; attempt < 8; ++attempt)
    {
        const auto values = sample();
        if (values == sample())
        {
            out = values;
            return true;
        }
    }
    return false;
}

struct DeviceConfig
{
    uptr address{};
    u32 length{};
    uptr generation{};
    bool mmio{};

    [[nodiscard]] bool contains(u32 offset, usize bytes) const
    {
        return address && offset <= length && bytes <= length - offset;
    }

    [[nodiscard]] bool write8(u32 offset, u8 value) const
    {
        if (!contains(offset, 1))
        {
            return false;
        }
        write<u8>(address + offset, value);
        return true;
    }

    template <typename T, usize Count>
    [[nodiscard]] bool load(u32 offset, std::array<T, Count>& out) const
    {
        static_assert(Count && (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4));
        if (!contains(offset, Count * sizeof(T)) || (address + offset) % sizeof(T))
        {
            return false;
        }
        auto sample = [&]
        {
            std::array<T, Count> values{};
            for (usize i = 0; i < Count; ++i)
            {
                values[i] = read<T>(address + offset + i * sizeof(T));
            }
            return values;
        };
        if (!generation)
        {
            return mmio && read_legacy(out, sample);
        }
        return read_stable(out, [&]() -> u32 { return mmio ? read<u32>(generation) : read<u8>(generation); }, sample);
    }
};

// Both legacy MMIO platforms use little-endian guest-native fields.
inline DeviceConfig mmio_configuration(uptr base)
{
    if (!base)
    {
        return {};
    }
    const auto version = read<u32>(base + 4);
    if (version != 1 && version != 2)
    {
        return {};
    }
    // The smallest platform slot is 512 bytes including the registers.
    return {base + 0x100, 0x100, version == 1 ? 0 : base + 0xfc, true};
}

inline constexpr usize queue_capacity = 4;

class MmioTransport
{
public:
    // The `instance`-th unclaimed device with this Virtio device ID.
    ok::Status discover(u32 device_id, usize instance)
    {
        base_ = 0;
        configured_ = {};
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
        bool matched = false;
        usize seen = 0;
        for (usize i = 0; i < count; ++i)
        {
            const auto candidate = first + i * stride;
            if (read<u32>(candidate) != 0x74726976 || read<u32>(candidate + 8) != device_id)
            {
                continue;
            }
            matched = true;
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
        if (matched && !instance)
        {
            return ok::Status::unsupported("matching Virtio device unavailable");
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
        if (!value)
        {
            configured_ = {};
        }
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
        return setup_dma(number, size, physical(descriptors), physical(available), physical(used));
    }

    // A coherent allocation may use a CPU alias unrelated to its bus address.
    ok::Status setup_dma(u16 number, u16 size, u64 descriptors, u64 available, u64 used)
    {
        if (!base_ || number >= configured_.size() || configured_[number] || !size || (size & (size - 1)))
        {
            return ok::Status::invalid_argument("invalid virtio-mmio queue");
        }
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
        if (read<u32>(base_ + 0x44) != 1)
        {
            return ok::Status::fault("virtio-mmio queue activation failed");
        }
        configured_[number] = true;
        return {};
    }

    bool notify(u16 number)
    {
        if (number >= configured_.size() || !configured_[number])
        {
            return false;
        }
        write<u32>(base_ + 0x50, number);
        return true;
    }

    u32 acknowledge()
    {
        const auto pending = read<u32>(base_ + 0x60);
        if (pending)
        {
            write<u32>(base_ + 0x64, pending);
        }
        return pending;
    }

    [[nodiscard]] ok::Result<ok::interrupt::PlatformLine> interrupt_line() const
    {
        return ok::interrupt::virtio_mmio_line(slot_);
    }

    void enable_interrupts()
    {
    }

    bool mask_interrupts()
    {
        return false; // MMIO has no function mask. Keep acknowledging through reset.
    }

    [[nodiscard]] DeviceConfig configuration() const
    {
        return mmio_configuration(base_);
    }

private:
    void write_address(uptr address, u64 value)
    {
        write<u32>(address, static_cast<u32>(value));
        write<u32>(address + 4, static_cast<u32>(value >> 32));
    }

    std::array<bool, queue_capacity> configured_{};
    uptr base_{};
    usize slot_{};
};

// The transports share the register layout but require different device fields.
struct PciCapabilities
{
    uptr common{}, notify{}, isr{}, device{};
    u32 multiplier{}, notify_length{}, device_length{};

    template <typename Read>
    ok::Status load(Read word, const std::array<uptr, 6>& bars, const std::array<u32, 6>& sizes)
    {
        auto byte = [&](u16 offset) { return static_cast<u8>(word(offset & 0xfc) >> ((offset & 3) * 8)); };

        struct Region
        {
            uptr start{};
            u32 length{};
        };

        Region regions[5]{};
        if (!(word(4) & (1u << 20)))
        {
            return ok::Status::unsupported("virtio-pci function lacks capabilities");
        }
        std::array<bool, 64> seen{};
        u8 cap = byte(0x34) & 0xfc;
        for (usize guard = 0; cap && guard < 48; ++guard)
        {
            if (cap < 0x40 || cap > 0xf0 || seen[cap / 4])
            {
                return ok::Status::invalid_argument("invalid virtio-pci capability chain");
            }
            seen[cap / 4] = true;
            const u8 next = byte(cap + 1) & 0xfc;
            const u8 length = byte(cap + 2);
            if (byte(cap) == 9)
            {
                if (length < 16 || static_cast<u16>(cap) + length > 0x100)
                {
                    return ok::Status::invalid_argument("truncated virtio-pci capability");
                }
                const auto type = byte(cap + 3);
                const auto bar = byte(cap + 4);
                const auto offset = word(cap + 8);
                const auto size = word(cap + 12);
                if (type >= 1 && type <= 4)
                {
                    if (bar >= 6 || !bars[bar] || offset > sizes[bar] || size > sizes[bar] - offset)
                    {
                        return ok::Status::invalid_argument("virtio-pci capability exceeds its BAR");
                    }
                    const auto address = bars[bar] + offset;
                    if (regions[type].start)
                    {
                        return ok::Status::invalid_argument("duplicate virtio-pci capability");
                    }
                    for (const auto& other : regions)
                    {
                        if (size && other.length
                            && (address < other.start ? other.start - address < size
                                                      : address - other.start < other.length))
                        {
                            return ok::Status::invalid_argument("overlapping virtio-pci capabilities");
                        }
                    }
                    regions[type] = {address, size};
                    if (type == 2)
                    {
                        if (length < 20)
                        {
                            return ok::Status::invalid_argument("short virtio-pci notify capability");
                        }
                        multiplier = word(cap + 16);
                    }
                }
            }
            cap = next;
        }
        if (cap || regions[1].length < 56 || regions[2].length < 2 || (regions[3].start && !regions[3].length))
        {
            return ok::Status::unsupported("incomplete virtio-pci capabilities");
        }
        if ((regions[1].start & 3) || (regions[2].start & 1) || (multiplier & 1))
        {
            return ok::Status::invalid_argument("unaligned virtio-pci registers");
        }
        common = regions[1].start;
        notify = regions[2].start;
        notify_length = regions[2].length;
        isr = regions[3].start;
        device = regions[4].start;
        device_length = regions[4].length;
        return ok::Status::success();
    }
};

class PciTransport
{
public:
    // The `instance`-th unclaimed function with this modern Virtio PCI device
    // ID (0x1040 + the Virtio device ID).
    ok::Status discover(u16 pci_device_id, usize instance)
    {
        queue_notify_ = {};
        common_ = device_ = 0;
#if !defined(__x86_64__) && !defined(__i386__) && !defined(__loongarch__) && !defined(__mips__)                        \
    && !defined(__powerpc__) && !defined(__PPC__)
        static_cast<void>(pci_device_id);
        static_cast<void>(instance);
        return ok::Status::not_found("virtio-pci is unavailable on this platform");
#else
        bool matched = false;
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
                matched = true;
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
        if (matched && !instance)
        {
            return ok::Status::unsupported("matching Virtio device unavailable");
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
        if (!value)
        {
            queue_notify_ = {};
        }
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
        return setup_dma(number, size, physical(descriptors), physical(available), physical(used));
    }

    // A coherent allocation may use a CPU alias unrelated to its bus address.
    ok::Status setup_dma(u16 number, u16 size, u64 descriptors, u64 available, u64 used)
    {
        if (!common_ || number >= queue_notify_.size() || queue_notify_[number] || !size || (size & (size - 1))
            || number >= read<u16>(common_ + 18))
        {
            return ok::Status::invalid_argument("invalid virtio-pci queue");
        }
        write<u16>(common_ + 22, number);
        if (read<u16>(common_ + 24) < size || read<u16>(common_ + 28))
        {
            return ok::Status::unsupported("virtio-pci queue unavailable or too small");
        }
        write<u16>(common_ + 24, size);
        const u64 offset = u64{read<u16>(common_ + 30)} * notify_multiplier_;
        if (!notify_ || ((notify_ + offset) & 1) || offset > notify_length_ || 2 > notify_length_ - offset)
        {
            return ok::Status::invalid_argument("virtio-pci notification exceeds its capability");
        }
        write_address(common_ + 32, descriptors);
        write_address(common_ + 40, available);
        write_address(common_ + 48, used);
        write<u16>(common_ + 28, 1);
        if (read<u16>(common_ + 28) != 1)
        {
            return ok::Status::fault("virtio-pci queue activation failed");
        }
        queue_notify_[number] = notify_ + static_cast<uptr>(offset);
        return {};
    }

    bool notify(u16 number)
    {
        if (number >= queue_notify_.size() || !queue_notify_[number])
        {
            return false;
        }
        write<u16>(queue_notify_[number], number);
        return true;
    }

    // Reading the ISR deasserts INTx. Bit zero identifies a queue interrupt.
    u32 acknowledge()
    {
        return read<u8>(isr_);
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

    bool mask_interrupts()
    {
        config16(4, static_cast<u16>(config32(4)) | 0x400);
        const auto command = config32(4);
        return command != ~u32{} && (command & 0x400);
    }

    [[nodiscard]] DeviceConfig configuration() const
    {
        return {device_, device_length_, common_ + 21, false};
    }

private:
    u32 config32(u16 offset) const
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
        // Malta firmware configures native-endian GT data, with an LE index.
        write<u32>(malta_bridge() + 0xcf8, config_address(offset));
        const u32 value = *reinterpret_cast<volatile u32*>(malta_bridge() + 0xcfc);
        barrier();
        return value;
#elif defined(__powerpc__) || defined(__PPC__)
        // ppce500 reverses that arrangement: BE index, LE configuration data.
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

    [[nodiscard]] u8 config_byte(u16 offset) const
    {
        return static_cast<u8>(config32(offset) >> ((offset & 3) * 8));
    }

    void config16(u16 offset, u16 value)
    {
#if defined(__x86_64__) || defined(__i386__)
        const u32 address = config_address(offset);
        asm volatile("outl %0, %1" ::"a"(address), "Nd"(u16{0xcf8}));
        asm volatile("outw %0, %1" ::"a"(value), "Nd"(static_cast<u16>(0xcfc + (offset & 2))));
#elif defined(__loongarch__)
        write<u16>(0x20000000 + (uptr{slot_} << 15) + (uptr{function_} << 12) + offset, value);
#elif defined(__mips__)
        // Do not echo write-one-to-clear status bits.
        const u32 prior = offset == 4 ? 0 : config32(offset);
        const auto shift = (offset & 2) * 8;
        config32(offset, (prior & ~(0xffffu << shift)) | (u32{value} << shift));
#elif defined(__powerpc__) || defined(__PPC__)
        *reinterpret_cast<volatile u32*>(0xe0008000) = config_address(offset);
        barrier();
        write<u16>(0xe0008004 + (offset & 2), value);
#else
        static_cast<void>(offset);
        static_cast<void>(value);
#endif
    }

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
        return load_caps([this](u16 offset) { return config32(offset); });
    }

    template <typename Read>
    ok::Status load_caps(Read word)
    {
        common_ = notify_ = isr_ = device_ = 0;
        device_length_ = 0;
        notify_multiplier_ = notify_length_ = 0;
        PciCapabilities caps;
        if (auto status = caps.load(word, bars_, bar_sizes_); !status)
        {
            return status;
        }
        if (!caps.isr)
        {
            return ok::Status::unsupported("incomplete virtio-pci shared capabilities");
        }
        common_ = caps.common;
        notify_ = caps.notify;
        notify_length_ = caps.notify_length;
        notify_multiplier_ = caps.multiplier;
        isr_ = caps.isr;
        device_ = caps.device;
        device_length_ = caps.device_length;
        return ok::Status::success();
    }

    void write_address(uptr address, u64 value)
    {
        write<u32>(address, static_cast<u32>(value));
        write<u32>(address + 4, static_cast<u32>(value >> 32));
    }

    [[nodiscard]] u32 config_address(u16 offset) const
    {
        return 0x80000000 | (u32{slot_} << 11) | (u32{function_} << 8) | (offset & 0xfc);
    }

    static uptr malta_bridge()
    {
        return static_cast<uptr>(static_cast<ok::i32>(0xbbe00000u));
    }

    static uptr map_bar(uptr address)
    {
#if defined(__mips__)
        return static_cast<uptr>(static_cast<ok::i32>(address | 0xa0000000u));
#else
        return address;
#endif
    }

    u8 slot_{}, function_{};
    std::array<uptr, 6> bars_{};
    std::array<u32, 6> bar_sizes_{};
    uptr common_{}, notify_{}, isr_{}, device_{};
    std::array<uptr, queue_capacity> queue_notify_{};
    u32 notify_multiplier_{}, notify_length_{}, device_length_{};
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

// Reset, acknowledge and negotiate VIRTIO_F_VERSION_1 and nothing else.
template <typename Bus>
ok::Status negotiate(Bus& transport)
{
    if (auto status = reset_device(transport); !status)
    {
        return status;
    }
    transport.status(status_acknowledge);
    if (transport.status() != status_acknowledge)
    {
        return ok::Status::fault("Virtio acknowledgement failed");
    }
    transport.status(status_acknowledge | status_driver);
    if (transport.status() != (status_acknowledge | status_driver))
    {
        return ok::Status::fault("Virtio driver status rejected");
    }
    transport.features(0, 0);
    if (!(transport.features(1) & 1))
    {
        return ok::Status::unsupported("Virtio device does not offer VERSION_1");
    }
    transport.features(1, 1);
    if (transport.status() != (status_acknowledge | status_driver))
    {
        return ok::Status::fault("Virtio status changed during negotiation");
    }
    transport.status(status_acknowledge | status_driver | status_features_ok);
    if (transport.status() != (status_acknowledge | status_driver | status_features_ok))
    {
        return ok::Status::unsupported("Virtio feature negotiation failed");
    }
    return ok::Status::success();
}

} // namespace os::drivers::virtio
