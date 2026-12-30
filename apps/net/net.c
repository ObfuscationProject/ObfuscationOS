#include "net.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h> /* rename(3) only: no formatted I/O */
#include <string.h>

void net_line_begin(struct net_line* line, const char* program)
{
    np_text_init(&line->text, line->bytes, sizeof(line->bytes) - 1);
    if (program)
    {
        np_text_str(&line->text, program);
        np_text_str(&line->text, ": ");
    }
}

void net_line_end(struct net_line* line, int fd)
{
    /* The capacity reserved one byte for the newline. */
    line->bytes[line->text.size] = '\n';
    size_t size = line->text.size + 1, at = 0;
    while (at < size)
    {
        ssize_t written = write(fd, line->bytes + at, size - at);
        if (written < 0 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            return;
        }
        at += (size_t)written;
    }
}

void net_print(int fd, const char* program, const char* message)
{
    struct net_line line;
    net_line_begin(&line, program);
    np_text_str(&line.text, message);
    net_line_end(&line, fd);
}

const char* net_errno_name(int error)
{
    switch (error)
    {
        case 0:
            return "0";
        case EPROTO:
            return "EPROTO";
        case ENOTTY:
            return "ENOTTY";
        case ENODEV:
            return "ENODEV";
        case EPERM:
            return "EPERM";
        case ENOENT:
            return "ENOENT";
        case EINTR:
            return "EINTR";
        case EIO:
            return "EIO";
        case EBADF:
            return "EBADF";
        case EAGAIN:
            return "EAGAIN";
        case ENOMEM:
            return "ENOMEM";
        case EACCES:
            return "EACCES";
        case EFAULT:
            return "EFAULT";
        case EBUSY:
            return "EBUSY";
        case EEXIST:
            return "EEXIST";
        case ENOTDIR:
            return "ENOTDIR";
        case EISDIR:
            return "EISDIR";
        case EINVAL:
            return "EINVAL";
        case ENFILE:
            return "ENFILE";
        case EMFILE:
            return "EMFILE";
        case ENOSPC:
            return "ENOSPC";
        case EROFS:
            return "EROFS";
        case EPIPE:
            return "EPIPE";
        case ERANGE:
            return "ERANGE";
        case ENOSYS:
            return "ENOSYS";
        case ENOTSOCK:
            return "ENOTSOCK";
        case EDESTADDRREQ:
            return "EDESTADDRREQ";
        case EMSGSIZE:
            return "EMSGSIZE";
        case EPROTOTYPE:
            return "EPROTOTYPE";
        case ENOPROTOOPT:
            return "ENOPROTOOPT";
        case EPROTONOSUPPORT:
            return "EPROTONOSUPPORT";
        case EOPNOTSUPP:
            return "EOPNOTSUPP";
        case EAFNOSUPPORT:
            return "EAFNOSUPPORT";
        case EADDRINUSE:
            return "EADDRINUSE";
        case EADDRNOTAVAIL:
            return "EADDRNOTAVAIL";
        case ENETDOWN:
            return "ENETDOWN";
        case ENETUNREACH:
            return "ENETUNREACH";
        case ECONNABORTED:
            return "ECONNABORTED";
        case ECONNRESET:
            return "ECONNRESET";
        case ENOBUFS:
            return "ENOBUFS";
        case EISCONN:
            return "EISCONN";
        case ENOTCONN:
            return "ENOTCONN";
        case ETIMEDOUT:
            return "ETIMEDOUT";
        case ECONNREFUSED:
            return "ECONNREFUSED";
        case EHOSTUNREACH:
            return "EHOSTUNREACH";
        case EALREADY:
            return "EALREADY";
        case EINPROGRESS:
            return "EINPROGRESS";
        default:
            return "E?";
    }
}

int net_clock_ms(uint64_t* milliseconds)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
    {
        return -1;
    }
    *milliseconds = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
    return 0;
}

uint64_t net_now_ms(void)
{
    uint64_t now;
    return net_clock_ms(&now) < 0 ? 0 : now;
}

