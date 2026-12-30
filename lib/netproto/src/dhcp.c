/* DHCPv4 client messages and state machine (RFC 2131, options RFC 2132). */
#include <netproto/netproto.h>
#include <string.h>

enum
{
    OPT_PAD = 0,
    OPT_MASK = 1,
    OPT_ROUTER = 3,
    OPT_DNS = 6,
    OPT_DOMAIN = 15,
    OPT_NTP = 42,
    OPT_REQUESTED = 50,
    OPT_LEASE = 51,
    OPT_OVERLOAD = 52,
    OPT_TYPE = 53,
    OPT_SERVER = 54,
    OPT_PARAMETERS = 55,
    OPT_MAX_SIZE = 57,
    OPT_T1 = 58,
    OPT_T2 = 59,
    OPT_CLIENT_ID = 61,
    OPT_CLASSLESS = 121,
    OPT_END = 255,
};

static const uint8_t magic[4] = {99, 130, 83, 99};
static const uint8_t default_parameters[] =
    {OPT_MASK, OPT_CLASSLESS, OPT_ROUTER, OPT_DNS, OPT_DOMAIN, OPT_NTP, OPT_LEASE, OPT_T1, OPT_T2};
static const uint8_t broadcast4[4] = {255, 255, 255, 255};

static uint32_t be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

struct writer
{
    uint8_t* out;
    size_t capacity, at;
    int failed;
};

static void option(struct writer* w, uint8_t code, const void* value, size_t size)
{
    if (size > 255 || w->at + 2 + size > w->capacity)
    {
        w->failed = 1;
        return;
    }
    w->out[w->at] = code;
    w->out[w->at + 1] = (uint8_t)size;
    memcpy(w->out + w->at + 2, value, size);
    w->at += 2 + size;
}

static void option32(struct writer* w, uint8_t code, uint32_t value)
{
    uint8_t bytes[4];
    put32(bytes, value);
    option(w, code, bytes, 4);
}

static int header(const struct np_dhcp_message* m, uint8_t op, uint8_t* out, size_t capacity, struct writer* w)
{
    if (capacity < NP_DHCP_MESSAGE_MIN)
    {
        return -1;
    }
    memset(out, 0, capacity < NP_DHCP_MESSAGE_MAX ? capacity : NP_DHCP_MESSAGE_MAX);
    out[0] = op;
    out[1] = 1;
    out[2] = 6;
    put32(out + 4, m->xid);
    put16(out + 8, m->secs);
    put16(out + 10, m->flags);
    memcpy(out + 12, m->ciaddr, 4);
    memcpy(out + 16, m->yiaddr, 4);
    memcpy(out + 20, m->siaddr, 4);
    memcpy(out + 24, m->giaddr, 4);
    memcpy(out + 28, m->chaddr, 6);
    memcpy(out + 236, magic, 4);
    w->out = out;
    w->capacity = capacity < NP_DHCP_MESSAGE_MAX ? capacity : NP_DHCP_MESSAGE_MAX;
    w->at = 240;
    w->failed = 0;
    option(w, OPT_TYPE, &m->type, 1);
    return 0;
}

static int finish(struct writer* w)
{
    if (w->at + 1 > w->capacity)
    {
        w->failed = 1;
    }
    if (w->failed)
    {
        return -1;
    }
    w->out[w->at++] = OPT_END;
    if (w->at < NP_DHCP_MESSAGE_MIN)
    {
        w->at = NP_DHCP_MESSAGE_MIN; /* BOOTP minimum; padding is zero */
    }
    return (int)w->at;
}

