/* Classic single-disk ZIP and POSIX tar with GNU long names. All offsets are bounded before use. */
#include "archive.h"

#include "../image/inflate.h"

#include <errno.h>

#include <stdio.h>

#define LOCAL 0x04034b50u
#define CENTRAL 0x02014b50u
#define END 0x06054b50u

static int poll_work(arc_monitor m, size_t n, size_t total)
{
    return m.update && m.update(m.user, n, total) ? ECANCELED : 0;
}

static unsigned checksum(const byte* p, size_t n)
{
    unsigned table[256];
    for (unsigned i = 0; i < 256; i++)
    {
        unsigned v = i;
        for (int b = 0; b < 8; b++)
        {
            v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0);
        }
        table[i] = v;
    }
    unsigned crc = ~0u;
    for (size_t i = 0; i < n; i++)
    {
        crc = (crc >> 8) ^ table[(crc ^ p[i]) & 255];
    }
    return ~crc;
}

static int name_ok(const char* s)
{
    if (!*s)
    {
        return 0;
    }
    for (;;)
    {
        size_t n = strcspn(s, "/");
        if (!n || n > 255 || (n == 1 && s[0] == '.') || (n == 2 && !memcmp(s, "..", 2)))
        {
            return 0;
        }
        for (size_t i = 0; i < n; i++)
        {
            if ((unsigned char)s[i] < 32 || s[i] == 127)
            {
                return 0;
            }
        }
        if (!s[n])
        {
            return 1;
        }
        s += n + 1;
    }
}

/* ".." may only lead: behind a name it could start from where another link points. */
int arc_link_ok(const arc_entry* e)
{
    const byte *p = e->data, *end = p + e->size;
    if (!e->size || e->size >= ARC_PATH || memchr(p, 0, e->size) || *p == '/')
    {
        return 0;
    }
    size_t depth = 0;
    for (const char* s = e->name; (s = strchr(s, '/')); s++)
    {
        depth++;
    }
    int named = 0;
    while (p < end)
    {
        const byte* slash = memchr(p, '/', end - p);
        size_t n = (slash ? slash : end) - p;
        if (n == 2 && !memcmp(p, "..", 2))
        {
            if (named || !depth--)
            {
                return 0;
            }
        }
        else if (n && !(n == 1 && *p == '.'))
        {
            named = 1;
        }
        p = slash ? slash + 1 : end;
    }
    return 1;
}

static int validate(const archive* a)
{
    if (a->count > ARC_COUNT)
    {
        return EFBIG;
    }
    size_t total = 0;
    for (size_t i = 0; i < a->count; i++)
    {
        const arc_entry* e = a->entries + i;
        if (e->size > ARC_LIMIT - total)
        {
            return EFBIG;
        }
        total += e->size;
        if (!memchr(e->name, 0, ARC_PATH) || !name_ok(e->name) || (e->size && (!e->data || e->directory))
            || (e->link && (e->directory || !arc_link_ok(e))))
        {
            return EINVAL;
        }
        for (size_t j = 0; j < i; j++)
        {
            const arc_entry* f = a->entries + j;
            size_t x = strlen(e->name), y = strlen(f->name);
            if (!memcmp(e->name, f->name, x < y ? x : y)
                && (x == y || (x < y && !e->directory && f->name[x] == '/')
                    || (y < x && !f->directory && e->name[y] == '/')))
            {
                return EINVAL;
            }
        }
    }
    return 0;
}

void arc_free(archive* a)
{
    for (size_t i = 0; i < a->count; i++)
    {
        free(a->entries[i].data);
    }
    free(a->entries);
    *a = (archive){0};
}

