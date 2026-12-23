/* SNTPv4 client messages (RFC 4330). */
#include <netproto/netproto.h>
#include <string.h>

static uint64_t be64(const uint8_t* p)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i)
    {
        v = v << 8 | p[i];
    }
    return v;
}

static void put64(uint8_t* p, uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        p[i] = (uint8_t)(v >> (56 - 8 * i));
    }
}

uint64_t np_ntp_from_unix(int64_t seconds, uint32_t nanoseconds)
{
    /* Seconds since 1900 modulo 2^32 (the era is implicit); the fraction is
     * nanoseconds * 2^32 / 10^9, rounded down. */
    uint32_t whole = (uint32_t)((uint64_t)seconds + NP_NTP_UNIX_OFFSET);
    uint32_t fraction = (uint32_t)(((uint64_t)nanoseconds << 32) / 1000000000u);
    return (uint64_t)whole << 32 | fraction;
}

void np_ntp_to_unix(uint64_t timestamp, int64_t* seconds, uint32_t* nanoseconds)
{
    uint32_t whole = (uint32_t)(timestamp >> 32);
    /* Era 0 (1900-2036) when the top bit is set, else era 1 (2036-2104). */
    int64_t since_1900 = (whole & 0x80000000u) ? (int64_t)whole : (int64_t)whole + ((int64_t)1 << 32);
    *seconds = since_1900 - (int64_t)NP_NTP_UNIX_OFFSET;
    *nanoseconds = (uint32_t)(((timestamp & 0xffffffffu) * 1000000000u) >> 32);
}

void np_ntp_request_build(uint8_t out[NP_NTP_PACKET], uint64_t transmit)
{
    memset(out, 0, NP_NTP_PACKET);
    out[0] = 0 << 6 | 4 << 3 | 3; /* LI 0, VN 4, mode 3 (client) */
    put64(out + 40, transmit);
}

void np_ntp_response_parse(const uint8_t* bytes, size_t size, uint64_t sent_transmit, struct np_ntp_reply* reply)
{
    memset(reply, 0, sizeof(*reply));
    if (size < NP_NTP_PACKET)
    {
        reply->status = NP_NTP_MALFORMED;
        return;
    }
    reply->leap = bytes[0] >> 6;
    reply->version = bytes[0] >> 3 & 7;
    reply->mode = bytes[0] & 7;
    reply->stratum = bytes[1];
    reply->poll = (int8_t)bytes[2];
    reply->precision = (int8_t)bytes[3];
    reply->reference = be64(bytes + 16);
    reply->originate = be64(bytes + 24);
    reply->receive = be64(bytes + 32);
    reply->transmit = be64(bytes + 40);
    /* The originate timestamp must echo our transmit timestamp exactly
     * (RFC 4330 section 5): anything else is a stale or forged reply. */
    if (reply->mode != 4 || reply->originate != sent_transmit)
    {
        reply->status = NP_NTP_MISMATCH;
        return;
    }
    if (reply->version < 1 || reply->version > 4)
    {
        reply->status = NP_NTP_MALFORMED;
        return;
    }
    if (reply->stratum == 0)
    {
        /* Kiss-o'-Death: the reference identifier carries a 4-character code. */
        for (unsigned i = 0; i < 4; ++i)
        {
            uint8_t c = bytes[12 + i];
            reply->kiss[i] = c >= 0x20 && c < 0x7f ? (char)c : '?';
        }
        reply->status = NP_NTP_KISS;
        return;
    }
    if (reply->stratum >= 16 || reply->leap == 3 || !reply->transmit)
    {
        reply->status = NP_NTP_UNSYNCHRONIZED;
        return;
    }
    if (reply->stratum == 1)
    {
        for (unsigned i = 0; i < 4; ++i)
        {
            uint8_t c = bytes[12 + i];
            reply->kiss[i] = c >= 0x20 && c < 0x7f ? (char)c : 0;
        }
    }
    reply->status = NP_NTP_OK;
}

/* 32.32 fixed point difference to signed nanoseconds. */
static int64_t span_ns(int64_t fixed)
{
    int64_t seconds = fixed >> 32; /* floor */
    uint64_t fraction = (uint64_t)fixed & 0xffffffffu;
    return seconds * 1000000000 + (int64_t)((fraction * 1000000000u) >> 32);
}

void np_ntp_offset(uint64_t t1, uint64_t t2, uint64_t t3, uint64_t t4, int64_t* offset_ns, int64_t* delay_ns)
{
    /* Each difference is far below 2^63 in magnitude, so the modular
     * subtraction reinterpreted as signed is exact. */
    int64_t a = (int64_t)(t2 - t1), b = (int64_t)(t3 - t4);
    int64_t round = (int64_t)(t4 - t1), server = (int64_t)(t3 - t2);
    /* offset = ((T2 - T1) + (T3 - T4)) / 2 without overflowing the sum. */
    *offset_ns = span_ns(a / 2 + b / 2 + ((a % 2 + b % 2) / 2));
    *delay_ns = span_ns(round - server);
}