int np_dhcp_build(const struct np_dhcp_message* m, uint8_t* out, size_t capacity)
{
    struct writer w;
    if (m->type < NP_DHCP_DISCOVER || m->type > NP_DHCP_INFORM || m->type == NP_DHCP_OFFER || m->type == NP_DHCP_ACK
        || m->type == NP_DHCP_NAK)
    {
        return -1;
    }
    if (header(m, 1, out, capacity, &w) < 0)
    {
        return -1;
    }
    uint8_t client[7] = {1};
    memcpy(client + 1, m->chaddr, 6);
    option(&w, OPT_CLIENT_ID, client, sizeof(client));
    if (m->has_requested)
    {
        option(&w, OPT_REQUESTED, m->requested, 4);
    }
    if (m->has_server_id)
    {
        option(&w, OPT_SERVER, m->server_id, 4);
    }
    if (m->type == NP_DHCP_DISCOVER || m->type == NP_DHCP_REQUEST || m->type == NP_DHCP_INFORM)
    {
        uint8_t size[2];
        put16(size, NP_DHCP_MESSAGE_MAX);
        option(&w, OPT_MAX_SIZE, size, 2);
        if (m->parameter_count)
        {
            option(&w, OPT_PARAMETERS, m->parameters, m->parameter_count);
        }
        else
        {
            option(&w, OPT_PARAMETERS, default_parameters, sizeof(default_parameters));
        }
    }
    return finish(&w);
}

int np_dhcp_build_reply(const struct np_dhcp_message* m, uint8_t* out, size_t capacity)
{
    struct writer w;
    if (m->type != NP_DHCP_OFFER && m->type != NP_DHCP_ACK && m->type != NP_DHCP_NAK)
    {
        return -1;
    }
    if (header(m, 2, out, capacity, &w) < 0)
    {
        return -1;
    }
    if (m->has_server_id)
    {
        option(&w, OPT_SERVER, m->server_id, 4);
    }
    if (m->type != NP_DHCP_NAK)
    {
        if (m->has_lease)
        {
            option32(&w, OPT_LEASE, m->lease_s);
        }
        if (m->has_t1)
        {
            option32(&w, OPT_T1, m->t1_s);
        }
        if (m->has_t2)
        {
            option32(&w, OPT_T2, m->t2_s);
        }
        if (m->has_mask)
        {
            option(&w, OPT_MASK, m->mask, 4);
        }
        if (m->route_count)
        {
            uint8_t routes[NP_DHCP_ROUTES_MAX * 9];
            size_t used = 0;
            if (m->route_count > NP_DHCP_ROUTES_MAX)
            {
                return -1;
            }
            for (size_t i = 0; i < m->route_count; ++i)
            {
                const struct np_dhcp_route* route = &m->routes[i];
                if (route->prefix > 32)
                {
                    return -1;
                }
                routes[used++] = route->prefix;
                size_t n = (route->prefix + 7u) / 8;
                memcpy(routes + used, route->destination, n);
                used += n;
                memcpy(routes + used, route->gateway, 4);
                used += 4;
            }
            option(&w, OPT_CLASSLESS, routes, used);
        }
        if (m->router_count)
        {
            option(&w, OPT_ROUTER, m->routers, 4 * m->router_count);
        }
        if (m->dns_count)
        {
            option(&w, OPT_DNS, m->dns, 4 * m->dns_count);
        }
        if (m->domain[0])
        {
            option(&w, OPT_DOMAIN, m->domain, strlen(m->domain));
        }
        if (m->ntp_count)
        {
            option(&w, OPT_NTP, m->ntp, 4 * m->ntp_count);
        }
    }
    return finish(&w);
}

static void list_append(uint8_t (*list)[4], size_t* count, const uint8_t* value, size_t size)
{
    for (size_t i = 0; i + 4 <= size && *count < NP_DHCP_LIST_MAX; i += 4)
    {
        memcpy(list[(*count)++], value + i, 4);
    }
}

/* A route may straddle option and overload boundaries (RFC 3396). */
struct classless
{
    uint8_t bytes[NP_DHCP_ROUTES_MAX * 9];
    size_t size;
};

static int decode_routes(const struct classless* data, struct np_dhcp_message* m)
{
    size_t at = 0;
    while (at < data->size)
    {
        unsigned bits = data->bytes[at++];
        size_t n = (bits + 7) / 8;
        if (bits > 32 || n + 4 > data->size - at || m->route_count == NP_DHCP_ROUTES_MAX)
        {
            return -1;
        }
        struct np_dhcp_route* route = &m->routes[m->route_count++];
        route->prefix = (uint8_t)bits;
        memcpy(route->destination, data->bytes + at, n);
        put32(route->destination, be32(route->destination) & np_ipv4_mask(bits));
        at += n;
        memcpy(route->gateway, data->bytes + at, 4);
        if (route->gateway[0] >= 224 || route->gateway[0] == 127)
        {
            return -1;
        }
        at += 4;
    }
    return 0;
}