static int member(archive* a, const byte* name, size_t n, int dir, size_t size, arc_entry** out)
{
    if (size > ARC_LIMIT - a->total || a->count >= ARC_COUNT)
    {
        return EFBIG;
    }
    while (n >= 2 && !memcmp(name, "./", 2))
    {
        name += 2;
        n -= 2;
    }
    if (dir && n && name[n - 1] == '/')
    {
        n--;
    }
    if (!n || n >= ARC_PATH || memchr(name, 0, n) || (dir && size))
    {
        return EINVAL;
    }
    if (!(a->count % 32))
    {
        arc_entry* next = realloc(a->entries, (a->count + 32) * sizeof(*next));
        if (!next)
        {
            return ENOMEM;
        }
        a->entries = next;
    }
    arc_entry* e = &a->entries[a->count++];
    *e = (arc_entry){.size = size, .directory = dir};
    memcpy(e->name, name, n);
    if (!name_ok(e->name))
    {
        return EINVAL;
    }
    if (size && !(e->data = malloc(size)))
    {
        return ENOMEM;
    }
    a->total += size;
    *out = e;
    return 0;
}

static int expand(const byte* src, size_t n, byte* dest, size_t length, arc_monitor m)
{
    inflater* z = malloc(sizeof(*z));
    if (!z)
    {
        return ENOMEM;
    }
    int error = inflate_raw(z, src, n) ? 0 : EINVAL;
    for (size_t i = 0; !error && i < length; i++)
    {
        if (!(i % 16384) && (error = poll_work(m, i, length)))
        {
            break;
        }
        int b = inflate_byte(z);
        if (b < 0)
        {
            error = EINVAL;
            break;
        }
        dest[i] = b;
    }
    if (!error && !inflate_end(z))
    {
        error = EINVAL;
    }
    free(z);
    return error;
}

static int read_zip(archive* a, const byte* p, size_t n, arc_monitor m)
{
    if (n < 22)
    {
        return EINVAL;
    }
    size_t end = n - 22;
    while (le32(p + end) != END || le16(p + end + 20) != n - 22 - end)
    {
        if (!end || n - end > 65557)
        {
            return EINVAL;
        }
        end--;
    }
    const byte* tail = p + end;
    size_t count = le16(tail + 10), base = le32(tail + 16), pos = base;
    if (count > ARC_COUNT)
    {
        return EFBIG;
    }
    if (le32(tail + 4) || le16(tail + 8) != count || base > end || le32(tail + 12) != end - base)
    {
        return EINVAL;
    }
    for (size_t i = 0; i < count; i++)
    {
        if (poll_work(m, i, count))
        {
            return ECANCELED;
        }
        const byte* c = p + pos;
        if (end - pos < 46 || le32(c) != CENTRAL)
        {
            return EINVAL;
        }
        unsigned flags = le16(c + 8), method = le16(c + 10), crc = le32(c + 16), mode = le16(c + 40);
        unsigned type = mode & 0170000;
        size_t packed = le32(c + 20), size = le32(c + 24), len = le16(c + 28), off = le32(c + 42);
        size_t record = 46 + len + le16(c + 30) + le16(c + 32);
        if (!len || record > end - pos || off > base || base - off < 30 || le16(c + 34) || flags & ~0x80eu
            || (method != 0 && method != 8) || (type && type != 0100000 && type != 0040000 && type != 0120000))
        {
            return EINVAL;
        }
        const byte* l = p + off;
        size_t header = 30 + len + le16(l + 28);
        if (le32(l) != LOCAL || le16(l + 6) != flags || le16(l + 8) != method || le16(l + 26) != len
            || header > base - off || packed > base - off - header || memcmp(c + 46, l + 30, len)
            || (!method && size != packed)
            || (!(flags & 8) && (le32(l + 14) != crc || le32(l + 18) != packed || le32(l + 22) != size)))
        {
            return EINVAL;
        }
        int dir = c[45 + len] == '/' || type == 0040000;
        arc_entry* e;
        int error = member(a, c + 46, len, dir, size, &e);
        if (error)
        {
            return error;
        }
        /* Only a Unix writer gives these bits a meaning. */
        e->mode = c[5] == 3 ? mode & 0777 : 0;
        e->link = type == 0120000;
        if (method)
        {
            error = expand(l + header, packed, e->data, size, m);
        }
        else if (size)
        {
            memcpy(e->data, l + header, size);
        }
        if (error || checksum(e->data, size) != crc)
        {
            return error ? error : EINVAL;
        }
        pos += record;
    }
    return pos == end ? 0 : EINVAL;
}

