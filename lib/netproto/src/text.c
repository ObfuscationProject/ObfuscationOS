/* Address and number text, host names, /etc/hosts and resolv.conf. */
#include <netproto/netproto.h>
#include <string.h>

void np_text_init(struct np_text* text, char* bytes, size_t capacity)
{
    text->bytes = bytes;
    text->capacity = capacity;
    text->size = 0;
    text->overflow = 0;
    if (capacity)
    {
        bytes[0] = 0;
    }
}

void np_text_mem(struct np_text* text, const char* value, size_t size)
{
    if (!text->capacity || size > text->capacity - 1 - text->size)
    {
        text->overflow = 1;
        return;
    }
    memcpy(text->bytes + text->size, value, size);
    text->size += size;
    text->bytes[text->size] = 0;
}

void np_text_str(struct np_text* text, const char* value)
{
    np_text_mem(text, value, strlen(value));
}

void np_text_char(struct np_text* text, char value)
{
    np_text_mem(text, &value, 1);
}

void np_text_u64(struct np_text* text, uint64_t value)
{
    char digits[20];
    size_t at = sizeof(digits);
    do
    {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    np_text_mem(text, digits + at, sizeof(digits) - at);
}

void np_text_i64(struct np_text* text, int64_t value)
{
    if (value < 0)
    {
        np_text_char(text, '-');
        np_text_u64(text, (uint64_t)0 - (uint64_t)value);
    }
    else
    {
        np_text_u64(text, (uint64_t)value);
    }
}

void np_text_hex(struct np_text* text, const uint8_t* bytes, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < size; ++i)
    {
        np_text_char(text, digits[bytes[i] >> 4]);
        np_text_char(text, digits[bytes[i] & 15]);
    }
}

void np_text_fixed(struct np_text* text, int64_t value, unsigned decimals)
{
    uint64_t scale = 1, magnitude = value < 0 ? (uint64_t)0 - (uint64_t)value : (uint64_t)value;
    for (unsigned i = 0; i < decimals; ++i)
    {
        scale *= 10;
    }
    np_text_char(text, value < 0 ? '-' : '+');
    np_text_u64(text, magnitude / scale);
    if (!decimals)
    {
        return;
    }
    np_text_char(text, '.');
    uint64_t fraction = magnitude % scale;
    for (unsigned i = 0; i < decimals; ++i)
    {
        scale /= 10;
        np_text_char(text, (char)('0' + fraction / scale % 10));
    }
}

void np_text_ipv4(struct np_text* text, const uint8_t address[4])
{
    for (unsigned i = 0; i < 4; ++i)
    {
        if (i)
        {
            np_text_char(text, '.');
        }
        np_text_u64(text, address[i]);
    }
}

void np_text_ipv6(struct np_text* text, const uint8_t address[16])
{
    /* RFC 5952: lower case, no leading zeros, the longest run of two or more
     * zero groups (the first on a tie) becomes "::". */
    static const char digits[] = "0123456789abcdef";
    unsigned groups[8], best = 8, best_length = 0;
    for (unsigned i = 0; i < 8; ++i)
    {
        groups[i] = (unsigned)address[2 * i] << 8 | address[2 * i + 1];
    }
    for (unsigned i = 0; i < 8;)
    {
        unsigned j = i;
        while (j < 8 && !groups[j])
        {
            ++j;
        }
        if (j - i > best_length && j - i >= 2)
        {
            best = i;
            best_length = j - i;
        }
        i = j == i ? i + 1 : j;
    }
    for (unsigned i = 0; i < 8; ++i)
    {
        if (i == best)
        {
            np_text_str(text, "::");
            i += best_length - 1;
            continue;
        }
        if (i && i != best + best_length)
        {
            np_text_char(text, ':');
        }
        int started = 0;
        for (int shift = 12; shift >= 0; shift -= 4)
        {
            unsigned digit = groups[i] >> shift & 15;
            if (digit || started || !shift)
            {
                np_text_char(text, digits[digit]);
                started = 1;
            }
        }
    }
}

void np_text_mac(struct np_text* text, const uint8_t mac[6])
{
    for (unsigned i = 0; i < 6; ++i)
    {
        if (i)
        {
            np_text_char(text, ':');
        }
        np_text_hex(text, mac + i, 1);
    }
}

static int digit_value(char c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F')
    {
        return c - 'A' + 10;
    }
    return -1;
}

int np_u64_parse(const char* bytes, size_t size, uint64_t limit, uint64_t* value)
{
    uint64_t result = 0;
    if (!size || size > 20)
    {
        return -1;
    }
    for (size_t i = 0; i < size; ++i)
    {
        if (bytes[i] < '0' || bytes[i] > '9')
        {
            return -1;
        }
        unsigned digit = (unsigned)(bytes[i] - '0');
        if (digit > limit || result > (limit - digit) / 10)
        {
            return -1;
        }
        result = result * 10 + digit;
    }
    *value = result;
    return 0;
}

