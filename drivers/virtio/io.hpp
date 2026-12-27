#pragma once

#include <ok/core/types.hpp>

namespace os::drivers::virtio
{
using ok::u16;
using ok::u32;
using ok::u64;
using ok::uptr;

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
} // namespace os::drivers::virtio
