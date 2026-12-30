/* DNS stub resolver messages (RFC 1035 sections 4.1-4.2, RFC 3596). */
#include <netproto/netproto.h>
#include <string.h>

static uint16_t be16(const uint8_t* p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

int np_dns_name_encode(const char* name, uint8_t* out, size_t capacity)
{
    char normal[NP_NAME_MAX + 1];
    int length = np_name_normalize(name, strlen(name), normal);
    if (length < 0 || (size_t)length + 2 > capacity)
    {
        return -1;
    }
    size_t at = 0, label = 0;
    for (int i = 0; i <= length; ++i)
    {
        if (i == length || normal[i] == '.')
        {
            out[at] = (uint8_t)(i - (int)label);
            memcpy(out + at + 1, normal + label, (size_t)i - label);
            at += 1 + (size_t)i - label;
            label = (size_t)i + 1;
        }
    }
    out[at++] = 0;
    return (int)at;
}

int np_dns_query_build(uint16_t id, const char* name, uint16_t type, uint8_t* out, size_t capacity)
{
    if (capacity < 12 + 4)
    {
        return -1;
    }
    memset(out, 0, 12);
    put16(out, id);
    out[2] = 0x01; /* RD */
    put16(out + 4, 1);
    int encoded = np_dns_name_encode(name, out + 12, capacity - 12 - 4);
    if (encoded < 0)
    {
        return -1;
    }
    size_t at = 12 + (size_t)encoded;
    put16(out + at, type);
    put16(out + at + 2, NP_DNS_CLASS_IN);
    return (int)(at + 4);
}

/* Reads the (possibly compressed) name at `*at` into dotted lower-case text.
 * Pointers must point strictly backwards, which bounds the walk; the total
 * expanded length is limited to 255 wire bytes. A dot or a control byte inside
 * a label becomes '?', which no host name contains: the text neither gains a
 * label boundary nor ends early, so it cannot equal another name. */
static int read_name(const uint8_t* message, size_t size, size_t* at, char out[NP_NAME_MAX + 2])
{
    size_t cursor = *at, written = 0, wire = 0, limit = *at;
    int jumped = 0;
    for (;;)
    {
        if (cursor >= size)
        {
            return -1;
        }
        uint8_t length = message[cursor];
        if ((length & 0xc0) == 0xc0)
        {
            if (cursor + 1 >= size)
            {
                return -1;
            }
            size_t target = (size_t)(length & 0x3f) << 8 | message[cursor + 1];
            if (target >= limit)
            {
                return -1;
            }
            if (!jumped)
            {
                *at = cursor + 2;
            }
            jumped = 1;
            limit = target;
            cursor = target;
            continue;
        }
        if (length & 0xc0)
        {
            return -1;
        }
        if (!length)
        {
            if (!jumped)
            {
                *at = cursor + 1;
            }
            break;
        }
        if (cursor + 1 + length > size || (wire += 1u + length) > 254)
        {
            return -1;
        }
        if (written)
        {
            out[written++] = '.';
        }
        for (unsigned i = 0; i < length; ++i)
        {
            char c = (char)message[cursor + 1 + i];
            if (c >= 'A' && c <= 'Z')
            {
                c = (char)(c - 'A' + 'a');
            }
            else if (c == '.' || (unsigned char)c < 32 || c == 127)
            {
                c = '?';
            }
            out[written++] = c;
        }
        cursor += 1u + length;
    }
    out[written] = 0;
    return 0;
}

static void finish(struct np_dns_answer* answer, enum np_dns_status status)
{
    answer->status = status;
    if (status != NP_DNS_OK)
    {
        answer->count = 0;
    }
}

void np_dns_response_parse(
    const uint8_t* message,
    size_t size,
    uint16_t id,
    const char* name,
    uint16_t type,
    struct np_dns_answer* answer
)
{
    char wanted[NP_NAME_MAX + 1], owner[NP_NAME_MAX + 2], target[NP_NAME_MAX + 2];
    memset(answer, 0, sizeof(*answer));
    answer->ttl = 0xffffffffu;
    if (np_name_normalize(name, strlen(name), wanted) < 0)
    {
        finish(answer, NP_DNS_MALFORMED);
        return;
    }
    memcpy(answer->canonical, wanted, sizeof(wanted));
    /* Anything that is not a reply to this exact query is not ours. */
    if (size < 12 || be16(message) != id || !(message[2] & 0x80) || (message[2] & 0x78) || be16(message + 4) != 1)
    {
        finish(answer, NP_DNS_MISMATCH);
        return;
    }
    size_t at = 12;
    if (read_name(message, size, &at, owner) < 0 || at + 4 > size)
    {
        finish(answer, NP_DNS_MISMATCH);
        return;
    }
    if (strcmp(owner, wanted) || be16(message + at) != type || be16(message + at + 2) != NP_DNS_CLASS_IN)
    {
        finish(answer, NP_DNS_MISMATCH);
        return;
    }
    at += 4;
    answer->rcode = message[3] & 0x0f;
    if (message[2] & 0x02)
    {
        finish(answer, NP_DNS_TRUNCATED);
        return;
    }
    if (answer->rcode == 3)
    {
        finish(answer, NP_DNS_NXDOMAIN);
        return;
    }
    if (answer->rcode)
    {
        finish(answer, NP_DNS_SERVFAIL);
        return;
    }
    unsigned records = be16(message + 6);
    size_t first = at;
    /* Follow the chain: each pass looks for the current owner's CNAME. */
    char current[NP_NAME_MAX + 2];
    memcpy(current, wanted, sizeof(wanted));
    for (unsigned link = 0; link <= 8; ++link)
    {
        int alias = 0;
        uint32_t alias_ttl = 0;
        at = first;
        for (unsigned r = 0; r < records; ++r)
        {
            if (read_name(message, size, &at, owner) < 0 || at + 10 > size)
            {
                finish(answer, NP_DNS_MALFORMED);
                return;
            }
            uint16_t rtype = be16(message + at), rclass = be16(message + at + 2);
            uint32_t ttl = be32(message + at + 4);
            uint16_t length = be16(message + at + 8);
            size_t data = at + 10;
            if (data + length > size)
            {
                finish(answer, NP_DNS_MALFORMED);
                return;
            }
            at = data + length;
            if (rclass != NP_DNS_CLASS_IN || strcmp(owner, current))
            {
                continue;
            }
            if (rtype == NP_DNS_CNAME && !alias)
            {
                size_t cursor = data;
                if (read_name(message, data + length, &cursor, target) < 0 || cursor != data + length)
                {
                    finish(answer, NP_DNS_MALFORMED);
                    return;
                }
                alias = 1;
                alias_ttl = ttl;
            }
            else if (rtype == type && (type == NP_DNS_A || type == NP_DNS_AAAA))
            {
                size_t expected = type == NP_DNS_A ? 4 : 16;
                if (length != expected)
                {
                    finish(answer, NP_DNS_MALFORMED);
                    return;
                }
                if (answer->count < NP_ADDRESSES_MAX)
                {
                    struct np_address* out = &answer->addresses[answer->count++];
                    memset(out, 0, sizeof(*out));
                    out->family = type == NP_DNS_A ? 4 : 6;
                    memcpy(out->bytes, message + data, expected);
                    if (ttl < answer->ttl)
                    {
                        answer->ttl = ttl;
                    }
                }
            }
        }
        if (answer->count || !alias)
        {
            break;
        }
        /* A chain longer than eight links (or a loop) is refused. */
        if (link == 8)
        {
            finish(answer, NP_DNS_MALFORMED);
            return;
        }
        if (alias_ttl < answer->ttl)
        {
            answer->ttl = alias_ttl;
        }
        memcpy(current, target, sizeof(target));
    }
    memcpy(answer->canonical, current, NP_NAME_MAX + 1);
    answer->canonical[NP_NAME_MAX] = 0;
    if (!answer->count)
    {
        answer->ttl = 0;
    }
    finish(answer, answer->count ? NP_DNS_OK : NP_DNS_NODATA);
}
