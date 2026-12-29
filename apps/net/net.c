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
        struct timespec now;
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

struct dns_query
{
    uint16_t id, type;
    const char* name;
    struct np_dns_answer answer;
};

static int dns_accept(void* context, const uint8_t* reply, size_t size)
{
    struct dns_query* query = context;
    np_dns_response_parse(reply, size, query->id, query->name, query->type, &query->answer);
    /* Mismatched replies (stale IDs, spoofing attempts) are skipped. */
    return query->answer.status == NP_DNS_MISMATCH ? 0 : 1;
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
    np_resolv_parse(text, size, conf);
}

/* One record type against every server, `attempts` rounds (resolv.conf(5)). */
static int dns_lookup(
    const char* name,
    uint16_t type,
    const struct np_resolv_conf* conf,
    uint64_t deadline,
    struct net_resolution* out
)
{
    uint8_t request[NP_DNS_MESSAGE_MAX], reply[NP_DNS_MESSAGE_MAX];
    struct dns_query query;
    query.type = type;
    query.name = name;
    out->error = ETIMEDOUT;
    for (unsigned round = 0; round < conf->attempts; ++round)
    {
        for (size_t s = 0; s < conf->count; ++s)
        {
            const uint64_t now = net_now_ms();
            if (now >= deadline)
            {
                out->error = ETIMEDOUT;
                return -1;
            }
            const uint64_t left = deadline - now, limit = (uint64_t)conf->timeout_s * 1000;
            query.id = (uint16_t)net_random32();
            int size = np_dns_query_build(query.id, name, type, request, sizeof(request));
            if (size < 0)
            {
                out->error = EINVAL;
                return -1;
            }
            long got = net_udp_exchange(
                &conf->nameservers[s],
                53,
                request,
                (size_t)size,
                reply,
                sizeof(reply),
                (unsigned)(left < limit ? left : limit),
                1,
                dns_accept,
                &query
            );
            if (got < 0)
            {
                out->error = errno;
                continue;
            }
            out->status = query.answer.status;
            out->server = conf->nameservers[s];
            out->error = 0;
            /* SERVFAIL and malformed replies move on to the next server. */
            if (query.answer.status == NP_DNS_SERVFAIL || query.answer.status == NP_DNS_MALFORMED)
            {
                continue;
            }
            if (query.answer.status != NP_DNS_OK)
            {
                return 0;
            }
            for (size_t i = 0; i < query.answer.count && out->count < NP_ADDRESSES_MAX; ++i)
            {
                out->addresses[out->count++] = query.answer.addresses[i];
            }
            if (query.answer.ttl < out->ttl)
            {
                out->ttl = query.answer.ttl;
            }
            memcpy(out->canonical, query.answer.canonical, sizeof(out->canonical));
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
    int failed = 0;
    if (family != 6)
    {
        failed |= dns_lookup(name, NP_DNS_A, &conf, deadline, out) < 0;
    }
    if (family != 4 && out->status != NP_DNS_NXDOMAIN)
    {
        size_t before = out->count;
        enum np_dns_status first = out->status;
        int result = dns_lookup(name, NP_DNS_AAAA, &conf, deadline, out);
        if (family == 6)
        {
            failed = result < 0;
        }
        else if (before && (result < 0 || out->status != NP_DNS_OK))
        {
            out->status = first;
        }
    }
    if (out->count)
    {
        out->status = NP_DNS_OK;
        out->error = 0;
        return 0;
    }
    return failed && out->error ? -1 : 0;
}