static int octal(const byte* p, size_t n, size_t* value)
{
    size_t v = 0, i = 0;
    while (i < n && p[i] == ' ')
    {
        i++;
    }
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++)
    {
        if (v > ARC_LIMIT / 8)
        {
            return EFBIG;
        }
        v = v * 8 + p[i] - '0';
    }
    for (; i < n; i++)
    {
        if (p[i] && p[i] != ' ')
        {
            return EINVAL;
        }
    }
    *value = v;
    return 0;
}

static unsigned tar_sum(const byte* h)
{
    unsigned sum = 0;
    for (int i = 0; i < 512; i++)
    {
        sum += i >= 148 && i < 156 ? 32 : h[i];
    }
    return sum;
}

static int pax_value(const byte* data, size_t size, char* out)
{
    if (!size || size >= ARC_PATH)
    {
        return EINVAL;
    }
    memcpy(out, data, size);
    out[size] = 0;
    return 0;
}

static int pax(const byte* data, size_t size, char* path, char* link)
{
    while (size)
    {
        size_t n = 0, i = 0;
        while (i < size && data[i] >= '0' && data[i] <= '9')
        {
            if (n > size / 10)
            {
                return EINVAL;
            }
            n = n * 10 + data[i++] - '0';
        }
        if (n > size || n < i + 4 || data[i++] != ' ' || data[n - 1] != '\n' || memchr(data, 0, n))
        {
            return EINVAL;
        }
        const byte* key = data + i;
        size_t len = n - i - 1;
        if ((len >= 5 && !memcmp(key, "path=", 5) && pax_value(key + 5, len - 5, path))
            || (len >= 9 && !memcmp(key, "linkpath=", 9) && pax_value(key + 9, len - 9, link))
            || (len >= 5 && !memcmp(key, "size=", 5)) || (len >= 10 && !memcmp(key, "GNU.sparse", 10)))
        {
            return EINVAL;
        }
        data += n;
        size -= n;
    }
    return 0;
}

/* The data of a GNU long name or link target ends with a zero. */
static int long_name(const byte* data, size_t size, char* out)
{
    const byte* end = memchr(data, 0, size);
    return end ? pax_value(data, end - data, out) : EINVAL;
}

static int read_tar(archive* a, const byte* p, size_t n, arc_monitor m)
{
    char extended[ARC_PATH] = "", target[ARC_PATH] = "";
    size_t pos = 0;
    while (n - pos >= 512)
    {
        if (poll_work(m, pos, n))
        {
            return ECANCELED;
        }
        const byte* h = p + pos;
        if (!*h)
        {
            if (*extended || *target || n - pos < 1024)
            {
                return EINVAL;
            }
            for (; pos < n; pos++)
            {
                if (p[pos])
                {
                    return EINVAL;
                }
            }
            return 0;
        }
        size_t sum, size;
        if (octal(h + 148, 8, &sum) || sum != tar_sum(h))
        {
            return EINVAL;
        }
        int error = octal(h + 124, 12, &size);
        if (error || size > ARC_LIMIT)
        {
            return error ? error : EFBIG;
        }
        size_t padded = (size + 511) / 512 * 512;
        pos += 512;
        if (padded > n - pos)
        {
            return EINVAL;
        }
        const byte* data = p + pos;
        pos += padded;
        if (h[156] == 'g')
        {
            /* Comments and times are of no use here, a name for every member is an error. */
            char all[ARC_PATH] = "";
            if ((error = pax(data, size, all, all)) || *all)
            {
                return EINVAL;
            }
            continue;
        }
        if (h[156] == 'x' || h[156] == 'L' || h[156] == 'K')
        {
            error = h[156] == 'x' ? pax(data, size, extended, target)
                                  : long_name(data, size, h[156] == 'L' ? extended : target);
            if (error)
            {
                return error;
            }
            continue;
        }
        int dir = h[156] == '5', link = h[156] == '2';
        size_t mode = 0;
        if ((!dir && !link && h[156] && h[156] != '0') || (link && size) || (!link && *target))
        {
            return EINVAL;
        }
        octal(h + 100, 8, &mode);
        char name[ARC_PATH];
        int prefix = !memcmp(h + 257, "ustar", 6) && h[345];
        snprintf(
            name,
            sizeof(name),
            "%.*s%s%.*s",
            prefix ? 155 : 0,
            (const char*)h + 345,
            prefix ? "/" : "",
            100,
            (const char*)h
        );
        if (*extended)
        {
            strcpy(name, extended);
            *extended = 0;
        }
        if (dir && (!strcmp(name, "./") || !strcmp(name, ".")) && !size)
        {
            continue;
        }
        if (link)
        {
            if (!*target)
            {
                snprintf(target, sizeof(target), "%.*s", 100, (const char*)h + 157);
            }
            data = (const byte*)target;
            size = strlen(target);
        }
        arc_entry* e;
        error = member(a, (byte*)name, strlen(name), dir, size, &e);
        if (error)
        {
            return error;
        }
        e->mode = mode & 0777;
        e->link = link;
        if (size)
        {
            memcpy(e->data, data, size);
        }
        *target = 0;
    }
    return EINVAL;
}

