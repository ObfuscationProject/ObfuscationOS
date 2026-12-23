#ifndef OK_SEAT_TEXT_H
#define OK_SEAT_TEXT_H

/*
 * Whole-line text records. okcrt's printf writes one byte per system call
 * and reads %llu as an unsigned long, so records from several processes
 * would interleave on the console and 64-bit values would be wrong on the
 * ILP32 profiles; a record is therefore built here and written once.
 */

#include <unistd.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct text_line
{
    char bytes[256];
    size_t size;
    int overflow;
};

static inline void text_reset(struct text_line* t)
{
    t->size = 0;
    t->overflow = 0;
}

static inline struct text_line* text_add(struct text_line* t, const char* s)
{
    size_t length = strlen(s);
    if (length > sizeof(t->bytes) - t->size)
    {
        t->overflow = 1;
        return t;
    }
    memcpy(t->bytes + t->size, s, length);
    t->size += length;
    return t;
}

static inline struct text_line* text_u64(struct text_line* t, uint64_t value)
{
    char digits[21], reversed[21];
    size_t count = 0;
    do
    {
        reversed[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    for (size_t i = 0; i < count; ++i)
    {
        digits[i] = reversed[count - 1 - i];
    }
    digits[count] = 0;
    return text_add(t, digits);
}

static inline struct text_line* text_i64(struct text_line* t, int64_t value)
{
    if (value < 0)
    {
        text_add(t, "-");
        return text_u64(t, (uint64_t)0 - (uint64_t)value);
    }
    return text_u64(t, (uint64_t)value);
}

/* key=value pairs with a leading space. */
static inline struct text_line* text_kv(struct text_line* t, const char* key, uint64_t value)
{
    text_add(t, " ");
    text_add(t, key);
    text_add(t, "=");
    return text_u64(t, value);
}

static inline struct text_line* text_ks(struct text_line* t, const char* key, const char* value)
{
    text_add(t, " ");
    text_add(t, key);
    text_add(t, "=");
    return text_add(t, value);
}

static inline int text_emit(int fd, struct text_line* t)
{
    if (t->overflow)
    {
        return -1;
    }
    size_t sent = 0;
    while (sent < t->size)
    {
        ssize_t count = write(fd, t->bytes + sent, t->size - sent);
        if (count <= 0)
        {
            return -1;
        }
        sent += (size_t)count;
    }
    return 0;
}

#endif
