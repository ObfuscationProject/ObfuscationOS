#pragma once

#include "../virtio/io.hpp"

namespace os::drivers::pci
{
using ok::u16;
using ok::u32;
using ok::u8;
using ok::uptr;
using virtio::barrier;
using virtio::read;
using virtio::write;

// Bus zero. Only the kernel can serialize selector and data across modules.
class Configuration
{
protected:
    u8 slot_{}, function_{};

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
        config16_dword(offset, value);
#elif defined(__powerpc__) || defined(__PPC__)
        *reinterpret_cast<volatile u32*>(0xe0008000) = config_address(offset);
        barrier();
        write<u16>(0xe0008004 + (offset & 2), value);
#else
        static_cast<void>(offset);
        static_cast<void>(value);
#endif
    }

    void config16_dword(u16 offset, u16 value)
    {
        // Do not echo write-one-to-clear status bits.
        const u32 prior = offset == 4 ? 0 : config32(offset);
        const auto shift = (offset & 2) * 8;
        config32(offset, (prior & ~(0xffffu << shift)) | (u32{value} << shift));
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
};
} // namespace os::drivers::pci