static int read_gzip(archive* a, const byte* p, size_t n, arc_monitor m)
{
    if (n < 18 || p[2] != 8 || p[3] & 224)
    {
        return EINVAL;
    }
    size_t pos = 10, end = n - 8, size = le32(p + n - 4);
    if (size > ARC_LIMIT)
    {
        return EFBIG;
    }
    if (p[3] & 4)
    {
        pos += 2 + le16(p + 10);
    }
    for (unsigned flag = 8; flag <= 16; flag *= 2)
    {
        if (p[3] & flag)
        {
            while (pos < end && p[pos])
            {
                pos++;
            }
            pos++;
        }
    }
    if (p[3] & 2)
    {
        if (pos + 2 > end || (checksum(p, pos) & 65535) != le16(p + pos))
        {
            return EINVAL;
        }
        pos += 2;
    }
    if (pos >= end)
    {
        return EINVAL;
    }
    byte* data = malloc(size ? size : 1);
    if (!data)
    {
        return ENOMEM;
    }
    int error = expand(p + pos, end - pos, data, size, m);
    if (!error)
    {
        error = checksum(data, size) == le32(p + end) ? read_tar(a, data, size, m) : EINVAL;
    }
    free(data);
    return error;
}

int arc_probe(const void* bytes, size_t n)
{
    const byte* p = bytes;
    size_t sum;
    return (n >= 4 && (le32(p) == LOCAL || le32(p) == END)) || (n >= 2 && le16(p) == 0x8b1f)
           || (n >= 512 && (!memcmp(p + 257, "ustar", 5) || (!octal(p + 148, 8, &sum) && sum == tar_sum(p))))
           || (n >= 1024 && !memcmp(p, (byte[1024]){0}, 1024));
}

int arc_read(archive* out, const void* bytes, size_t n, arc_monitor m)
{
    *out = (archive){0};
    const byte* p = bytes;
    if (n > ARC_LIMIT)
    {
        return EFBIG;
    }
    if (n < 4)
    {
        return EINVAL;
    }
    int error = poll_work(m, 0, n);
    if (!error)
    {
        error = le16(p) == 0x8b1f                    ? read_gzip(out, p, n, m)
                : le32(p) == LOCAL || le32(p) == END ? read_zip(out, p, n, m)
                                                     : read_tar(out, p, n, m);
    }
    if (!error)
    {
        error = validate(out);
    }
    if (error)
    {
        arc_free(out);
    }
    return error;
}

typedef struct buffer
{
    byte* data;
    size_t size, capacity;
    unsigned bits, used;
    int error;
} buffer;

static void append(buffer* b, const void* data, size_t n)
{
    if (b->error || !n)
    {
        return;
    }
    if (n > ARC_LIMIT - b->size)
    {
        b->error = EFBIG;
        return;
    }
    if (b->capacity < b->size + n)
    {
        size_t cap = b->capacity ? b->capacity : 4096;
        while (cap < b->size + n)
        {
            cap *= 2;
        }
        byte* next = realloc(b->data, cap);
        if (!next)
        {
            b->error = ENOMEM;
            return;
        }
        b->data = next;
        b->capacity = cap;
    }
    if (data)
    {
        memcpy(b->data + b->size, data, n);
    }
    else
    {
        memset(b->data + b->size, 0, n);
    }
    b->size += n;
}