int np_ipv4_parse(const char* bytes, size_t size, uint8_t address[4])
{
    uint8_t result[4];
    size_t at = 0;
    for (unsigned part = 0; part < 4; ++part)
    {
        size_t start = at;
        unsigned value = 0;
        while (at < size && bytes[at] >= '0' && bytes[at] <= '9')
        {
            value = value * 10 + (unsigned)(bytes[at] - '0');
            if (++at - start > 3 || value > 255)
            {
                return -1;
            }
        }
        if (at == start || (at - start > 1 && bytes[start] == '0'))
        {
            return -1;
        }
        result[part] = (uint8_t)value;
        if (part < 3)
        {
            if (at >= size || bytes[at] != '.')
            {
                return -1;
            }
            ++at;
        }
    }
    if (at != size)
    {
        return -1;
    }
    memcpy(address, result, 4);
    return 0;
}

int np_ipv6_parse(const char* bytes, size_t size, uint8_t address[16])
{
    uint8_t result[16];
    unsigned groups = 0;
    int gap = -1;
    size_t at = 0;
    if (size >= 2 && bytes[0] == ':' && bytes[1] == ':')
    {
        gap = 0;
        at = 2;
        if (at == size)
        {
            memset(address, 0, 16);
            return 0;
        }
    }
    else if (size && bytes[0] == ':')
    {
        return -1;
    }
    while (at < size)
    {
        size_t start = at;
        unsigned value = 0;
        while (at < size && digit_value(bytes[at]) >= 0 && at - start < 4)
        {
            value = value << 4 | (unsigned)digit_value(bytes[at]);
            ++at;
        }
        if (at < size && bytes[at] == '.')
        {
            /* Embedded IPv4 tail (::ffff:192.0.2.1): it fills two groups. */
            if (groups > 6)
            {
                return -1;
            }
            if (np_ipv4_parse(bytes + start, size - start, result + 2 * groups) < 0)
            {
                return -1;
            }
            groups += 2;
            at = size;
            break;
        }
        if (at == start || groups == 8)
        {
            return -1;
        }
        result[2 * groups] = (uint8_t)(value >> 8);
        result[2 * groups + 1] = (uint8_t)value;
        ++groups;
        if (at == size)
        {
            break;
        }
        if (bytes[at] != ':')
        {
            return -1;
        }
        ++at;
        if (at < size && bytes[at] == ':')
        {
            if (gap >= 0)
            {
                return -1;
            }
            gap = (int)groups;
            ++at;
            if (at == size)
            {
                break;
            }
        }
        else if (at == size)
        {
            return -1;
        }
    }
    if (gap < 0 ? groups != 8 : groups > 7)
    {
        return -1;
    }
    memset(address, 0, 16);
    if (gap < 0)
    {
        memcpy(address, result, 16);
    }
    else
    {
        unsigned tail = groups - (unsigned)gap;
        memcpy(address, result, 2 * (size_t)gap);
        memcpy(address + 16 - 2 * tail, result + 2 * gap, 2 * (size_t)tail);
    }
    return 0;
}

int np_ipv4_prefix_parse(const char* bytes, size_t size, uint8_t address[4], unsigned* prefix)
{
    const char* slash = memchr(bytes, '/', size);
    uint64_t value;
    if (!slash)
    {
        return -1;
    }
    size_t head = (size_t)(slash - bytes);
    if (np_ipv4_parse(bytes, head, address) < 0 || np_u64_parse(slash + 1, size - head - 1, 32, &value) < 0)
    {
        return -1;
    }
    *prefix = (unsigned)value;
    return 0;
}

int np_mac_parse(const char* bytes, size_t size, uint8_t mac[6])
{
    if (size != 17)
    {
        return -1;
    }
    for (unsigned i = 0; i < 6; ++i)
    {
        int high = digit_value(bytes[3 * i]), low = digit_value(bytes[3 * i + 1]);
        if (high < 0 || low < 0 || (i < 5 && bytes[3 * i + 2] != ':'))
        {
            return -1;
        }
        mac[i] = (uint8_t)(high << 4 | low);
    }
    return 0;
}

int np_hex_parse(const char* bytes, size_t size, uint8_t* out, size_t out_size)
{
    if (size != 2 * out_size)
    {
        return -1;
    }
    for (size_t i = 0; i < out_size; ++i)
    {
        int high = digit_value(bytes[2 * i]), low = digit_value(bytes[2 * i + 1]);
        if (high < 0 || low < 0)
        {
            return -1;
        }
        out[i] = (uint8_t)(high << 4 | low);
    }
    return 0;
}

uint32_t np_ipv4_mask(unsigned prefix)
{
    return prefix == 0 ? 0 : prefix >= 32 ? 0xffffffffu : ~((1u << (32 - prefix)) - 1);
}

int np_ipv4_mask_prefix(const uint8_t mask[4])
{
    uint32_t value = (uint32_t)mask[0] << 24 | (uint32_t)mask[1] << 16 | (uint32_t)mask[2] << 8 | mask[3];
    unsigned prefix = 0;
    while (prefix < 32 && value & (0x80000000u >> prefix))
    {
        ++prefix;
    }
    return np_ipv4_mask(prefix) == value ? (int)prefix : -1;
}

