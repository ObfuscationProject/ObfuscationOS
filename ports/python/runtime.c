/* Compiler support functions some profiles' toolchains do not have.
 *
 * MIPS64: the mips64-elf libgcc has no objects of the n64 ABI
 * (ports/README.md), and GCC calls __popcountdi2 for __builtin_popcount.
 *
 * mips, ppc and rv32: these processors have no 64-bit atomic operation, and
 * the bare-metal compilers bring no libatomic. The functions below do what
 * libatomic does there: one lock per process for all such objects. The two
 * without a size in their name are for objects Clang thinks may be unaligned. */
#if defined(__mips64)
int __popcountdi2(unsigned long value)
{
    value -= (value >> 1) & 0x5555555555555555ul;
    value = (value & 0x3333333333333333ul) + ((value >> 2) & 0x3333333333333333ul);
    value = (value + (value >> 4)) & 0x0f0f0f0f0f0f0f0ful;
    return (int)((value * 0x0101010101010101ul) >> 56);
}
#else
#include <sched.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The compiler knows the library's names as builtins, so C names of our own
 * carry them as assembler names. */
#define NAMED(name) __asm__(#name)

static int locked;

static void lock(void)
{
    while (__atomic_exchange_n(&locked, 1, __ATOMIC_ACQUIRE))
    {
        sched_yield();
    }
}

static void unlock(void)
{
    __atomic_store_n(&locked, 0, __ATOMIC_RELEASE);
}

uint64_t load_8(const volatile void* object, int order) NAMED(__atomic_load_8);
void store_8(volatile void* object, uint64_t value, int order) NAMED(__atomic_store_8);
_Bool compare_exchange_8(
    volatile void* object,
    void* expected,
    uint64_t value,
    _Bool weak,
    int success,
    int failure
) NAMED(__atomic_compare_exchange_8);

void load_any(size_t size, const void* object, void* result, int order) NAMED(__atomic_load);
void store_any(size_t size, void* object, const void* value, int order) NAMED(__atomic_store);

void load_any(size_t size, const void* object, void* result, int order)
{
    (void)order;
    lock();
    memcpy(result, object, size);
    unlock();
}

void store_any(size_t size, void* object, const void* value, int order)
{
    (void)order;
    lock();
    memcpy(object, value, size);
    unlock();
}

uint64_t load_8(const volatile void* object, int order)
{
    (void)order;
    lock();
    const uint64_t value = *(const volatile uint64_t*)object;
    unlock();
    return value;
}

void store_8(volatile void* object, uint64_t value, int order)
{
    (void)order;
    lock();
    *(volatile uint64_t*)object = value;
    unlock();
}

_Bool compare_exchange_8(volatile void* object, void* expected, uint64_t value, _Bool weak, int success, int failure)
{
    (void)weak;
    (void)success;
    (void)failure;
    uint64_t* wanted = expected;
    lock();
    const uint64_t old = *(volatile uint64_t*)object;
    const _Bool same = old == *wanted;
    if (same)
    {
        *(volatile uint64_t*)object = value;
    }
    else
    {
        *wanted = old;
    }
    unlock();
    return same;
}

#define CHANGE(function, name, result)                                                                                 \
    uint64_t function(volatile void* object, uint64_t value, int order) NAMED(name);                                   \
    uint64_t function(volatile void* object, uint64_t value, int order)                                                \
    {                                                                                                                  \
        (void)order;                                                                                                   \
        lock();                                                                                                        \
        const uint64_t old = *(volatile uint64_t*)object;                                                              \
        *(volatile uint64_t*)object = (result);                                                                        \
        unlock();                                                                                                      \
        return old;                                                                                                    \
    }

CHANGE(exchange_8, __atomic_exchange_8, value)
CHANGE(fetch_add_8, __atomic_fetch_add_8, old + value)
CHANGE(fetch_sub_8, __atomic_fetch_sub_8, old - value)
CHANGE(fetch_and_8, __atomic_fetch_and_8, old& value)
CHANGE(fetch_or_8, __atomic_fetch_or_8, old | value)
CHANGE(fetch_xor_8, __atomic_fetch_xor_8, old ^ value)
#endif