int net_read_file(const char* path, char* bytes, size_t capacity, size_t* size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    size_t used = 0;
    for (;;)
    {
        if (used + 1 >= capacity)
        {
            close(fd);
            errno = EFBIG;
            return -1;
        }
        ssize_t got = read(fd, bytes + used, capacity - 1 - used);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got < 0)
        {
            int saved = errno;
            close(fd);
            errno = saved;
            return -1;
        }
        if (!got)
        {
            break;
        }
        used += (size_t)got;
    }
    close(fd);
    bytes[used] = 0;
    *size = used;
    return 0;
}

int net_write_file(const char* path, const char* bytes, size_t size)
{
    char temporary[128];
    struct np_text name;
    np_text_init(&name, temporary, sizeof(temporary));
    np_text_str(&name, path);
    np_text_str(&name, ".new");
    if (name.overflow)
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
    {
        return -1;
    }
    size_t at = 0;
    while (at < size)
    {
        ssize_t written = write(fd, bytes + at, size - at);
        if (written < 0 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            int saved = written < 0 ? errno : EIO;
            close(fd);
            unlink(temporary);
            errno = saved;
            return -1;
        }
        at += (size_t)written;
    }
    if (close(fd) < 0 || rename(temporary, path) < 0)
    {
        int saved = errno;
        unlink(temporary);
        errno = saved;
        return -1;
    }
    return 0;
}

const char* net_config_value(const char* text, size_t size, const char* key, size_t index, char* out, size_t capacity)
{
    size_t key_size = strlen(key), at = 0, seen = 0;
    while (at < size)
    {
        size_t end = at;
        while (end < size && text[end] != '\n')
        {
            ++end;
        }
        const char* line = text + at;
        size_t length = end - at;
        at = end + 1;
        const char* hash = memchr(line, '#', length);
        if (hash)
        {
            length = (size_t)(hash - line);
        }
        while (length && (line[0] == ' ' || line[0] == '\t'))
        {
            ++line;
            --length;
        }
        while (length && (line[length - 1] == ' ' || line[length - 1] == '\t' || line[length - 1] == '\r'))
        {
            --length;
        }
        if (length <= key_size || memcmp(line, key, key_size) || (line[key_size] != ' ' && line[key_size] != '\t'))
        {
            continue;
        }
        if (seen++ != index)
        {
            continue;
        }
        const char* value = line + key_size;
        size_t value_size = length - key_size;
        while (value_size && (value[0] == ' ' || value[0] == '\t'))
        {
            ++value;
            --value_size;
        }
        if (value_size >= capacity)
        {
            return NULL;
        }
        memcpy(out, value, value_size);
        out[value_size] = 0;
        return out;
    }
    return NULL;
}

socklen_t net_sockaddr(const struct np_address* address, uint16_t port, struct sockaddr_storage* out)
{
    memset(out, 0, sizeof(*out));
    if (address->family == 6)
    {
        struct sockaddr_in6* six = (struct sockaddr_in6*)out;
        six->sin6_family = AF_INET6;
        six->sin6_port = htons(port);
        memcpy(&six->sin6_addr, address->bytes, 16);
        if (address->bytes[0] == 0xfe && (address->bytes[1] & 0xc0) == 0x80)
        {
            six->sin6_scope_id = 1;
        }
        return sizeof(*six);
    }
    struct sockaddr_in* four = (struct sockaddr_in*)out;
    four->sin_family = AF_INET;
    four->sin_port = htons(port);
    memcpy(&four->sin_addr, address->bytes, 4);
    return sizeof(*four);
}

static int from_sockaddr(const struct sockaddr_storage* in, struct np_address* address)
{
    memset(address, 0, sizeof(*address));
    if (in->ss_family == AF_INET6)
    {
        address->family = 6;
        memcpy(address->bytes, &((const struct sockaddr_in6*)in)->sin6_addr, 16);
        return 0;
    }
    if (in->ss_family == AF_INET)
    {
        address->family = 4;
        memcpy(address->bytes, &((const struct sockaddr_in*)in)->sin_addr, 4);
        return 0;
    }
    errno = EAFNOSUPPORT;
    return -1;
}

void net_address_text(struct np_text* text, const struct np_address* address)
{
    if (address->family == 6)
    {
        np_text_ipv6(text, address->bytes);
    }
    else
    {
        np_text_ipv4(text, address->bytes);
    }
}