static void put16(buffer* b, unsigned n)
{
    byte bytes[2] = {n, n >> 8};
    append(b, bytes, 2);
}

static void put32(buffer* b, unsigned n)
{
    put16(b, n);
    put16(b, n >> 16);
}

static void bits(buffer* b, unsigned value, unsigned count)
{
    b->bits |= value << b->used;
    b->used += count;
    while (b->used >= 8)
    {
        byte v = b->bits;
        append(b, &v, 1);
        b->bits >>= 8;
        b->used -= 8;
    }
}

static void code(buffer* b, unsigned value, unsigned count)
{
    unsigned reversed = 0;
    for (unsigned i = 0; i < count; i++)
    {
        reversed = reversed * 2 + (value & 1);
        value >>= 1;
    }
    bits(b, reversed, count);
}

static void literal(buffer* b, unsigned v)
{
    if (v < 144)
    {
        code(b, v + 48, 8);
    }
    else if (v < 256)
    {
        code(b, v + 256, 9);
    }
    else if (v < 280)
    {
        code(b, v - 256, 7);
    }
    else
    {
        code(b, v - 88, 8);
    }
}

/* Fixed trees. Keep one candidate per three-byte hash to bound match work. */
static void compress_block(buffer* b, const byte* p, size_t n, arc_monitor m)
{
    unsigned* last = calloc(32768, sizeof(*last));
    if (!last)
    {
        b->error = ENOMEM;
        return;
    }
    bits(b, 3, 3);
    size_t next = 0;
    for (size_t i = 0; i < n && !b->error;)
    {
        if (i >= next)
        {
            if (poll_work(m, i, n))
            {
                b->error = ECANCELED;
                break;
            }
            next = i + 16384;
        }
        unsigned len = 0, distance = 0;
        if (n - i >= 3)
        {
            unsigned hash = ((p[i] * 251u + p[i + 1]) * 251u + p[i + 2]) % 32768;
            if (last[hash])
            {
                size_t j = last[hash] - 1;
                distance = i - j;
                if (distance <= 32768)
                {
                    while (len < 258 && len < n - i && p[j + len] == p[i + len])
                    {
                        len++;
                    }
                }
            }
            last[hash] = i + 1;
        }
        if (len < 3)
        {
            literal(b, p[i++]);
            continue;
        }
        unsigned v = len - 3, extra = 0;
        while ((v >> extra) >= 8)
        {
            extra++;
        }
        literal(b, len == 258 ? 285 : 257 + 4 * extra + (v >> extra));
        if (len != 258)
        {
            bits(b, v & ((1u << extra) - 1), extra);
        }
        v = distance - 1;
        extra = 0;
        while ((v >> extra) >= 4)
        {
            extra++;
        }
        code(b, 2 * extra + (v >> extra), 5);
        bits(b, v & ((1u << extra) - 1), extra);
        i += len;
    }
    free(last);
    literal(b, 256);
    bits(b, 0, (8 - b->used) % 8);
}

static unsigned permissions(const arc_entry* e)
{
    return e->mode ? e->mode & 0777 : e->directory ? 0700 : 0600;
}

static void zip_header(
    buffer* b,
    const arc_entry* e,
    unsigned method,
    unsigned crc,
    unsigned packed,
    size_t off,
    int central
)
{
    put32(b, central ? CENTRAL : LOCAL);
    if (central)
    {
        put16(b, 3 << 8 | 20);
    }
    put16(b, 20);
    put16(b, 2048);
    put16(b, method);
    put16(b, 0);
    put16(b, 33);
    put32(b, crc);
    put32(b, packed);
    put32(b, e->size);
    put16(b, strlen(e->name) + e->directory);
    put16(b, 0);
    if (central)
    {
        put32(b, 0);
        put16(b, 0);
        unsigned type = e->directory ? 0040000 : e->link ? 0120000 : 0100000;
        put32(b, (type | permissions(e)) << 16 | (e->directory ? 16 : 0));
        put32(b, off);
    }
    append(b, e->name, strlen(e->name));
    if (e->directory)
    {
        append(b, "/", 1);
    }
}

