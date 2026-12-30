#ifndef OS_NET_NETD6_H
#define OS_NET_NETD6_H

#include <sys/ioctl.h>

#define CONF6 "/proc/sys/net/ipv6/conf/eth0/"
#define OWNED6 NET_STATE_DIR "/owned6"

/* Native scalars, network-order addresses. The route's info word follows the target ABI. */
struct address_request6
{
    uint8_t address[16];
    uint32_t prefix, index;
};

struct route_request6
{
    uint8_t destination[16], source[16], gateway[16];
    uint32_t type;
    uint16_t prefix, source_prefix;
    uint32_t metric;
    unsigned long info;
    uint32_t flags, index;
};

_Static_assert(sizeof(struct address_request6) == 24, "in6_ifreq");
_Static_assert(sizeof(struct route_request6) == (sizeof(long) == 8 ? 80 : 72), "in6_rtmsg");

enum
{
    DEFAULT_METRIC6 = 100,
    DAD_FAILED = 8,
    TENTATIVE = 64,
    PERMANENT = 128
};

static int change6(uint16_t command, void* request)
{
    int fd = socket(AF_INET6, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    int result = ioctl(fd, command, request);
    int error = errno;
    close(fd);
    errno = error;
    return result;
}

static int read_switch6(const char* path, char* actual)
{
    char value[8];
    size_t size;
    if (net_read_file(path, value, sizeof(value), &size) < 0)
    {
        return -1;
    }
    if (size && value[size - 1] == '\n')
    {
        value[--size] = 0;
    }
    if ((size != 1 || value[0] < '0' || value[0] > '2') && strcmp(value, "-1"))
    {
        errno = EPROTO;
        return -1;
    }
    *actual = value[0];
    return 0;
}

static int switch6(const char* path, char wanted, char* actual)
{
    if (!*actual && read_switch6(path, actual))
    {
        return -1;
    }
    if (*actual == wanted)
    {
        return 0;
    }
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t n = write(fd, &wanted, 1);
    int error = n < 0 ? errno : EIO;
    close(fd);
    if (n != 1)
    {
        errno = error;
        return -1;
    }
    *actual = wanted;
    return 0;
}

static void error6(struct np_text* s, const char* step, int error)
{
    np_text_str(s, "\nerror6 ");
    text_error(s, step, error);
    np_text_char(s, ' ');
    np_text_u64(s, (unsigned)error);
}

/* Only remove entries installed by this service during this boot. */
struct manual6
{
    uint8_t address[16], gateway[16], prefix;
};

static int parse_manual6(struct manual6* entry, const char* address, const char* gateway)
{
    *entry = (struct manual6){0};
    if (*address)
    {
        const char* slash = strchr(address, '/');
        uint64_t prefix;
        if (!slash || np_ipv6_parse(address, (size_t)(slash - address), entry->address)
            || np_u64_parse(slash + 1, strlen(slash + 1), 128, &prefix) || !prefix)
        {
            return -1;
        }
        entry->prefix = (uint8_t)prefix;
    }
    return *gateway ? np_ipv6_parse(gateway, strlen(gateway), entry->gateway) : 0;
}

static int load_owned6(struct manual6* old)
{
    char data[192], address[64] = "", gateway[64] = "";
    size_t size;
    if (net_read_file(OWNED6, data, sizeof(data), &size))
    {
        return errno == ENOENT ? 0 : -1;
    }
    net_config_value(data, size, "address6", 0, address, sizeof(address));
    net_config_value(data, size, "gateway6", 0, gateway, sizeof(gateway));
    if (parse_manual6(old, address, gateway))
    {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static int save_owned6(const struct manual6* entry)
{
    char data[192];
    struct np_text t;
    np_text_init(&t, data, sizeof(data));
    if (entry->prefix)
    {
        np_text_str(&t, "address6 ");
        np_text_ipv6(&t, entry->address);
        np_text_char(&t, '/');
        np_text_u64(&t, entry->prefix);
        np_text_char(&t, '\n');
    }
    if (memcmp(entry->gateway, (uint8_t[16]){0}, 16))
    {
        np_text_str(&t, "gateway6 ");
        np_text_ipv6(&t, entry->gateway);
        np_text_char(&t, '\n');
    }
    if (mkdir(NET_STATE_DIR, 0755) && errno != EEXIST)
    {
        return -1;
    }
    return net_write_file(OWNED6, data, t.size);
}

static int address6(const struct net6_snapshot* dump, const struct manual6* entry)
{
    for (size_t i = 0; i < dump->count; ++i)
    {
        const struct net6_record* a = &dump->records[i];
        if (entry->prefix && entry->prefix == a->prefix && !memcmp(entry->address, a->address, 16))
        {
            return a->flags;
        }
    }
    return -1;
}

static int gateway6(const struct net6_snapshot* dump, const struct manual6* entry)
{
    for (size_t i = 0; i < dump->count; ++i)
    {
        const struct net6_record* r = &dump->records[i];
        if (!r->prefix && r->protocol == 3 && r->metric == DEFAULT_METRIC6 && !memcmp(entry->gateway, r->via, 16)
            && memcmp(entry->gateway, (uint8_t[16]){0}, 16))
        {
            return 1;
        }
    }
    return 0;
}

static int set_address6(unsigned index, const struct manual6* entry, int add)
{
    struct address_request6 request = {.prefix = entry->prefix, .index = index};
    memcpy(request.address, entry->address, 16);
    return change6(add ? SIOCSIFADDR : SIOCDIFADDR, &request);
}

static int set_route6(unsigned index, const struct manual6* entry, int add)
{
    struct route_request6 request = {.metric = DEFAULT_METRIC6, .flags = 3, .index = index};
    memcpy(request.gateway, entry->gateway, 16);
    return change6(add ? SIOCADDRT : SIOCDELRT, &request);
}

/* Record ownership before adding so a restart between requests can finish the change. */
static int install6(unsigned index, struct manual6* owned, const struct manual6* want, int route, const char** step)
{
    struct manual6 next = *owned;
    if (route)
    {
        memcpy(next.gateway, want->gateway, 16);
    }
    else
    {
        memcpy(next.address, want->address, 16);
        next.prefix = want->prefix;
    }
    *step = "owned6";
    if (save_owned6(&next))
    {
        return -1;
    }
    *step = route ? "SIOCADDRT" : "SIOCSIFADDR";
    if (route ? set_route6(index, want, 1) : set_address6(index, want, 1))
    {
        int error = errno;
        save_owned6(owned);
        errno = error;
        return -1;
    }
    *owned = next;
    return 0;
}

static const char* reconcile6(unsigned index, const struct manual6* want, const char** step)
{
    struct manual6 old = {0};
    *step = "owned6";
    if (load_owned6(&old))
    {
        return NULL;
    }
    if (!memcmp(&old, &(struct manual6){0}, sizeof(old)) && !memcmp(&old, want, sizeof(old)))
    {
        return "none";
    }
    struct net6_snapshot addresses, routes;
    *step = "dump";
    if (net_dump6(NET6_ADDR_ALL, index, &addresses) || net_dump6(NET6_ROUTE, index, &routes))
    {
        return NULL;
    }
    int replace = old.prefix != want->prefix || memcmp(old.address, want->address, 16);
    int flags = address6(&addresses, want);
    int ready = !want->prefix || (flags >= 0 && !(flags & (TENTATIVE | DAD_FAILED)));
    int reroute = memcmp(old.gateway, want->gateway, 16);
    int routed = gateway6(&routes, want);
    /* A matching advertisement or administrator entry does not belong to us. */
    if ((flags >= 0 && (replace || !(flags & PERMANENT))) || (reroute && routed))
    {
        *step = "ownership";
        errno = EEXIST;
        return NULL;
    }

    struct manual6 owned = old;
    if (reroute || !ready)
    {
        *step = "SIOCDELRT";
        if (gateway6(&routes, &old) && set_route6(index, &old, 0) && errno != ESRCH)
        {
            return NULL;
        }
        memset(owned.gateway, 0, 16);
        routed = 0;
    }
    if (replace)
    {
        int previous = address6(&addresses, &old);
        *step = "SIOCDIFADDR";
        if (previous >= 0 && (previous & PERMANENT) && set_address6(index, &old, 0) && errno != EADDRNOTAVAIL)
        {
            return NULL;
        }
        memset(owned.address, 0, 16);
        owned.prefix = 0;
    }
    *step = "owned6";
    if (memcmp(&owned, &old, sizeof(old)) && save_owned6(&owned))
    {
        return NULL;
    }
    if (want->prefix && flags < 0)
    {
        if (install6(index, &owned, want, 0, step))
        {
            return NULL;
        }
        *step = "dump";
        if (net_dump6(NET6_ADDR_ALL, index, &addresses))
        {
            return NULL;
        }
        flags = address6(&addresses, want);
    }
    if (want->prefix && (flags < 0 || (flags & (DAD_FAILED | TENTATIVE))))
    {
        return flags >= 0 && (flags & DAD_FAILED) ? "duplicate" : "pending";
    }
    if (!routed && memcmp(want->gateway, (uint8_t[16]){0}, 16))
    {
        if (install6(index, &owned, want, 1, step))
        {
            return NULL;
        }
        *step = "dump";
        if (net_dump6(NET6_ROUTE, index, &routes))
        {
            return NULL;
        }
        if (!gateway6(&routes, want))
        {
            return "pending";
        }
    }
    return !memcmp(want, &(struct manual6){0}, sizeof(old)) ? "none" : "applied";
}

static void manual_state6(const struct config* config, unsigned index, struct np_text* s, int off)
{
    struct manual6 want = {0};
    const char* step = "policy";
    const char* status;
    if (!off && parse_manual6(&want, config->address6, config->gateway6))
    {
        error6(s, step, EINVAL);
        return;
    }
    status = reconcile6(index, &want, &step);
    if (!status)
    {
        int error = errno;
        status = error == ENOTTY || error == EOPNOTSUPP || error == ENOSYS || error == EAFNOSUPPORT ? "unsupported"
                                                                                                    : "failed";
        error6(s, step, error);
    }
    if (strcmp(status, "none"))
    {
        np_text_str(s, "\nmanual6 ");
        np_text_str(s, status);
    }
}

static void apply_policy6(const struct config* config, unsigned index, struct np_text* s)
{
    if (!config->watch_policy || !index || strcmp(config->interface, "eth0"))
    {
        return;
    }
    int off = !strcmp(config->ipv6, "off");
    char disabled = 0, ra = 0, privacy = 0;
    if (read_switch6(CONF6 "disable_ipv6", &disabled))
    {
        int error = errno;
        if (error == ENOENT || error == ENOTDIR || error == ENOSYS)
        {
            np_text_str(s, "\ncontrols6 unsupported");
            if (config->address6[0] || config->gateway6[0])
            {
                np_text_str(s, "\nmanual6 unsupported");
            }
        }
        else
        {
            error6(s, "disable_ipv6", error);
        }
        return;
    }
    if (off && disabled == '0')
    {
        /* Disabling hides the entries from dumps and prevents opening IPv6 sockets. */
        manual_state6(config, index, s, 1);
    }
    if (switch6(CONF6 "disable_ipv6", off ? '1' : '0', &disabled))
    {
        error6(s, "disable_ipv6", errno);
        np_text_str(s, disabled == '1' ? "\nipv6 off" : "\nipv6 on");
        return;
    }
    np_text_str(s, "\nipv6 ");
    np_text_str(s, config->ipv6);
    if (switch6(CONF6 "accept_ra", off ? '0' : '1', &ra))
    {
        error6(s, "accept_ra", errno);
    }
    if (switch6(CONF6 "use_tempaddr", !off && config->temporary ? '2' : '0', &privacy))
    {
        error6(s, "use_tempaddr", errno);
    }
    if (privacy)
    {
        np_text_str(s, privacy == '1' || privacy == '2' ? "\ntemporary yes" : "\ntemporary no");
    }
    if (!off)
    {
        manual_state6(config, index, s, 0);
    }
}
#endif