int net_address_parse(const char* text, struct np_address* address)
{
    memset(address, 0, sizeof(*address));
    size_t size = strlen(text);
    if (np_ipv4_parse(text, size, address->bytes) == 0)
    {
        address->family = 4;
        return 0;
    }
    if (np_ipv6_parse(text, size, address->bytes) == 0)
    {
        address->family = 6;
        return 0;
    }
    return -1;
}

int net_source_address(const struct np_address* destination, struct np_address* source)
{
    struct sockaddr_storage peer, name;
    socklen_t size = net_sockaddr(destination, 9, &peer), name_size = sizeof(name);
    int fd = socket(destination->family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    int result = connect(fd, (struct sockaddr*)&peer, size);
    if (result == 0)
    {
        result = getsockname(fd, (struct sockaddr*)&name, &name_size);
    }
    if (result == 0)
    {
        result = from_sockaddr(&name, source);
    }
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

int net_set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int net_wait(int fd, short events, uint64_t deadline_ms, short* revents)
{
    for (;;)
    {
        uint64_t now = net_now_ms();
        if (now >= deadline_ms)
        {
            return 0;
        }
        uint64_t left = deadline_ms - now;
        struct pollfd entry = {fd, events, 0};
        int ready = poll(&entry, 1, left > 60000 ? 60000 : (int)left);
        if (ready < 0 && errno == EINTR)
        {
            continue;
        }
        if (ready < 0)
        {
            return -1;
        }
        if (ready > 0)
        {
            if (revents)
            {
                *revents = entry.revents;
            }
            return 1;
        }
    }
}

uint32_t net_random32(void)
{
    uint32_t value = 0;
    if (getrandom(&value, sizeof(value), 0) != (ssize_t)sizeof(value))
    {
        struct timespec now = {0};
        clock_gettime(CLOCK_MONOTONIC, &now);
        value = (uint32_t)now.tv_nsec ^ (uint32_t)now.tv_sec * 2654435761u ^ (uint32_t)getpid();
    }
    return value;
}

long net_udp_exchange(
    const struct np_address* server,
    uint16_t port,
    const uint8_t* request,
    size_t request_size,
    uint8_t* reply,
    size_t reply_capacity,
    unsigned timeout_ms,
    unsigned attempts,
    net_accept_fn accept,
    void* context
)
{
    struct sockaddr_storage peer;
    socklen_t size = net_sockaddr(server, port, &peer);
    int fd = socket(server->family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    if (net_set_nonblocking(fd) < 0 || connect(fd, (struct sockaddr*)&peer, size) < 0)
    {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    int error = ETIMEDOUT;
    for (unsigned attempt = 0; attempt < attempts; ++attempt)
    {
        if (send(fd, request, request_size, 0) < 0)
        {
            error = errno;
            /* A refusal reported for an earlier datagram is taken once. */
            if (error == ECONNREFUSED)
            {
                break;
            }
            continue;
        }
        uint64_t deadline = net_now_ms() + timeout_ms;
        for (;;)
        {
            int ready = net_wait(fd, POLLIN, deadline, NULL);
            if (ready <= 0)
            {
                if (ready < 0)
                {
                    error = errno;
                }
                break;
            }
            ssize_t got = recv(fd, reply, reply_capacity, 0);
            if (got < 0)
            {
                if (errno == EAGAIN || errno == EINTR)
                {
                    continue;
                }
                error = errno;
                close(fd);
                errno = error;
                return -1;
            }
            int verdict = accept(context, reply, (size_t)got);
            if (verdict > 0)
            {
                close(fd);
                return got;
            }
            if (verdict < 0)
            {
                close(fd);
                errno = EPROTO;
                return -1;
            }
        }
    }
    close(fd);
    errno = error;
    return -1;
}

/* Netlink fields are native endian. Only the ND option is in wire order. */
static uint16_t native16(const uint8_t* data)
{
    uint16_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

static uint32_t native32(const uint8_t* data)
{
    uint32_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

static int parse_dump6(
    enum net6_dump kind,
    unsigned index,
    uint32_t seq,
    const uint8_t* data,
    size_t length,
    struct net6_snapshot* out
)
{
    int all = kind == NET6_ADDR_ALL;
    if (all)
    {
        kind = NET6_ADDR;
    }
    size_t count = 0;
    out->count = 0;
    while (length >= 16)
    {
        size_t n = native32(data);
        unsigned type = native16(data + 4);
        if (n < 16 || n > length || n % 4 || native32(data + 8) != seq || (native16(data + 6) & 16))
        {
            return -1;
        }
        if (type == 3)
        {
            if (length != n || (n != 16 && (n != 20 || native32(data + 16))))
            {
                return -1;
            }
            out->count = count;
            return 0;
        }
        unsigned expected = kind == NET6_ADDR ? 20 : kind == NET6_ROUTE ? 24 : 68;
        size_t base = kind == NET6_ADDR ? 24 : kind == NET6_ROUTE ? 28 : 56;
        if (type != expected || n < base || data[16] != AF_INET6)
        {
            return -1;
        }
        struct net6_record r = {.lifetime = UINT32_MAX};
        unsigned device = native32(data + 20);
        if (kind == NET6_RDNSS)
        {
            if (native16(data + 18) != 24 || data[24] != 134 || data[25] || data[32] != 25 || data[33] != 3)
            {
                return -1;
            }
            r.lifetime = ntohl(native32(data + 36));
            memcpy(r.address, data + 40, 16);
            if (r.address[0] == 255 || !memcmp(r.address, (uint8_t[16]){0}, 16))
            {
                return -1;
            }
        }
        else
        {
            r.prefix = data[17];
            if (r.prefix > 128)
            {
                return -1;
            }
            if (kind == NET6_ADDR)
            {
                r.flags = data[18];
                r.scope = data[19];
            }
            else
            {
                device = 0;
                r.protocol = data[21];
            }
        }
        uint32_t seen = 0;
        for (size_t at = base; at < n;)
        {
            if (n - at < 4)
            {
                return -1;
            }
            size_t size = native16(data + at);
            unsigned attr = native16(data + at + 2);
            if (size < 4 || size > n - at)
            {
                return -1;
            }
            const uint8_t* value = data + at + 4;
            if (attr < 32)
            {
                uint32_t bit = 1u << attr;
                if (seen & bit)
                {
                    return -1;
                }
                seen |= bit;
            }
            if (attr == 1 || (kind == NET6_ROUTE && attr == 5))
            {
                if (size != 20)
                {
                    return -1;
                }
                memcpy(kind == NET6_RDNSS || attr == 5 ? r.via : r.address, value, 16);
            }
            else if (kind == NET6_ROUTE && (attr == 4 || attr == 6 || attr == 23))
            {
                if (size != 8)
                {
                    return -1;
                }
                if (attr == 4)
                {
                    device = native32(value);
                }
                if (attr == 6)
                {
                    r.metric = native32(value);
                }
                if (attr == 23)
                {
                    r.lifetime = native32(value);
                }
            }
            else if (kind == NET6_ADDR && attr == 6)
            {
                if (size != 20)
                {
                    return -1;
                }
                r.lifetime = native32(value + 4);
            }
            at += (size + 3) & ~(size_t)3;
        }
        if (!device || (!(seen & 2) && (kind != NET6_ROUTE || r.prefix)))
        {
            return -1;
        }
        if (device == index && r.lifetime && (all || !(r.flags & (64 | 8))))
        {
            if (count == 16)
            {
                return -1;
            }
            out->records[count++] = r;
        }
        data += n;
        length -= n;
    }
    return -1;
}

int net_dump6(enum net6_dump kind, unsigned index, struct net6_snapshot* out)
{
    out->count = 0;
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }

    struct
    {
        uint32_t length;
        uint16_t type, flags;
        uint32_t seq, pid;
        uint8_t family, padding[11];
    } request = {sizeof(request), (uint16_t)(kind == NET6_ADDR_ALL ? NET6_ADDR : kind), 0x301, 1, 0, AF_INET6, {0}};

    struct
    {
        uint16_t family, pad;
        uint32_t pid, groups;
    } kernel = {AF_NETLINK, 0, 0, 0};

    uint8_t reply[2048];
    int result = -1;
    if (sendto(fd, &request, sizeof(request), 0, (struct sockaddr*)&kernel, sizeof(kernel)) == (ssize_t)sizeof(request))
    {
        ssize_t got = recvfrom(fd, reply, sizeof(reply), 0, NULL, NULL);
        if (got > 0)
        {
            result = parse_dump6(kind, index, request.seq, reply, (size_t)got, out);
            if (result < 0)
            {
                errno = EPROTO;
            }
        }
    }
    close(fd);
    return result;
}

/* ---- Resolver --------------------------------------------------------------- */

const char* net_dns_status_name(enum np_dns_status status)
{
    switch (status)
    {
        case NP_DNS_OK:
            return "NOERROR";
        case NP_DNS_NODATA:
            return "NODATA";
        case NP_DNS_NXDOMAIN:
            return "NXDOMAIN";
        case NP_DNS_SERVFAIL:
            return "SERVFAIL";
        case NP_DNS_TRUNCATED:
            return "TRUNCATED";
        case NP_DNS_MISMATCH:
            return "MISMATCH";
        default:
            return "MALFORMED";
    }
}

/* RFC 6724 section 2.1. IPv4 uses the mapped policy entry. */
struct policy
{
    unsigned precedence, label, scope;
};

static struct policy policy_for(const struct np_address* a)
{
    const uint8_t* b = a->bytes;
    if (a->family == 4 || !memcmp(b, (uint8_t[12]){[10] = 255, [11] = 255}, 12))
    {
        if (a->family == 6)
        {
            b += 12;
        }
        return (struct policy){35, 4, b[0] == 127 || (b[0] == 169 && b[1] == 254) ? 2u : 14u};
    }
    if (!memcmp(b, (uint8_t[16]){[15] = 1}, 16))
    {
        return (struct policy){50, 0, 2};
    }
    if (b[0] == 0x20 && b[1] == 2)
    {
        return (struct policy){30, 2, 14};
    }
    if (!memcmp(b, (uint8_t[4]){0x20, 1}, 4))
    {
        return (struct policy){5, 5, 14};
    }
    if ((b[0] & 0xfe) == 0xfc)
    {
        return (struct policy){3, 13, 14};
    }
    if (!memcmp(b, (uint8_t[12]){0}, 12))
    {
        return (struct policy){1, 3, 14};
    }
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0xc0)
    {
        return (struct policy){1, 11, 5};
    }
    if (b[0] == 0x3f && b[1] == 0xfe)
    {
        return (struct policy){1, 12, 14};
    }
    return (struct policy){40, 1, b[0] == 0xfe && (b[1] & 0xc0) == 0x80 ? 2u : 14u};
}

static unsigned rank_address(
    const struct np_address* dest,
    const struct np_address* source,
    const struct net6_snapshot* local
)
{
    struct policy d = policy_for(dest), s = policy_for(source);
    int deprecated = 0;
    unsigned prefix = 0;
    if (source->family == 6)
    {
        for (size_t i = 0; i < local->count; i++)
        {
            if (!memcmp(source->bytes, local->records[i].address, 16))
            {
                deprecated = local->records[i].flags & 32;
            }
        }
        while (prefix < 128 && !((source->bytes[prefix / 8] ^ dest->bytes[prefix / 8]) & (128u >> (prefix % 8))))
        {
            ++prefix;
        }
    }
    /* One native link, no home addresses. Preserve ties in reply order. */
    return 1u << 24 | (unsigned)(d.scope == s.scope) << 23 | (unsigned)!deprecated << 22
           | (unsigned)(d.label == s.label) << 21 | d.precedence << 13 | (15 - d.scope) << 8 | prefix;
}

static void order_addresses(struct net_resolution* out)
{
    if (out->count < 2)
    {
        return;
    }
    struct net6_snapshot local;
    net_dump6(NET6_ADDR, 1, &local);
    unsigned scores[NP_ADDRESSES_MAX];
    for (size_t i = 0; i < out->count; i++)
    {
        struct np_address a = out->addresses[i], source;
        unsigned score = net_source_address(&a, &source) == 0 && source.family == a.family
                                 && memcmp(source.bytes, (uint8_t[16]){0}, 16)
                             ? rank_address(&a, &source, &local)
                             : 0;
        size_t j = i;
        while (j && score > scores[j - 1])
        {
            scores[j] = scores[j - 1];
            out->addresses[j] = out->addresses[j - 1];
            --j;
        }
        scores[j] = score;
        out->addresses[j] = a;
    }
}

static void parse_resolver(char* text, size_t size, struct np_resolv_conf* conf)
{
    /* A one-shot netd may have exited before a withdrawal. */
    static const char header[] = "# generated by netd(8)\n";
    int generated = size && !strncmp(text, header, sizeof(header) - 1);
    if (generated)
    {
        for (char* line = text; *line;)
        {
            size_t len = strcspn(line, "\n");
            if (len >= 8 && !memcmp(line + len - 8, " # rdnss", 8))
            {
                *line = '#';
            }
            line += len + (line[len] == '\n');
        }
    }
    np_resolv_parse(text, size, conf);
    if (generated && !strstr(text, "\n# ipv6 off\n") && !strstr(text, "\n# manual dns\n"))
    {
        struct net6_snapshot dns;
        net_dump6(NET6_RDNSS, 1, &dns);
        for (size_t i = 0; i < dns.count && conf->count < NP_NAMESERVERS_MAX; i++)
        {
            struct np_address address = {.family = 6};
            memcpy(address.bytes, dns.records[i].address, 16);
            size_t j = 0;
            while (j < conf->count && memcmp(&conf->nameservers[j], &address, sizeof(address)))
            {
                ++j;
            }
            if (j == conf->count)
            {
                conf->nameservers[conf->count++] = address;
            }
        }
    }
}

static void load_resolv(struct np_resolv_conf* conf)
{
    static char text[NET_FILE_MAX];
    size_t size = 0;
    if (net_read_file(NET_RESOLV_STATIC, text, sizeof(text), &size) < 0
        && net_read_file(NET_RESOLV_DYNAMIC, text, sizeof(text), &size) < 0)
    {
        size = 0;
    }
    parse_resolver(text, size, conf);
}

static void dns_merge(struct net_resolution* out, const struct np_dns_answer* answer)
{
    if (!answer->count)
    {
        return;
    }
    /* Reserve room for at least one address of the other family. */
    if (out->count == NP_ADDRESSES_MAX)
    {
        --out->count;
    }
    for (size_t i = 0; i < answer->count && out->count < NP_ADDRESSES_MAX; ++i)
    {
        out->addresses[out->count++] = answer->addresses[i];
    }
    if (answer->ttl < out->ttl)
    {
        out->ttl = answer->ttl;
    }
    memcpy(out->canonical, answer->canonical, sizeof(out->canonical));
}

/* One connected socket per server, one round deadline for both questions. */
static int dns_lookup(
    const char* name,
    unsigned family,
    const struct np_resolv_conf* conf,
    uint64_t deadline,
    struct net_resolution* out
)
{
    const uint16_t types[2] = {NP_DNS_A, NP_DNS_AAAA};
    unsigned pending = family == 4 ? 1 : family == 6 ? 2 : 3;
    out->error = ETIMEDOUT;
    for (unsigned round = 0; pending && round < conf->attempts && net_now_ms() < deadline; ++round)
    {
        uint16_t ids[2] = {(uint16_t)net_random32(), (uint16_t)net_random32()};
        struct pollfd fds[NP_NAMESERVERS_MAX];
        unsigned sent[NP_NAMESERVERS_MAX] = {0};
        uint64_t until = net_now_ms() + 1000u * conf->timeout_s;
        if (until > deadline)
        {
            until = deadline;
        }
        for (size_t i = 0; i < conf->count; i++)
        {
            struct sockaddr_storage address;
            socklen_t len = net_sockaddr(&conf->nameservers[i], 53, &address);
            int fd = socket(address.ss_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            fds[i] = (struct pollfd){fd, POLLIN, 0};
            if (fd < 0 || net_set_nonblocking(fd) < 0 || connect(fd, (struct sockaddr*)&address, len) < 0)
            {
                out->error = errno;
                continue;
            }
            for (unsigned q = 0; q < 2 && net_now_ms() < until; q++)
            {
                if (!(pending & (1u << q)))
                {
                    continue;
                }
                uint8_t request[NP_DNS_MESSAGE_MAX];
                int size = np_dns_query_build(ids[q], name, types[q], request, sizeof(request));
                if (size > 0 && send(fd, request, (size_t)size, 0) == size)
                {
                    sent[i] |= 1u << q;
                }
                else
                {
                    out->error = size < 0 ? EINVAL : errno;
                }
            }
        }
        uint64_t retry = UINT64_MAX;
        while (pending)
        {
            size_t active = 0;
            for (size_t i = 0; i < conf->count; i++)
            {
                if (sent[i] & pending)
                {
                    ++active;
                }
                else if (fds[i].fd >= 0)
                {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                }
            }
            uint64_t now = net_now_ms();
            if (!active || now >= until)
            {
                break;
            }
            /* Recover one lost question within the dual-stack grace period. */
            if (now >= retry)
            {
                retry = UINT64_MAX;
                unsigned q = pending == 1 ? 0 : 1;
                uint8_t request[NP_DNS_MESSAGE_MAX];
                int size = np_dns_query_build(ids[q], name, types[q], request, sizeof(request));
                for (size_t i = 0; i < conf->count; i++)
                {
                    if (size > 0 && (sent[i] & pending))
                    {
                        send(fds[i].fd, request, (size_t)size, 0);
                    }
                }
            }
            uint64_t wake = retry < until ? retry : until;
            int ready = poll(fds, conf->count, (int)(wake - now));
            if (!ready && wake == retry)
            {
                continue;
            }
            if (ready < 0 && errno == EINTR)
            {
                continue;
            }
            if (ready <= 0)
            {
                break;
            }
            for (size_t i = 0; i < conf->count; i++)
            {
                if (!fds[i].revents)
                {
                    continue;
                }
                uint8_t reply[NP_DNS_MESSAGE_MAX + 1];
                ssize_t n = recv(fds[i].fd, reply, sizeof(reply), 0);
                if (n < 0)
                {
                    if (errno != EINTR && errno != EAGAIN)
                    {
                        sent[i] = 0;
                    }
                    continue;
                }
                if (n < 12 || (size_t)n > NP_DNS_MESSAGE_MAX)
                {
                    continue;
                }
                for (unsigned q = 0; q < 2; q++)
                {
                    unsigned bit = 1u << q;
                    if (!(sent[i] & pending & bit) || ntohs(native16(reply)) != ids[q])
                    {
                        continue;
                    }
                    struct np_dns_answer answer;
                    np_dns_response_parse(reply, (size_t)n, ids[q], name, types[q], &answer);
                    if (answer.status == NP_DNS_MISMATCH || answer.status == NP_DNS_MALFORMED)
                    {
                        continue;
                    }
                    sent[i] &= ~bit;
                    out->status = answer.status;
                    if (!out->count)
                    {
                        out->server = conf->nameservers[i];
                    }
                    out->error = 0;
                    if (answer.status == NP_DNS_SERVFAIL || answer.status == NP_DNS_TRUNCATED)
                    {
                        continue;
                    }
                    pending &= ~bit;
                    if (answer.status == NP_DNS_NXDOMAIN)
                    {
                        pending = 0;
                    }
                    if (answer.status == NP_DNS_OK)
                    {
                        dns_merge(out, &answer);
                        uint64_t grace = net_now_ms() + 200;
                        retry = grace - 100;
                        if (until > grace)
                        {
                            until = grace;
                        }
                    }
                }
            }
        }
        for (size_t i = 0; i < conf->count; i++)
        {
            if (fds[i].fd >= 0)
            {
                close(fds[i].fd);
            }
        }
        if (out->count)
        {
            out->status = NP_DNS_OK;
            out->error = 0;
            order_addresses(out);
            return 0;
        }
    }
    return out->error ? -1 : 0;
}

int net_resolve(const char* name, unsigned family, const struct np_address* server, struct net_resolution* out)
{
    return net_resolve_until(name, family, server, UINT64_MAX, out);
}

int net_resolve_until(
    const char* name,
    unsigned family,
    const struct np_address* server,
    uint64_t deadline,
    struct net_resolution* out
)
{
    static char hosts[64 * 1024];
    memset(out, 0, sizeof(*out));
    out->ttl = UINT32_MAX;
    struct np_address literal;
    if (net_address_parse(name, &literal) == 0)
    {
        if (family && family != literal.family)
        {
            out->error = EAFNOSUPPORT;
            return -1;
        }
        out->addresses[0] = literal;
        out->count = 1;
        out->source = NET_SOURCE_LITERAL;
        return 0;
    }
    if (np_name_normalize(name, strlen(name), out->canonical) < 0)
    {
        out->error = EINVAL;
        return -1;
    }
    size_t size = 0;
    if (net_read_file(NET_HOSTS_PATH, hosts, sizeof(hosts), &size) == 0)
    {
        out->count = np_hosts_lookup(hosts, size, name, family, out->addresses, NP_ADDRESSES_MAX);
        if (out->count)
        {
            out->source = NET_SOURCE_HOSTS;
            order_addresses(out);
            return 0;
        }
    }
    struct np_resolv_conf conf;
    load_resolv(&conf);
    if (server)
    {
        conf.nameservers[0] = *server;
        conf.count = 1;
    }
    if (!conf.count)
    {
        out->error = ENOENT;
        return -1;
    }
    out->source = NET_SOURCE_DNS;
    return dns_lookup(name, family, &conf, deadline, out);
}

int net_connect(const struct net_resolution* r, uint16_t port, uint64_t deadline, size_t* chosen)
{
    struct pollfd fds[NP_ADDRESSES_MAX];
    size_t order[NP_ADDRESSES_MAX], started = 0, active = 0;
    for (size_t i = 0; i < r->count; i++)
    {
        order[i] = i;
    }
    for (size_t i = 1; i < r->count; i++)
    {
        if (r->addresses[i].family == r->addresses[0].family)
        {
            continue;
        }
        memmove(order + 2, order + 1, (i - 1) * sizeof(*order));
        order[1] = i;
        break;
    }
    uint64_t next = 0;
    int winner = -1, error = EHOSTUNREACH;
    while (started < r->count || active)
    {
        uint64_t now = net_now_ms();
        if (now >= deadline)
        {
            error = ETIMEDOUT;
            break;
        }
        if (started < r->count && (!active || now >= next))
        {
            struct sockaddr_storage address;
            size_t i = started++;
            socklen_t len = net_sockaddr(&r->addresses[order[i]], port, &address);
            int fd = socket(address.ss_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
            fds[i] = (struct pollfd){fd, POLLOUT, 0};
            if (fd >= 0 && !net_set_nonblocking(fd))
            {
                if (!connect(fd, (struct sockaddr*)&address, len))
                {
                    winner = fd;
                    *chosen = order[i];
                    break;
                }
                if (errno == EINPROGRESS || errno == EALREADY || errno == EAGAIN)
                {
                    ++active;
                    next = now + 250;
                    continue;
                }
            }
            error = errno;
            if (fd >= 0)
            {
                close(fd);
            }
            fds[i].fd = -1;
            continue;
        }
        uint64_t wake = started < r->count && next < deadline ? next : deadline;
        int ready = poll(fds, started, wake - now > 60000 ? 60000 : (int)(wake - now));
        if (ready < 0 && errno == EINTR)
        {
            continue;
        }
        if (ready < 0)
        {
            error = errno;
            break;
        }
        for (size_t i = 0; i < started && ready; i++)
        {
            if (!fds[i].revents)
            {
                continue;
            }
            int reason = 0;
            socklen_t size = sizeof(reason);
            if (getsockopt(fds[i].fd, SOL_SOCKET, SO_ERROR, &reason, &size) < 0)
            {
                reason = errno;
            }
            if (!reason && (fds[i].revents & POLLOUT))
            {
                winner = fds[i].fd;
                *chosen = order[i];
                break;
            }
            error = reason ? reason : ECONNREFUSED;
            close(fds[i].fd);
            fds[i].fd = -1;
            --active;
            next = 0;
        }
        if (winner >= 0)
        {
            break;
        }
    }
    for (size_t i = 0; i < started; i++)
    {
        if (fds[i].fd >= 0 && fds[i].fd != winner)
        {
            close(fds[i].fd);
        }
    }
    if (winner < 0)
    {
        errno = error;
    }
    return winner;
}