/* Parses one options area; returns -1 on a malformed area. `overload`
 * receives option 52 when it appears in the main area. */
static int options(
    const uint8_t* p,
    size_t size,
    struct np_dhcp_message* m,
    uint8_t* overload,
    int* ended,
    struct classless* routes
)
{
    size_t at = 0;
    while (at < size)
    {
        uint8_t code = p[at];
        if (code == OPT_PAD)
        {
            ++at;
            continue;
        }
        if (code == OPT_END)
        {
            *ended = 1;
            return 0;
        }
        if (at + 2 > size || at + 2 + p[at + 1] > size)
        {
            return -1;
        }
        const uint8_t* value = p + at + 2;
        size_t length = p[at + 1];
        at += 2 + length;
        if ((code == OPT_ROUTER || code == OPT_DNS || code == OPT_NTP) && (!length || length % 4))
        {
            return -1;
        }
        switch (code)
        {
            case OPT_TYPE:
                if (length != 1 || m->type)
                {
                    return -1;
                }
                m->type = value[0];
                break;
            case OPT_SERVER:
                if (length != 4 || m->has_server_id)
                {
                    return -1;
                }
                memcpy(m->server_id, value, 4);
                m->has_server_id = 1;
                break;
            case OPT_REQUESTED:
                if (length == 4)
                {
                    memcpy(m->requested, value, 4);
                    m->has_requested = 1;
                }
                break;
            case OPT_MASK:
                if (length != 4 || m->has_mask)
                {
                    return -1;
                }
                memcpy(m->mask, value, 4);
                m->has_mask = 1;
                break;
            case OPT_LEASE:
                if (length != 4 || m->has_lease)
                {
                    return -1;
                }
                m->lease_s = be32(value);
                m->has_lease = 1;
                break;
            case OPT_T1:
                if (length != 4 || m->has_t1)
                {
                    return -1;
                }
                m->t1_s = be32(value);
                m->has_t1 = 1;
                break;
            case OPT_T2:
                if (length != 4 || m->has_t2)
                {
                    return -1;
                }
                m->t2_s = be32(value);
                m->has_t2 = 1;
                break;
            case OPT_CLASSLESS:
                if (!length || length > sizeof(routes->bytes) - routes->size)
                {
                    return -1;
                }
                memcpy(routes->bytes + routes->size, value, length);
                routes->size += length;
                break;
            case OPT_ROUTER:
                list_append(m->routers, &m->router_count, value, length);
                break;
            case OPT_DNS:
                list_append(m->dns, &m->dns_count, value, length);
                break;
            case OPT_NTP:
                list_append(m->ntp, &m->ntp_count, value, length);
                break;
            case OPT_DOMAIN:
            {
                /* RFC 3396: a repeated option continues the previous value. */
                size_t used = strlen(m->domain);
                for (size_t i = 0; i < length && used < NP_DHCP_DOMAIN_MAX; ++i)
                {
                    if (value[i] && (value[i] < 32 || value[i] >= 127))
                    {
                        return -1;
                    }
                    if (value[i])
                    {
                        m->domain[used++] = (char)value[i];
                    }
                }
                m->domain[used] = 0;
                break;
            }
            case OPT_PARAMETERS:
                for (size_t i = 0; i < length && m->parameter_count < sizeof(m->parameters); ++i)
                {
                    m->parameters[m->parameter_count++] = value[i];
                }
                break;
            case OPT_OVERLOAD:
                if (overload && length == 1)
                {
                    *overload = value[0];
                }
                break;
            default:
                break;
        }
    }
    return 0;
}