static int alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

int np_name_normalize(const char* bytes, size_t size, char name[NP_NAME_MAX + 1])
{
    if (size && bytes[size - 1] == '.')
    {
        --size;
    }
    if (!size || size > NP_NAME_MAX)
    {
        return -1;
    }
    size_t label = 0;
    for (size_t i = 0; i < size; ++i)
    {
        char c = bytes[i];
        if (c >= 'A' && c <= 'Z')
        {
            c = (char)(c - 'A' + 'a');
        }
        if (c == '.')
        {
            if (!label || name[i - 1] == '-')
            {
                return -1;
            }
            label = 0;
        }
        else
        {
            if (!alnum(c) && c != '-')
            {
                return -1;
            }
            if (!label && c == '-')
            {
                return -1;
            }
            if (++label > 63)
            {
                return -1;
            }
        }
        name[i] = c;
    }
    if (name[size - 1] == '-')
    {
        return -1;
    }
    name[size] = 0;
    return (int)size;
}

static int space(char c)
{
    return c == ' ' || c == '\t';
}

/* Splits the next whitespace-separated field of one line. */
static int field(const char* line, size_t size, size_t* at, const char** start, size_t* length)
{
    while (*at < size && space(line[*at]))
    {
        ++*at;
    }
    if (*at >= size)
    {
        return 0;
    }
    *start = line + *at;
    while (*at < size && !space(line[*at]))
    {
        ++*at;
    }
    *length = (size_t)(line + *at - *start);
    return 1;
}

static int address_parse(const char* bytes, size_t size, struct np_address* address)
{
    memset(address, 0, sizeof(*address));
    if (np_ipv4_parse(bytes, size, address->bytes) == 0)
    {
        address->family = 4;
        return 0;
    }
    /* A zone suffix (fe80::1%eth0) is not supported: the line is skipped. */
    if (np_ipv6_parse(bytes, size, address->bytes) == 0)
    {
        address->family = 6;
        return 0;
    }
    return -1;
}

size_t np_hosts_lookup(
    const char* text,
    size_t size,
    const char* name,
    unsigned family,
    struct np_address* out,
    size_t capacity
)
{
    size_t found = 0, at = 0;
    char wanted[NP_NAME_MAX + 1], candidate[NP_NAME_MAX + 1];
    if (np_name_normalize(name, strlen(name), wanted) < 0)
    {
        return 0;
    }
    while (at < size && found < capacity)
    {
        size_t end = at;
        while (end < size && text[end] != '\n')
        {
            ++end;
        }
        size_t line_size = end - at;
        const char* line = text + at;
        const char* hash = memchr(line, '#', line_size);
        if (hash)
        {
            line_size = (size_t)(hash - line);
        }
        size_t cursor = 0, length;
        const char* start;
        struct np_address address;
        if (field(line, line_size, &cursor, &start, &length) && address_parse(start, length, &address) == 0
            && (!family || family == address.family))
        {
            while (field(line, line_size, &cursor, &start, &length))
            {
                if (np_name_normalize(start, length, candidate) >= 0 && !strcmp(candidate, wanted))
                {
                    out[found++] = address;
                    break;
                }
            }
        }
        at = end + 1;
    }
    return found;
}

static int keyword(const char* start, size_t length, const char* word)
{
    return length == strlen(word) && !memcmp(start, word, length);
}

void np_resolv_parse(const char* text, size_t size, struct np_resolv_conf* conf)
{
    size_t at = 0;
    memset(conf, 0, sizeof(*conf));
    conf->timeout_s = 2;
    conf->attempts = 2;
    while (at < size)
    {
        size_t end = at;
        while (end < size && text[end] != '\n')
        {
            ++end;
        }
        const char* line = text + at;
        size_t line_size = end - at, cursor = 0, length;
        const char* start;
        at = end + 1;
        if (line_size && (line[0] == '#' || line[0] == ';'))
        {
            continue;
        }
        if (!field(line, line_size, &cursor, &start, &length))
        {
            continue;
        }
        if (keyword(start, length, "nameserver"))
        {
            struct np_address address;
            if (conf->count < NP_NAMESERVERS_MAX && field(line, line_size, &cursor, &start, &length)
                && address_parse(start, length, &address) == 0)
            {
                conf->nameservers[conf->count++] = address;
            }
        }
        else if (keyword(start, length, "options"))
        {
            while (field(line, line_size, &cursor, &start, &length))
            {
                uint64_t value;
                if (length > 8 && !memcmp(start, "timeout:", 8) && np_u64_parse(start + 8, length - 8, 30, &value) == 0
                    && value)
                {
                    conf->timeout_s = (unsigned)value;
                }
                else if (
                    length > 9 && !memcmp(start, "attempts:", 9) && np_u64_parse(start + 9, length - 9, 5, &value) == 0
                    && value
                )
                {
                    conf->attempts = (unsigned)value;
                }
            }
        }
    }
}