static void write_zip(buffer* b, const archive* a, int deflate, arc_monitor m)
{
    buffer directory = {0};
    for (size_t i = 0; !b->error && i < a->count; i++)
    {
        if (poll_work(m, i, a->count))
        {
            b->error = ECANCELED;
            break;
        }
        const arc_entry* e = a->entries + i;
        unsigned crc = checksum(e->data, e->size), method = deflate && !e->directory ? 8 : 0;
        size_t off = b->size;
        zip_header(b, e, method, crc, e->size, off, 0);
        size_t start = b->size;
        if (method)
        {
            compress_block(b, e->data, e->size, m);
        }
        else
        {
            append(b, e->data, e->size);
        }
        if (b->error)
        {
            break;
        }
        unsigned length = b->size - start;
        for (int j = 0; j < 4; j++)
        {
            b->data[off + 18 + j] = length >> (8 * j);
        }
        zip_header(&directory, e, method, crc, length, off, 1);
        if (directory.error)
        {
            b->error = directory.error;
        }
    }
    size_t start = b->size;
    append(b, directory.data, directory.size);
    free(directory.data);
    put32(b, END);
    put32(b, 0);
    put16(b, a->count);
    put16(b, a->count);
    put32(b, directory.size);
    put32(b, start);
    put16(b, 0);
}

static void write_tar(buffer* b, const archive* a, arc_monitor m)
{
    for (size_t i = 0; !b->error && i < a->count; i++)
    {
        if (poll_work(m, i, a->count))
        {
            b->error = ECANCELED;
            break;
        }
        const arc_entry* e = a->entries + i;
        char h[512] = {0};
        const char* name = e->name;
        if (strlen(name) > 100)
        {
            const char* split = strchr(name + strlen(name) - 101, '/');
            if (!split || split - name > 155)
            {
                b->error = ENAMETOOLONG;
                break;
            }
            memcpy(h + 345, name, split - name);
            name = split + 1;
        }
        memcpy(h, name, strlen(name));
        snprintf(h + 100, 8, "%07o", permissions(e));
        memcpy(h + 108, "0000000\0000000000", 15);
        if (e->link && e->size > 100)
        {
            b->error = ENAMETOOLONG;
            break;
        }
        snprintf(h + 124, 12, "%011o", e->link ? 0 : (unsigned)e->size);
        memcpy(h + 136, "00000000000", 11);
        h[156] = e->directory ? '5' : e->link ? '2' : '0';
        if (e->link)
        {
            memcpy(h + 157, e->data, e->size);
        }
        memcpy(
            h + 257,
            "ustar\0"
            "00",
            8
        );
        snprintf(h + 148, 7, "%06o", tar_sum((byte*)h));
        h[155] = ' ';
        append(b, h, sizeof(h));
        if (e->link)
        {
            continue;
        }
        append(b, e->data, e->size);
        append(b, NULL, (512 - e->size % 512) % 512);
    }
    append(b, NULL, 1024);
}

int arc_write(const archive* a, enum arc_format format, byte** data, size_t* size, arc_monitor m)
{
    *data = NULL;
    *size = 0;
    int error = validate(a);
    if (error || poll_work(m, 0, a->count))
    {
        return error ? error : ECANCELED;
    }
    buffer b = {0};
    if (format == ARC_ZIP || format == ARC_STORE)
    {
        write_zip(&b, a, format == ARC_ZIP, m);
    }
    else if (format == ARC_TAR || format == ARC_GZIP)
    {
        write_tar(&b, a, m);
        if (format == ARC_GZIP && !b.error)
        {
            buffer gzip = {0};
            const byte header[10] = {31, 139, 8, 0, 0, 0, 0, 0, 0, 255};
            append(&gzip, header, 10);
            compress_block(&gzip, b.data, b.size, m);
            put32(&gzip, checksum(b.data, b.size));
            put32(&gzip, b.size);
            free(b.data);
            b = gzip;
        }
    }
    else
    {
        return EINVAL;
    }
    if (b.error)
    {
        free(b.data);
        return b.error;
    }
    *data = b.data;
    *size = b.size;
    return 0;
}
