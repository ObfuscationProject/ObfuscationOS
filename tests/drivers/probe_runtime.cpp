// The run-time support that the kernel's own entry object provides, for driver
// probes that link the exported kernel library without that object.
#include "ok/core/types.hpp"

extern "C"
{
    int memcmp(const void* left, const void* right, ok::usize size)
    {
        const auto* a = static_cast<const unsigned char*>(left);
        const auto* b = static_cast<const unsigned char*>(right);
        for (; size; --size, ++a, ++b)
        {
            if (*a != *b)
            {
                return *a - *b;
            }
        }
        return 0;
    }

    void* memmove(void* target, const void* source, ok::usize size)
    {
        auto* to = static_cast<unsigned char*>(target);
        const auto* from = static_cast<const unsigned char*>(source);
        if (reinterpret_cast<ok::uptr>(to) <= reinterpret_cast<ok::uptr>(from))
        {
            while (size--)
            {
                *to++ = *from++;
            }
        }
        else
        {
            while (size--)
            {
                to[size] = from[size];
            }
        }
        return target;
    }

    void* memchr(const void* data, int value, ok::usize size)
    {
        for (const auto* byte = static_cast<const unsigned char*>(data); size; --size, ++byte)
        {
            if (*byte == static_cast<unsigned char>(value))
            {
                return const_cast<unsigned char*>(byte);
            }
        }
        return nullptr;
    }

    ok::usize strlen(const char* text)
    {
        ok::usize size = 0;
        while (text[size])
        {
            ++size;
        }
        return size;
    }

    int atexit(void (*)())
    {
        return 0; // A probe never exits.
    }

    [[noreturn]] void __cxa_pure_virtual()
    {
        __builtin_trap();
    }

    void ok_platform_console_write_char(char)
    {
        // The probe writes its records to the serial port itself.
    }
}

namespace std
{
[[noreturn]] void terminate() noexcept
{
    __builtin_trap();
}
} // namespace std