int np_dhcp_parse(const uint8_t* bytes, size_t size, struct np_dhcp_message* m)
{
    memset(m, 0, sizeof(*m));
    if (size < 240 || (bytes[0] != 1 && bytes[0] != 2) || bytes[1] != 1 || bytes[2] != 6
        || memcmp(bytes + 236, magic, 4))
    {
        return -1;
    }
    m->op = bytes[0];
    m->xid = be32(bytes + 4);
    m->secs = (uint16_t)(bytes[8] << 8 | bytes[9]);
    m->flags = (uint16_t)(bytes[10] << 8 | bytes[11]);
    memcpy(m->ciaddr, bytes + 12, 4);
    memcpy(m->yiaddr, bytes + 16, 4);
    memcpy(m->siaddr, bytes + 20, 4);
    memcpy(m->giaddr, bytes + 24, 4);
    memcpy(m->chaddr, bytes + 28, 6);
    struct classless routes = {0};
    uint8_t overload = 0;
    int ended = 0;
    if (options(bytes + 240, size - 240, m, &overload, &ended, &routes) < 0 || !ended)
    {
        return -1;
    }
    /* Option overload: `file` first, then `sname` (RFC 2131 section 4.1). */
    if (overload & 1)
    {
        ended = 0;
        if (options(bytes + 108, 128, m, NULL, &ended, &routes) < 0 || !ended)
        {
            return -1;
        }
    }
    if (overload & 2)
    {
        ended = 0;
        if (options(bytes + 44, 64, m, NULL, &ended, &routes) < 0 || !ended)
        {
            return -1;
        }
    }
    if (overload > 3 || decode_routes(&routes, m))
    {
        return -1;
    }
    return 0;
}

/* ---- Client state machine ------------------------------------------------- */

static uint32_t next_random(struct np_dhcp_client* c)
{
    /* xorshift32: jitter and transaction identifiers, not security. */
    uint32_t x = c->random ? c->random : 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    c->random = x;
    return x;
}

static uint64_t backoff(struct np_dhcp_client* c, unsigned attempt)
{
    uint64_t delay = c->base_ms;
    for (unsigned i = 0; i < attempt && delay < 64000; ++i)
    {
        delay *= 2;
    }
    if (delay > 64000)
    {
        delay = 64000;
    }
    /* Randomized by -1..+1 s (a quarter of the base when the base is shorter). */
    uint64_t spread = c->base_ms >= 4000 ? 1000 : c->base_ms / 4;
    if (!spread)
    {
        return delay;
    }
    uint64_t r = next_random(c) % (2 * spread + 1);
    return delay + r - spread;
}

void np_dhcp_client_init(struct np_dhcp_client* c, const uint8_t mac[6], uint32_t seed, uint64_t now_ms)
{
    memset(c, 0, sizeof(*c));
    memcpy(c->mac, mac, 6);
    c->random = seed ^ ((uint32_t)mac[2] << 24 | (uint32_t)mac[3] << 16 | (uint32_t)mac[4] << 8 | mac[5]);
    c->base_ms = 4000;
    c->state = NP_DHCP_INIT;
    c->next_ms = now_ms;
    c->started_ms = now_ms;
}

const char* np_dhcp_state_name(enum np_dhcp_state state)
{
    static const char* const names[] =
        {"init", "selecting", "requesting", "bound", "renewing", "rebinding", "rebooting", "failed"};
    return (unsigned)state <= NP_DHCP_FAILED ? names[state] : "unknown";
}

static enum np_dhcp_event emit(struct np_dhcp_client* c, uint64_t now, uint8_t type, struct np_dhcp_output* out)
{
    struct np_dhcp_message m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.xid = c->xid;
    uint64_t elapsed = (now - c->started_ms) / 1000;
    m.secs = elapsed > 0xffff ? 0xffff : (uint16_t)elapsed;
    memcpy(m.chaddr, c->mac, 6);
    switch (c->state)
    {
        case NP_DHCP_SELECTING:
            m.flags = 0x8000; /* replies must be broadcast: no address yet */
            memcpy(out->destination, broadcast4, 4);
            break;
        case NP_DHCP_REQUESTING:
            m.flags = 0x8000;
            m.has_requested = m.has_server_id = 1;
            memcpy(m.requested, c->offer.address, 4);
            memcpy(m.server_id, c->offer.server, 4);
            memcpy(out->destination, broadcast4, 4);
            break;
        case NP_DHCP_REBOOTING:
            m.flags = 0x8000;
            m.has_requested = 1;
            memcpy(m.requested, c->lease.address, 4);
            memcpy(out->destination, broadcast4, 4);
            break;
        case NP_DHCP_RENEWING:
            memcpy(m.ciaddr, c->lease.address, 4);
            memcpy(out->destination, c->lease.server, 4);
            break;
        default: /* REBINDING */
            memcpy(m.ciaddr, c->lease.address, 4);
            memcpy(out->destination, broadcast4, 4);
            break;
    }
    int size = np_dhcp_build(&m, out->bytes, sizeof(out->bytes));
    if (size < 0)
    {
        return NP_DHCP_EVENT_NONE;
    }
    out->size = (size_t)size;
    c->sent_ms = now;
    return NP_DHCP_EVENT_SEND;
}

