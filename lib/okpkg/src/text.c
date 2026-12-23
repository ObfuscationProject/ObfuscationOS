/* A small formatter (%s %c %d %u %lu %zu %%) so the package tools need no
 * stdio: musl's printf family links the long double conversions, which
 * MIPS64 N64 cannot link without the binary128 compiler-runtime supplement
 * (tools/mips64_softfp.py). */
#include <okpkg/okpkg.h>
#include <string.h>

struct sink
{
    char* out;
    size_t capacity;
    size_t length;
};

static void put(struct sink* sink, char c)
{
    if (sink->length + 1 < sink->capacity)
    {
        sink->out[sink->length] = c;
    }
    ++sink->length;
}

static void put_unsigned(struct sink* sink, unsigned long long value)
{
    char digits[24];
    size_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count)
    {
        put(sink, digits[--count]);
    }
}

size_t okpkg_vformat(char* out, size_t capacity, const char* format, va_list args)
{
    struct sink sink = {out, capacity, 0};
    for (const char* p = format; *p; ++p)
    {
        if (*p != '%')
        {
            put(&sink, *p);
            continue;
        }
        ++p;
        if (*p == 's')
        {
            const char* text = va_arg(args, const char*);
            for (; *text; ++text)
            {
                put(&sink, *text);
            }
        }
        else if (*p == 'c')
        {
            put(&sink, (char)va_arg(args, int));
        }
        else if (*p == 'd')
        {
            int value = va_arg(args, int);
            if (value < 0)
            {
                put(&sink, '-');
                put_unsigned(&sink, (unsigned long long)(-(long long)value));
            }
            else
            {
                put_unsigned(&sink, (unsigned long long)value);
            }
        }
        else if (*p == 'u')
        {
            put_unsigned(&sink, va_arg(args, unsigned));
        }
        else if (p[0] == 'l' && p[1] == 'u')
        {
            put_unsigned(&sink, va_arg(args, unsigned long));
            ++p;
        }
        else if (p[0] == 'z' && p[1] == 'u')
        {
            put_unsigned(&sink, va_arg(args, size_t));
            ++p;
        }
        else if (*p == '%')
        {
            put(&sink, '%');
        }
        else
        {
            /* Unknown conversions are a programming error; show them. */
            put(&sink, '%');
            if (!*p)
            {
                break;
            }
            put(&sink, *p);
        }
    }
    if (capacity)
    {
        out[sink.length < capacity ? sink.length : capacity - 1] = '\0';
    }
    return sink.length;
}

size_t okpkg_format(char* out, size_t capacity, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    size_t length = okpkg_vformat(out, capacity, format, args);
    va_end(args);
    return length;
}