static void restart(struct np_dhcp_client* c, uint64_t now)
{
    c->state = NP_DHCP_INIT;
    c->next_ms = now;
    memset(&c->offer, 0, sizeof(c->offer));
}

/* A server can offer what it never grants. The pause keeps the exchange from
 * running at the speed of the network. */
static enum np_dhcp_event refuse(struct np_dhcp_client* c, uint64_t now, enum np_dhcp_event event)
{
    if (++c->refused >= c->max_attempts && c->max_attempts)
    {
        c->state = NP_DHCP_FAILED;
        return NP_DHCP_EVENT_FAILED;
    }
    restart(c, now + backoff(c, c->refused - 1));
    return event;
}

int np_dhcp_client_confirm(struct np_dhcp_client* c, uint64_t now)
{
    if (c->state < NP_DHCP_BOUND || c->state > NP_DHCP_REBOOTING)
    {
        return -1;
    }
    c->state = NP_DHCP_REBOOTING;
    c->xid = next_random(c);
    c->started_ms = c->next_ms = now;
    c->attempt = 0;
    return 0;
}

int np_dhcp_decline(struct np_dhcp_client* c, uint64_t now, struct np_dhcp_output* out)
{
    if (c->state != NP_DHCP_BOUND)
    {
        return -1;
    }
    struct np_dhcp_message m = {.type = NP_DHCP_DECLINE, .xid = c->xid, .has_requested = 1, .has_server_id = 1};
    memcpy(m.chaddr, c->mac, 6);
    memcpy(m.requested, c->lease.address, 4);
    memcpy(m.server_id, c->lease.server, 4);
    int size = np_dhcp_build(&m, out->bytes, sizeof(out->bytes));
    if (size < 0)
    {
        return -1;
    }
    out->size = (size_t)size;
    memcpy(out->destination, broadcast4, 4);
    memset(&c->lease, 0, sizeof(c->lease));
    restart(c, now + 10000);
    return 0;
}

static uint64_t lease_at(const struct np_dhcp_client* c, uint32_t seconds)
{
    return c->lease.acquired_ms + (uint64_t)seconds * 1000;
}

/* RFC 2131 section 4.4.5: retransmit after half the time remaining until
 * T2 (RENEWING) or until expiry (REBINDING), at least 60 s unless less remains. */
static uint64_t half_remaining(uint64_t now, uint64_t until)
{
    uint64_t remaining = until > now ? until - now : 0, wait = remaining / 2;
    uint64_t floor = remaining < 60000 ? remaining : 60000;
    return now + (wait > floor ? wait : floor);
}

enum np_dhcp_event np_dhcp_client_poll(struct np_dhcp_client* c, uint64_t now, struct np_dhcp_output* out)
{
    switch (c->state)
    {
        case NP_DHCP_INIT:
            if (now < c->next_ms)
            {
                return NP_DHCP_EVENT_NONE;
            }
            c->state = NP_DHCP_SELECTING;
            c->xid = next_random(c);
            c->started_ms = now;
            c->attempt = 0;
            /* fall through */
        case NP_DHCP_SELECTING:
        case NP_DHCP_REQUESTING:
        case NP_DHCP_REBOOTING:
            if (c->state == NP_DHCP_REBOOTING && now >= lease_at(c, c->lease.lease_s))
            {
                restart(c, now);
                memset(&c->lease, 0, sizeof(c->lease));
                return NP_DHCP_EVENT_EXPIRED;
            }
            if (now < c->next_ms && c->attempt)
            {
                return NP_DHCP_EVENT_NONE;
            }
            if (c->max_attempts && c->attempt >= c->max_attempts)
            {
                if (c->state == NP_DHCP_REQUESTING)
                {
                    return refuse(c, now, NP_DHCP_EVENT_NONE);
                }
                c->state = NP_DHCP_FAILED;
                return NP_DHCP_EVENT_FAILED;
            }
            c->next_ms = now + backoff(c, c->attempt);
            ++c->attempt;
            if (c->state != NP_DHCP_SELECTING)
            {
                c->request_ms = now;
            }
            return emit(c, now, c->state == NP_DHCP_SELECTING ? NP_DHCP_DISCOVER : NP_DHCP_REQUEST, out);
        case NP_DHCP_BOUND:
            if (now < lease_at(c, c->lease.t1_s))
            {
                return NP_DHCP_EVENT_NONE;
            }
            c->state = NP_DHCP_RENEWING;
            c->xid = next_random(c);
            c->started_ms = now;
            c->next_ms = now;
            /* fall through */
        case NP_DHCP_RENEWING:
            if (now >= lease_at(c, c->lease.t2_s))
            {
                c->state = NP_DHCP_REBINDING;
                c->next_ms = now;
            }
            else
            {
                if (now < c->next_ms)
                {
                    return NP_DHCP_EVENT_NONE;
                }
                c->request_ms = now;
                c->next_ms = half_remaining(now, lease_at(c, c->lease.t2_s));
                return emit(c, now, NP_DHCP_REQUEST, out);
            }
            /* fall through */
        case NP_DHCP_REBINDING:
            if (now >= lease_at(c, c->lease.lease_s))
            {
                restart(c, now);
                memset(&c->lease, 0, sizeof(c->lease));
                return NP_DHCP_EVENT_EXPIRED;
            }
            if (now < c->next_ms)
            {
                return NP_DHCP_EVENT_NONE;
            }
            c->request_ms = now;
            c->next_ms = half_remaining(now, lease_at(c, c->lease.lease_s));
            return emit(c, now, NP_DHCP_REQUEST, out);
        case NP_DHCP_FAILED:
        default:
            return NP_DHCP_EVENT_NONE;
    }
}

static void lease_from(struct np_dhcp_lease* lease, const struct np_dhcp_message* m)
{
    memset(lease, 0, sizeof(*lease));
    memcpy(lease->address, m->yiaddr, 4);
    if (m->has_server_id)
    {
        memcpy(lease->server, m->server_id, 4);
    }
    int prefix = m->has_mask ? np_ipv4_mask_prefix(m->mask) : -1;
    if (prefix < 1)
    {
        prefix = 24;
    }
    lease->prefix = (unsigned)prefix;
    uint32_t mask = np_ipv4_mask(lease->prefix);
    put32(lease->mask, mask);
    memcpy(lease->routers, m->routers, sizeof(m->routers));
    memcpy(lease->dns, m->dns, sizeof(m->dns));
    memcpy(lease->ntp, m->ntp, sizeof(m->ntp));
    lease->route_count = m->route_count;
    memcpy(lease->routes, m->routes, sizeof(lease->routes));
    /* RFC 3442 supersedes option 3 even without a default. */
    lease->router_count = m->route_count ? 0 : m->router_count;
    lease->dns_count = m->dns_count;
    lease->ntp_count = m->ntp_count;
    memcpy(lease->domain, m->domain, sizeof(lease->domain));
    lease->lease_s = m->lease_s;
    /* T1 0.5 and T2 0.875 of the lease unless the server set consistent values. */
    lease->t1_s = m->lease_s / 2;
    lease->t2_s = (uint32_t)((uint64_t)m->lease_s * 7 / 8);
    uint32_t t1 = m->has_t1 ? m->t1_s : lease->t1_s;
    uint32_t t2 = m->has_t2 ? m->t2_s : lease->t2_s;
    if (t1 && t1 < t2 && t2 < m->lease_s)
    {
        lease->t1_s = t1;
        lease->t2_s = t2;
    }
}

static int usable_address(const uint8_t a[4])
{
    return a[0] && a[0] != 127 && a[0] < 224 && memcmp(a, broadcast4, 4);
}

enum np_dhcp_event np_dhcp_client_receive(
    struct np_dhcp_client* c,
    uint64_t now,
    const uint8_t* bytes,
    size_t size,
    struct np_dhcp_output* out
)
{
    struct np_dhcp_message m;
    if (np_dhcp_parse(bytes, size, &m) < 0 || m.op != 2 || m.xid != c->xid || memcmp(m.chaddr, c->mac, 6)
        || !m.has_server_id || !usable_address(m.server_id) || (m.has_mask && np_ipv4_mask_prefix(m.mask) < 1))
    {
        return NP_DHCP_EVENT_NONE;
    }
    if (m.type == NP_DHCP_OFFER || m.type == NP_DHCP_ACK)
    {
        uint32_t host_mask = m.has_mask ? ~be32(m.mask) : 255;
        uint32_t host = be32(m.yiaddr) & host_mask;
        /* /31 and /32 have no network or broadcast address (RFC 3021). */
        if (!usable_address(m.yiaddr) || (host_mask > 1 && (!host || host == host_mask)))
        {
            return NP_DHCP_EVENT_NONE;
        }
    }
    switch (c->state)
    {
        case NP_DHCP_SELECTING:
            if (m.type != NP_DHCP_OFFER)
            {
                return NP_DHCP_EVENT_NONE;
            }
            lease_from(&c->offer, &m);
            c->state = NP_DHCP_REQUESTING;
            c->attempt = 1;
            c->request_ms = now;
            c->next_ms = now + backoff(c, 0);
            return emit(c, now, NP_DHCP_REQUEST, out);
        case NP_DHCP_REQUESTING:
        case NP_DHCP_RENEWING:
        case NP_DHCP_REBINDING:
        case NP_DHCP_REBOOTING:
        {
            const struct np_dhcp_lease* expected = c->state == NP_DHCP_REQUESTING ? &c->offer : &c->lease;
            if ((c->state != NP_DHCP_REBINDING && c->state != NP_DHCP_REBOOTING
                 && memcmp(m.server_id, expected->server, 4))
                || (c->state != NP_DHCP_REQUESTING && now >= lease_at(c, c->lease.lease_s)))
            {
                return NP_DHCP_EVENT_NONE; /* another server's answer to our broadcast */
            }
            if (m.type == NP_DHCP_NAK)
            {
                if (c->state == NP_DHCP_REQUESTING)
                {
                    return refuse(c, now, NP_DHCP_EVENT_NAK);
                }
                restart(c, now);
                memset(&c->lease, 0, sizeof(c->lease));
                return NP_DHCP_EVENT_NAK;
            }
            if (m.type != NP_DHCP_ACK || !m.has_lease || !m.lease_s || now >= c->request_ms + (uint64_t)m.lease_s * 1000
                || memcmp(m.yiaddr, expected->address, 4))
            {
                return NP_DHCP_EVENT_NONE;
            }
            struct np_dhcp_lease lease;
            lease_from(&lease, &m);
            lease.acquired_ms = c->request_ms;
            c->lease = lease;
            c->state = NP_DHCP_BOUND;
            c->attempt = c->refused = 0;
            return NP_DHCP_EVENT_BOUND;
        }
        default:
            return NP_DHCP_EVENT_NONE;
    }
}

uint64_t np_dhcp_client_wait_ms(const struct np_dhcp_client* c, uint64_t now)
{
    uint64_t at;
    switch (c->state)
    {
        case NP_DHCP_BOUND:
            at = lease_at(c, c->lease.t1_s);
            break;
        case NP_DHCP_RENEWING:
        {
            uint64_t t2 = lease_at(c, c->lease.t2_s);
            at = c->next_ms < t2 ? c->next_ms : t2;
            break;
        }
        case NP_DHCP_REBINDING:
        case NP_DHCP_REBOOTING: /* a replug keeps the lease, but not past its end */
        {
            uint64_t end = lease_at(c, c->lease.lease_s);
            at = c->next_ms < end ? c->next_ms : end;
            break;
        }
        case NP_DHCP_FAILED:
            return UINT64_MAX;
        default:
            at = c->next_ms;
            break;
    }
    return at > now ? at - now : 0;
}
