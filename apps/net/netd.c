/* netd: DHCPv4, network policy and IPv6 router state.
 *
 *   netd [-1] [-n RENEWALS] [-c CONFIG]
 *
 * netd reads /etc/netd.conf and /etc/net.user, runs DHCP when `dhcp yes`, and otherwise (or
 * when no lease is obtained) falls back to the static configuration. It
 * applies the result to the kernel interface through the Linux interface
 * ioctls (netcfg.h: address and prefix, then the default route) and
 * publishes it in /run/netd/state (read by ip and sntp) and
 * /run/netd/lease.conf. The resolver link can also select manual DNS.
 * -1 configures once and exits; otherwise netd stays to renew the
 * lease at T1 (unicast) and T2 (broadcast), deconfigures an expired or
 * refused lease (falling back to the static configuration) and retries DHCP
 * every dhcp-retry-s, sooner at first while it has no address at all: a
 * machine without a network is no reason to exit and be started again.
 * -n exits after that many renewals (a test hook).
 *
 * An unplugged cable changes nothing but the state's link line. When it is
 * back, a held lease is confirmed and a missing one acquired at once.
 *
 * The DHCP transport is a UDP socket bound to 0.0.0.0:68 with SO_BROADCAST
 * (root only: port 68 is privileged); while the interface has no address its
 * datagrams leave from 0.0.0.0, and the client asks for broadcast replies
 * (the BROADCAST flag). netd reports the exact errors when the kernel refuses
 * any of it (kernels before module ABI 84 did). */
#include "../lib/startup.h"
#include "net.h"
#include "netcfg.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char program[] = "netd";

/* The first pause without any address; it doubles up to dhcp-retry-s. */
enum
{
    RETRY_FIRST_S = 5
};

struct config
{
    char interface[16];
    int dhcp, fallback_static, have_hwaddr;
    char ipv6[8], address6[64], gateway6[64];
    int temporary, manual_dns;
    ino_t policy;
    int watch_policy;
    unsigned dhcp_attempts, dhcp_timeout_ms, dhcp_retry_s;
    uint8_t hwaddr[6];
    uint8_t address[4], gateway[4];
    unsigned prefix;
    int have_address, have_gateway;
    struct np_address nameservers[NP_NAMESERVERS_MAX], ntp[NP_DHCP_LIST_MAX];
    size_t nameserver_count, ntp_count;
    char domain[NP_DHCP_DOMAIN_MAX + 1];
};

struct outcome
{
    const char* method;     /* "dhcp", "static" or "none" */
    char dhcp[160];         /* DHCP result text for the state file */
    int applied;            /* the kernel runs this address */
    const char* apply_step; /* the interface request that failed */
    int apply_error;
    uint8_t address[4], gateway[4];
    unsigned prefix;
    int have_gateway;
    struct np_dhcp_route routes[NP_DHCP_ROUTES_MAX];
    size_t route_count;
    uint32_t bad_routes; /* bit per route the kernel refused */
    int bad_gateway;
    int down;
    struct np_address nameservers[NP_NAMESERVERS_MAX], ntp[NP_DHCP_LIST_MAX];
    size_t nameserver_count, ntp_count;
    char domain[NP_DHCP_DOMAIN_MAX + 1];
    uint32_t lease_s;
    uint8_t server[4];
};

static uint8_t mac[6];
static const char* mac_source = "none";
static struct netcfg_view kernel_view;
static int kernel_error;
static int carrier = 1, replugged; /* replugged: the cable came back and nobody has reacted yet */

static void fail_line(const char* what, const char* value)
{
    struct net_line line;
    net_line_begin(&line, program);
    np_text_str(&line.text, what);
    np_text_str(&line.text, value);
    net_line_end(&line, 2);
}

static int yes(const char* value)
{
    return !strcmp(value, "yes") || !strcmp(value, "on") || !strcmp(value, "1");
}

static uint32_t ipv4_value(const uint8_t ip[4])
{
    return (uint32_t)ip[0] << 24 | (uint32_t)ip[1] << 16 | (uint32_t)ip[2] << 8 | ip[3];
}

static int valid_host(const uint8_t ip[4], unsigned prefix)
{
    uint32_t mask = ~np_ipv4_mask(prefix);
    uint32_t host = ipv4_value(ip) & mask;
    return prefix >= 31 || (host && host != mask);
}

/* Settings supplies six optional literals as individual arguments. */
static int valid_value(unsigned field, const char* value)
{
    size_t size = strlen(value);
    if (!size)
    {
        return 1;
    }
    if (size >= 64)
    {
        return 0;
    }
    uint8_t ip[16];
    if (field < 3)
    {
        unsigned prefix;
        if (field == 0 ? np_ipv4_prefix_parse(value, size, ip, &prefix) < 0 || !prefix
                       : np_ipv4_parse(value, size, ip) < 0)
        {
            return 0;
        }
        if (!ip[0] || ip[0] >= 224 || (ip[0] == 127 && field != 2))
        {
            return 0;
        }
        return field != 0 || valid_host(ip, prefix);
    }
    if (field == 3)
    {
        const char* slash = strchr(value, '/');
        uint64_t bits;
        if (!slash || np_u64_parse(slash + 1, strlen(slash + 1), 128, &bits) < 0 || !bits)
        {
            return 0;
        }
        size = (size_t)(slash - value);
    }
    return !np_ipv6_parse(value, size, ip) && ip[0] != 255 && memcmp(ip, (uint8_t[16]){0}, 16)
           && (field == 5 || memcmp(ip, (uint8_t[16]){[15] = 1}, 16));
}

static int policy_text(struct np_text* text, char* const* args)
{
    static const char* const keys[] = {"address", "gateway", "dns4", "address6", "gateway6", "dns6"};
    if ((strcmp(args[0], "auto") && strcmp(args[0], "on") && strcmp(args[0], "off"))
        || (strcmp(args[1], "yes") && strcmp(args[1], "no")) || (!*args[2] && *args[3]))
    {
        return -1;
    }
    np_text_str(text, "ipv6 ");
    np_text_str(text, args[0]);
    np_text_str(text, "\ntemporary ");
    np_text_str(text, args[1]);
    np_text_char(text, '\n');
    for (unsigned i = 0; i < 6; i++)
    {
        const char* value = args[i + 2];
        if (!valid_value(i, value))
        {
            return -1;
        }
        if (!*value)
        {
            continue;
        }
        np_text_str(text, keys[i]);
        np_text_char(text, ' ');
        np_text_str(text, value);
        np_text_char(text, '\n');
    }
    if (*args[3])
    {
        uint8_t address[4], gateway[4];
        unsigned prefix;
        np_ipv4_prefix_parse(args[2], strlen(args[2]), address, &prefix);
        np_ipv4_parse(args[3], strlen(args[3]), gateway);
        if (!memcmp(address, gateway, 4) || !valid_host(gateway, prefix)
            || ((ipv4_value(address) ^ ipv4_value(gateway)) & np_ipv4_mask(prefix)))
        {
            return -1;
        }
    }
    return text->overflow ? -1 : 0;
}

/* The marker must not return after a power cut: it holds netd although the policy is saved. */
static int online(void)
{
    if (unlink("/etc/okgui/offline"))
    {
        return errno != ENOENT;
    }
    int dir = open("/etc/okgui", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int failed = dir < 0 || fsync(dir);
    if (dir >= 0)
    {
        close(dir);
    }
    return failed;
}

static int save_policy(char* const* args)
{
    char data[512], tmp[] = "/etc/.nXXXXXX";
    struct np_text text;
    np_text_init(&text, data, sizeof(data));
    if (geteuid() != 0)
    {
        return 1;
    }
    if (policy_text(&text, args))
    {
        return 2;
    }
    int dir = open("/etc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
    {
        return 1;
    }
    int fd = mkstemp(tmp);
    int failed = 1;
    if (fd >= 0)
    {
        failed = write(fd, data, text.size) != (ssize_t)text.size || fchmod(fd, 0644) || fsync(fd);
        if (close(fd) || failed || rename(tmp, NET_POLICY_PATH))
        {
            unlink(tmp);
            failed = 1;
        }
        else
        {
            failed = fsync(dir) || online();
        }
    }
    close(dir);
    return failed;
}

static int load_policy(struct config* config)
{
    char data[512], value[64];
    struct stat info;
    size_t size;
    config->watch_policy = 1;
    if (stat(NET_POLICY_PATH, &info))
    {
        return errno == ENOENT ? 0 : -1;
    }
    config->policy = info.st_ino;
    if (net_read_file(NET_POLICY_PATH, data, sizeof(data), &size))
    {
        return -1;
    }
    const char* keys[] = {"address", "gateway", "dns4", "address6", "gateway6", "dns6"};
    if (!net_config_value(data, size, "ipv6", 0, config->ipv6, sizeof(config->ipv6))
        || (strcmp(config->ipv6, "auto") && strcmp(config->ipv6, "on") && strcmp(config->ipv6, "off")))
    {
        return -1;
    }
    config->temporary = net_config_value(data, size, "temporary", 0, value, sizeof(value)) && yes(value);
    for (unsigned i = 0; i < 6; i++)
    {
        if (!net_config_value(data, size, keys[i], 0, value, sizeof(value)))
        {
            continue;
        }
        if (!valid_value(i, value))
        {
            return -1;
        }
        switch (i)
        {
            case 0:
                config->dhcp = 0;
                config->fallback_static = config->have_address = 1;
                config->have_gateway = 0;
                np_ipv4_prefix_parse(value, strlen(value), config->address, &config->prefix);
                break;
            case 1:
                config->have_gateway = 1;
                np_ipv4_parse(value, strlen(value), config->gateway);
                break;
            case 3:
                strcpy(config->address6, value);
                break;
            case 4:
                strcpy(config->gateway6, value);
                break;
            default:
                if (!config->manual_dns)
                {
                    config->nameserver_count = 0;
                }
                config->manual_dns = 1;
                net_address_parse(value, &config->nameservers[config->nameserver_count++]);
        }
    }
    return 0;
}

static int load_config(const char* path, struct config* config, struct config* boot)
{
    static char text[NET_FILE_MAX];
    char value[128];
    size_t size;
    memset(config, 0, sizeof(*config));
    memcpy(config->interface, "eth0", 5);
    strcpy(config->ipv6, "auto");
    config->dhcp = 1;
    config->fallback_static = 1;
    config->dhcp_attempts = 3;
    config->dhcp_timeout_ms = 2000;
    config->dhcp_retry_s = 300;
    if (net_read_file(path, text, sizeof(text), &size) < 0)
    {
        fail_line("cannot read configuration ", path);
        return -1;
    }
    uint64_t number;
    if (net_config_value(text, size, "interface", 0, value, sizeof(value)) && strlen(value) < sizeof(config->interface))
    {
        memcpy(config->interface, value, strlen(value) + 1);
    }
    if (net_config_value(text, size, "dhcp", 0, value, sizeof(value)))
    {
        config->dhcp = yes(value);
    }
    if (net_config_value(text, size, "fallback", 0, value, sizeof(value)))
    {
        config->fallback_static = !strcmp(value, "static");
    }
    if (net_config_value(text, size, "dhcp-attempts", 0, value, sizeof(value))
        && np_u64_parse(value, strlen(value), 16, &number) == 0 && number)
    {
        config->dhcp_attempts = (unsigned)number;
    }
    if (net_config_value(text, size, "dhcp-timeout-ms", 0, value, sizeof(value))
        && np_u64_parse(value, strlen(value), 64000, &number) == 0 && number >= 100)
    {
        config->dhcp_timeout_ms = (unsigned)number;
    }
    if (net_config_value(text, size, "dhcp-retry-s", 0, value, sizeof(value))
        && np_u64_parse(value, strlen(value), 86400, &number) == 0 && number)
    {
        config->dhcp_retry_s = (unsigned)number;
    }
    if (net_config_value(text, size, "hwaddr", 0, value, sizeof(value)))
    {
        if (np_mac_parse(value, strlen(value), config->hwaddr) < 0)
        {
            fail_line("invalid hwaddr ", value);
            return -1;
        }
        config->have_hwaddr = 1;
    }
    if (net_config_value(text, size, "address", 0, value, sizeof(value)))
    {
        if (np_ipv4_prefix_parse(value, strlen(value), config->address, &config->prefix) < 0 || !config->prefix
            || config->prefix > 30)
        {
            fail_line("invalid address ", value);
            return -1;
        }
        config->have_address = 1;
    }
    if (net_config_value(text, size, "gateway", 0, value, sizeof(value)))
    {
        if (np_ipv4_parse(value, strlen(value), config->gateway) < 0)
        {
            fail_line("invalid gateway ", value);
            return -1;
        }
        config->have_gateway = 1;
    }
    for (size_t i = 0; i < NP_NAMESERVERS_MAX; ++i)
    {
        if (!net_config_value(text, size, "nameserver", i, value, sizeof(value)))
        {
            break;
        }
        if (net_address_parse(value, &config->nameservers[config->nameserver_count]) < 0)
        {
            fail_line("invalid nameserver ", value);
            return -1;
        }
        ++config->nameserver_count;
    }
    for (size_t i = 0; i < NP_DHCP_LIST_MAX; ++i)
    {
        if (!net_config_value(text, size, "ntp", i, value, sizeof(value)))
        {
            break;
        }
        if (net_address_parse(value, &config->ntp[config->ntp_count]) < 0)
        {
            fail_line("invalid ntp ", value);
            return -1;
        }
        ++config->ntp_count;
    }
    if (net_config_value(text, size, "domain", 0, value, sizeof(value)) && strlen(value) <= NP_DHCP_DOMAIN_MAX)
    {
        memcpy(config->domain, value, strlen(value) + 1);
    }
    struct config image = *config;
    if (!strcmp(path, NET_CONFIG_PATH) && load_policy(config) < 0)
    {
        /* No network at all would be worse, and Settings can save a new one. */
        fail_line("ignoring the invalid network policy ", NET_POLICY_PATH);
        image.watch_policy = 1;
        image.policy = config->policy;
        *config = image;
    }
    if (!config->dhcp && !config->have_address)
    {
        fail_line("configuration has neither dhcp nor an address: ", path);
        return -1;
    }
    /* A temporary IPv4 change keeps saved IPv6 and DNS, but uses the image fallback. */
    *boot = *config;
    boot->fallback_static = image.fallback_static;
    boot->have_address = image.have_address;
    boot->have_gateway = image.have_gateway;
    boot->prefix = image.prefix;
    memcpy(boot->address, image.address, sizeof(image.address));
    memcpy(boot->gateway, image.gateway, sizeof(image.gateway));
    return 0;
}

/* The hardware address: configured, the kernel's (SIOCGIFHWADDR), or
 * recovered from the modified EUI-64 interface identifier of the kernel's
 * IPv6 link-local address (RFC 4291 appendix A). */
static void find_hwaddr(const struct config* config)
{
    if (config->have_hwaddr)
    {
        memcpy(mac, config->hwaddr, 6);
        mac_source = "config";
        return;
    }
    if (!kernel_error && kernel_view.have_mac)
    {
        memcpy(mac, kernel_view.mac, 6);
        mac_source = "kernel";
        return;
    }
    struct np_address router = {6, {0xfe, 0x80, [15] = 1}}, source;
    if (net_source_address(&router, &source) == 0 && source.family == 6 && source.bytes[0] == 0xfe
        && (source.bytes[1] & 0xc0) == 0x80 && source.bytes[11] == 0xff && source.bytes[12] == 0xfe)
    {
        mac[0] = source.bytes[8] ^ 2;
        mac[1] = source.bytes[9];
        mac[2] = source.bytes[10];
        mac[3] = source.bytes[13];
        mac[4] = source.bytes[14];
        mac[5] = source.bytes[15];
        mac_source = "ipv6-eui64";
        return;
    }
    /* No link-local address: a stable locally administered identifier. */
    uint32_t r = net_random32();
    uint8_t fallback[6] = {0x02, 0x4f, (uint8_t)(r >> 24), (uint8_t)(r >> 16), (uint8_t)(r >> 8), (uint8_t)r};
    memcpy(mac, fallback, 6);
    mac_source = "random";
}

/* The kernel's view of the interface (the socket also brings the link up). */
static void probe_kernel(const struct config* config)
{
    kernel_error = netcfg_read(config->interface, &kernel_view) < 0 ? errno : 0;
    if (!kernel_error && kernel_view.up && kernel_view.running != carrier)
    {
        carrier = kernel_view.running;
        replugged = carrier;
        net_print(1, program, carrier ? "link: cable connected" : "link: cable unplugged");
    }
}

static int take_replugged(void)
{
    int taken = replugged;
    replugged = 0;
    return taken;
}

static int kernel_runs(const struct outcome* result)
{
    return !kernel_error && kernel_view.have_address && !memcmp(kernel_view.address, result->address, 4)
           && kernel_view.prefix == result->prefix;
}

/* One bad route from the server must not cost the address. */
static int refused(const char* what, const uint8_t ip[4])
{
    int error = errno;
    if (error == ENODEV || error == ENETDOWN)
    {
        return 0;
    }
    struct net_line line;
    net_line_begin(&line, program);
    np_text_str(&line.text, "ignoring ");
    np_text_str(&line.text, what);
    np_text_char(&line.text, ' ');
    np_text_ipv4(&line.text, ip);
    np_text_str(&line.text, ": ");
    np_text_str(&line.text, net_errno_name(error));
    net_line_end(&line, 2);
    return 1;
}

/* Install direct routes before gateways. The connected subnet belongs to the kernel. */
static int classless_routes(const struct config* config, struct outcome* result, int add)
{
    for (int pass = 0; pass < 2; pass++)
    {
        for (size_t i = 0; i < result->route_count; i++)
        {
            const struct np_dhcp_route* r = &result->routes[i];
            int direct = !memcmp(r->gateway, (uint8_t[4]){0}, 4);
            if (direct != (pass != add))
            {
                continue;
            }
            if (direct && r->prefix == result->prefix)
            {
                unsigned bit = 0;
                while (bit < r->prefix && !((r->destination[bit / 8] ^ result->address[bit / 8]) & (128u >> (bit % 8))))
                {
                    ++bit;
                }
                if (bit == r->prefix)
                {
                    continue;
                }
            }
            if (netcfg_route(add, r->destination, r->prefix, direct ? NULL : r->gateway, 0, config->interface) < 0
                && errno != (add ? EEXIST : ESRCH))
            {
                if (!add || !refused("route", r->destination))
                {
                    return -1;
                }
                result->bad_routes |= 1u << i;
            }
        }
    }
    return 0;
}

/* Applies an outcome: the interface up, its address and prefix (the kernel
 * flushes the IPv4 routes when either changes, as Linux does), then the
 * default route. Returns 0 when the kernel runs the address. */
static int apply(const struct config* config, struct outcome* result, struct outcome* previous)
{
    static const uint8_t any[4];
    const char* step = "SIOCSIFFLAGS";
    result->apply_step = NULL;
    result->apply_error = 0;
    result->bad_routes = 0;
    result->bad_gateway = 0;
    probe_kernel(config);
    if (kernel_error)
    {
        step = "SIOCGIFFLAGS";
        errno = kernel_error;
        goto failed;
    }
    if (!kernel_view.up)
    {
        errno = ENETDOWN;
        goto failed;
    }
    if (!kernel_runs(result) && netcfg_set_address(config->interface, result->address, result->prefix, &step) < 0)
    {
        goto failed;
    }
    if (previous && kernel_runs(previous) && kernel_runs(result)
        && (previous->route_count != result->route_count
            || memcmp(previous->routes, result->routes, sizeof(result->routes))))
    {
        step = "SIOCDELRT";
        if (classless_routes(config, previous, 0))
        {
            goto failed;
        }
    }
    /* Changing only the router leaves the old default route in place. */
    if (previous && previous->have_gateway && kernel_runs(previous) && kernel_runs(result)
        && (!result->have_gateway || memcmp(previous->gateway, result->gateway, 4)))
    {
        step = "SIOCDELRT";
        if (netcfg_route(0, any, 0, previous->gateway, 0, NULL) < 0 && errno != ESRCH)
        {
            goto failed;
        }
    }
    step = "SIOCADDRT";
    if (classless_routes(config, result, 1))
    {
        goto failed;
    }
    /* A /32 lease has no subnet to hold its router. */
    if (result->have_gateway
        && ((result->prefix == 32 && netcfg_route(1, result->gateway, 32, NULL, 0, config->interface) < 0
             && errno != EEXIST)
            || (netcfg_route(1, any, 0, result->gateway, 0, NULL) < 0 && errno != EEXIST)))
    {
        if (!refused("router", result->gateway))
        {
            goto failed;
        }
        result->bad_gateway = 1;
    }
    probe_kernel(config);
    result->applied = kernel_runs(result);
    return result->applied ? 0 : -1;
failed:
    result->apply_step = step;
    result->apply_error = errno;
    probe_kernel(config);
    result->applied = 0;
    return -1;
}

/* An expired or refused lease is no longer used (RFC 2131 section 4.4.5). */
static void deconfigure(const struct config* config)
{
    if (netcfg_clear_address(config->interface) < 0)
    {
        struct net_line line;
        net_line_begin(&line, program);
        np_text_str(&line.text, "cannot remove the address: ");
        np_text_str(&line.text, net_errno_name(errno));
        net_line_end(&line, 2);
    }
    probe_kernel(config);
}

/* ---- DHCP transport ---------------------------------------------------------- */

struct transport
{
    int fd;
    int option_error, bind_error, send_error;
};

static int send_dhcp(struct transport* t, const struct np_dhcp_output* out)
{
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(NP_DHCP_SERVER_PORT);
    memcpy(&to.sin_addr, out->destination, 4);
    if (sendto(t->fd, out->bytes, out->size, 0, (struct sockaddr*)&to, sizeof(to)) < 0)
    {
        t->send_error = errno;
        return -1;
    }
    return 0;
}

/* The client transport: UDP bound to 0.0.0.0:68 with SO_BROADCAST. When the
 * bind is refused, one DISCOVER is still offered to 255.255.255.255:67 from
 * the unbound socket so that the report names every refusal. */
static int open_transport(struct transport* t)
{
    t->option_error = t->bind_error = t->send_error = 0;
    t->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (t->fd < 0)
    {
        t->bind_error = errno;
        return -1;
    }
    /* Kernel UDP calls never sleep: blocking sendto/recvfrom are EOPNOTSUPP. */
    if (net_set_nonblocking(t->fd) < 0)
    {
        t->bind_error = errno;
        close(t->fd);
        t->fd = -1;
        return -1;
    }
    int one = 1;
    if (setsockopt(t->fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) < 0)
    {
        t->option_error = errno;
    }
    struct sockaddr_in any;
    memset(&any, 0, sizeof(any));
    any.sin_family = AF_INET;
    any.sin_port = htons(NP_DHCP_CLIENT_PORT);
    if (bind(t->fd, (struct sockaddr*)&any, sizeof(any)) < 0)
    {
        t->bind_error = errno;
        struct np_dhcp_client probe;
        struct np_dhcp_output out;
        np_dhcp_client_init(&probe, mac, net_random32(), net_now_ms());
        if (np_dhcp_client_poll(&probe, net_now_ms(), &out) == NP_DHCP_EVENT_SEND)
        {
            send_dhcp(t, &out);
        }
        close(t->fd);
        t->fd = -1;
        return -1;
    }
    return 0;
}

static void text_error(struct np_text* text, const char* what, int error)
{
    np_text_str(text, what);
    np_text_char(text, '=');
    np_text_str(text, net_errno_name(error));
}

static int dhcp_timeout(const struct np_dhcp_client* client)
{
    if (!client)
    {
        return -1;
    }
    /* A failed sample must not turn uptime into a relative timeout. */
    uint64_t now;
    uint64_t wait = net_clock_ms(&now) < 0 ? 50 : np_dhcp_client_wait_ms(client, now);
    return wait > INT32_MAX ? INT32_MAX : (int)wait;
}

static int listener = -1, routes = -1, files = -1;
static uint64_t next_check, next_snapshot;

enum
{
    PROBE_MS = 1000,
    SNAPSHOT_MS = 5000
};

/* The musl sysroot has no linux/rtnetlink.h. Subscribe to link, address
 * and route changes in both families. A dump-only socket is insufficient. */
static int watch_routes(void)
{
    const uint32_t groups = 1u | 0x10u | 0x40u | 0x100u | 0x400u;

    struct
    {
        uint16_t family, pad;
        uint32_t pid, groups;
    } address = {AF_NETLINK, 0, 0, groups};

    socklen_t size = sizeof(address);
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd >= 0)
    {
        int bound = !bind(fd, (struct sockaddr*)&address, size);
        address.groups = 0;
        if (bound && !getsockname(fd, (struct sockaddr*)&address, &size) && size == sizeof(address)
            && address.family == AF_NETLINK && (address.groups & groups) == groups)
        {
            return fd;
        }
        close(fd);
    }
    return -1;
}

/* Watch the parents before reading the policy and enrollment markers.
 * Replacements by rename must not leave a watch on the old inode. */
static int watch_files(int setup)
{
    unsigned mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF | IN_DELETE_SELF | IN_ONLYDIR;
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd >= 0
        && (inotify_add_watch(fd, "/etc", mask) < 0 || (setup && inotify_add_watch(fd, "/etc/okgui", mask) < 0)))
    {
        close(fd);
        return -1;
    }
    return fd;
}

/* Notifications are hints only. One batch invalidates both snapshots.
 * Limit work per turn so DHCP and control deadlines still get service. */
static void invalidate(int* fd, short events)
{
    if (!events)
    {
        return;
    }
    next_check = next_snapshot = 0;
    if (!(events & (POLLERR | POLLHUP | POLLNVAL)))
    {
        _Alignas(struct inotify_event) char buf[4096];
        ssize_t n = fd == &files ? read(*fd, buf, sizeof(buf)) : recv(*fd, buf, sizeof(buf), 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == ENOBUFS))
        {
            return;
        }
        if (n > 0 && fd == &routes)
        {
            return;
        }
        for (size_t pos = 0; n > 0 && pos + sizeof(struct inotify_event) <= (size_t)n;)
        {
            const struct inotify_event* e = (const void*)(buf + pos);
            if (e->mask & (IN_MOVE_SELF | IN_DELETE_SELF | IN_IGNORED | IN_UNMOUNT | IN_Q_OVERFLOW)
                || e->len % _Alignof(struct inotify_event) || e->len > (size_t)n - pos - sizeof(*e))
            {
                break;
            }
            pos += sizeof(*e) + e->len;
            if (pos == (size_t)n)
            {
                return;
            }
        }
    }
    close(*fd);
    *fd = -1;
}

static int wait_dhcp(int fd, const struct np_dhcp_client* client, int limit)
{
    struct pollfd entries[] = {{fd, POLLIN, 0}, {listener, POLLIN, 0}, {routes, POLLIN, 0}, {files, POLLIN, 0}};
    int timeout = dhcp_timeout(client);
    if (limit >= 0 && (timeout < 0 || timeout > limit))
    {
        timeout = limit;
    }
    nfds_t count = files >= 0 ? 4 : routes >= 0 ? 3 : listener >= 0 ? 2 : client ? 1 : 0;
    int result = poll(entries, count, timeout);
    if (result >= 0)
    {
        invalidate(&routes, entries[2].revents);
        invalidate(&files, entries[3].revents);
        if (entries[1].revents & POLLIN)
        {
            return 2;
        }
        if (entries[0].revents & (POLLERR | POLLHUP | POLLNVAL))
        {
            errno = EIO;
            return -1;
        }
        return entries[2].revents || entries[3].revents ? !!(entries[0].revents & POLLIN) : result;
    }
    if (errno == EINTR)
    {
        return 0;
    }
    if (errno != ENOMEM && errno != EAGAIN)
    {
        return -1;
    }
    /* Poll allocation can fail even for a timer-only wait. */
    int delay = timeout < 0 || timeout > 50 ? 50 : timeout;
    int remaining = dhcp_timeout(client);
    if (remaining >= 0 && remaining < delay)
    {
        delay = remaining;
    }
    if (delay)
    {
        struct timespec pause = {.tv_nsec = delay * 1000000L};
        if (nanosleep(&pause, NULL) < 0 && errno != EINTR)
        {
            return -1;
        }
    }
    /* A queued reply cannot wake us while poll objects are exhausted. */
    return client != NULL;
}

static int usable_router(const uint8_t ip[4], const struct np_dhcp_lease* lease)
{
    return ip[0] && ip[0] != 127 && ip[0] < 224 && memcmp(ip, lease->address, 4);
}

static void use_lease(const struct np_dhcp_lease* lease, struct outcome* result)
{
    struct np_text text;
    memset(result, 0, sizeof(*result));
    np_text_init(&text, result->dhcp, sizeof(result->dhcp));
    np_text_str(&text, "bound server ");
    np_text_ipv4(&text, lease->server);
    np_text_str(&text, " lease ");
    np_text_u64(&text, lease->lease_s);
    result->method = "dhcp";
    memcpy(result->address, lease->address, 4);
    result->prefix = lease->prefix;
    for (size_t i = 0; i < lease->router_count && !result->have_gateway; i++)
    {
        result->have_gateway = usable_router(lease->routers[i], lease);
        memcpy(result->gateway, lease->routers[i], 4);
    }
    for (size_t i = 0; i < lease->route_count; i++)
    {
        const struct np_dhcp_route* route = &lease->routes[i];
        if (!route->prefix && usable_router(route->gateway, lease) && !result->have_gateway)
        {
            result->have_gateway = 1;
            memcpy(result->gateway, route->gateway, 4);
        }
        else
        {
            result->routes[result->route_count++] = *route;
        }
    }
    for (size_t i = 0; i < lease->dns_count && i < NP_NAMESERVERS_MAX; ++i)
    {
        result->nameservers[i].family = 4;
        memcpy(result->nameservers[i].bytes, lease->dns[i], 4);
        result->nameserver_count = i + 1;
    }
    for (size_t i = 0; i < lease->ntp_count; ++i)
    {
        result->ntp[i].family = 4;
        memcpy(result->ntp[i].bytes, lease->ntp[i], 4);
        result->ntp_count = i + 1;
    }
    memcpy(result->domain, lease->domain, sizeof(result->domain));
    result->lease_s = lease->lease_s;
    memcpy(result->server, lease->server, 4);
}

static int reconfigure(const struct config* boot, struct config* config);

static void publish_at(const struct config*, const struct outcome*, uint64_t);

static int check_interval(const struct config* config)
{
    return routes < 0 || (config->watch_policy && files < 0) ? PROBE_MS : SNAPSHOT_MS;
}

static int check_wait(void)
{
    uint64_t now;
    if (net_clock_ms(&now) < 0)
    {
        return 50;
    }
    return now >= next_check ? 0 : (int)(next_check - now);
}

static int policy_changed(const struct config* config)
{
    struct stat info;
    return config->watch_policy
           && (stat(NET_POLICY_PATH, &info) == 0 ? info.st_ino != config->policy : errno == ENOENT && config->policy);
}

static int changed(const struct config* config, const struct outcome* current, int force)
{
    uint64_t now = net_now_ms();
    if (!force && now < next_check)
    {
        return 0;
    }
    next_check = now + (unsigned)check_interval(config);
    if ((force || files < 0 || now >= next_snapshot) && policy_changed(config))
    {
        return 1;
    }
    struct netcfg_view previous = kernel_view;
    int error = kernel_error;
    probe_kernel(config);
    if ((!kernel_error
         && (!kernel_view.up || (memcmp(mac, kernel_view.mac, 6) && !config->have_hwaddr && kernel_view.have_mac)))
        || kernel_error == ENODEV || kernel_error == ENETDOWN)
    {
        return 1;
    }
    /* Keep the carrier probe cheap on dump-only kernels. Router DNS
     * lifetimes can expire even when the route table has not changed. */
    if (current && (current->applied || current->dhcp[0] || kernel_view.index)
        && (force || now >= next_snapshot || error != kernel_error || previous.index != kernel_view.index
            || previous.running != kernel_view.running || previous.have_address != kernel_view.have_address
            || previous.prefix != kernel_view.prefix || memcmp(previous.address, kernel_view.address, 4)))
    {
        publish_at(config, current, now);
    }
    /* Initial publication can precede the first scheduled check, including
     * a one-second retry for a tentative address or failed write. */
    if (next_snapshot > now && next_snapshot < next_check)
    {
        next_check = next_snapshot;
    }
    return 0;
}

static ssize_t receive_dhcp(int fd, uint8_t* bytes, size_t size)
{
    struct sockaddr_in from = {0};
    socklen_t length = sizeof(from);
    ssize_t n = recvfrom(fd, bytes, size, 0, (struct sockaddr*)&from, &length);
    if (n <= 0 || (size_t)n >= size || length < sizeof(from) || from.sin_family != AF_INET
        || from.sin_port != htons(NP_DHCP_SERVER_PORT))
    {
        return -1;
    }
    return n;
}

/* Probe after ACK. A timeout or an unexpected error never authorizes assignment. */
static int check_lease(
    const struct config* boot,
    struct config* config,
    struct np_dhcp_client* client,
    struct transport* t,
    const struct outcome* current
)
{
    uint64_t start = net_now_ms();
    uint64_t expiry = client->lease.acquired_ms + (uint64_t)client->lease.lease_s * 1000;
    for (;;)
    {
        if (changed(config, current, 1))
        {
            return -2;
        }
        uint64_t now = net_now_ms();
        if (now >= expiry || now - start >= 15000)
        {
            return -1;
        }
        if (!netcfg_probe_lease(config->interface, client->lease.address))
        {
            return 0;
        }
        if (errno == ENOTTY || errno == EOPNOTSUPP || errno == ENOSYS)
        {
            return 0;
        }
        if (errno == EADDRINUSE)
        {
            struct np_dhcp_output out;
            if (np_dhcp_decline(client, now, &out))
            {
                return -1;
            }
            if (send_dhcp(t, &out) < 0)
            {
                net_print(2, program, "dhcp: conflict, decline failed");
            }
            else
            {
                net_print(1, program, "dhcp: conflict, declined");
            }
            return 1;
        }
        if (errno != EAGAIN && errno != EINTR)
        {
            return -1;
        }
        int ready = wait_dhcp(-1, NULL, 200);
        if (ready == 2 && reconfigure(boot, config))
        {
            return 2;
        }
        if (ready < 0)
        {
            return -1;
        }
    }
}

static void begin_dhcp(const struct config* config, struct np_dhcp_client* client)
{
    np_dhcp_client_init(client, mac, net_random32(), net_now_ms());
    client->base_ms = config->dhcp_timeout_ms;
    client->max_attempts = config->dhcp_attempts;
}

/* Runs the client until BOUND, FAILED or the transport fails. */
static int run_dhcp(
    const struct config* boot,
    struct config* config,
    struct np_dhcp_client* client,
    struct transport* t,
    struct outcome* result,
    const struct outcome* current
)
{
    struct np_text text;
    np_text_init(&text, result->dhcp, sizeof(result->dhcp));
    if (open_transport(t) < 0)
    {
        np_text_str(&text, "unavailable ");
        text_error(&text, "bind-port-68", t->bind_error);
        np_text_char(&text, ' ');
        text_error(&text, "so-broadcast", t->option_error);
        np_text_char(&text, ' ');
        text_error(&text, "broadcast-send", t->send_error);
        return -1;
    }
    begin_dhcp(config, client);
    struct np_dhcp_output out;
    uint8_t datagram[NP_DHCP_MESSAGE_MAX + 64];
    enum np_dhcp_event event = NP_DHCP_EVENT_NONE;
    for (;;)
    {
        if (changed(config, current, 0))
        {
            return -2;
        }
        if (take_replugged())
        {
            begin_dhcp(config, client);
            event = NP_DHCP_EVENT_NONE;
        }
        if (event != NP_DHCP_EVENT_FAILED)
        {
            event = np_dhcp_client_poll(client, net_now_ms(), &out);
        }
        if (event == NP_DHCP_EVENT_SEND && send_dhcp(t, &out) < 0)
        {
            np_text_str(&text, "unavailable ");
            text_error(&text, "broadcast-send", t->send_error);
            return -1;
        }
        if (event == NP_DHCP_EVENT_FAILED)
        {
            np_text_str(&text, client->refused ? "refused attempts=" : "no-answer attempts=");
            np_text_u64(&text, config->dhcp_attempts);
            return -1;
        }
        int ready = wait_dhcp(t->fd, client, check_wait());
        if (ready < 0)
        {
            text_error(&text, "poll", errno);
            return -1;
        }
        if (ready == 2)
        {
            if (reconfigure(boot, config))
            {
                return 1;
            }
            continue;
        }
        if (!ready)
        {
            continue;
        }
        ssize_t got = receive_dhcp(t->fd, datagram, sizeof(datagram));
        if (got <= 0)
        {
            continue;
        }
        event = np_dhcp_client_receive(client, net_now_ms(), datagram, (size_t)got, &out);
        if (event == NP_DHCP_EVENT_SEND && send_dhcp(t, &out) < 0)
        {
            np_text_str(&text, "unavailable ");
            text_error(&text, "broadcast-send", t->send_error);
            return -1;
        }
        if (event == NP_DHCP_EVENT_BOUND)
        {
            int check = check_lease(boot, config, client, t, current);
            if (check == 2)
            {
                return 1;
            }
            if (check > 0)
            {
                continue;
            }
            if (check < 0)
            {
                np_text_str(&text, "address check failed");
                return check;
            }
            use_lease(&client->lease, result);
            return 0;
        }
    }
}

static void use_static(const struct config* config, struct outcome* result)
{
    result->method = "static";
    memcpy(result->address, config->address, 4);
    result->prefix = config->prefix;
    result->have_gateway = config->have_gateway;
    memcpy(result->gateway, config->gateway, 4);
    memcpy(result->nameservers, config->nameservers, sizeof(result->nameservers));
    result->nameserver_count = config->nameserver_count;
    memcpy(result->ntp, config->ntp, sizeof(result->ntp));
    result->ntp_count = config->ntp_count;
    memcpy(result->domain, config->domain, sizeof(result->domain));
}

/* ---- Publication ------------------------------------------------------------- */

static void kernel_text(struct np_text* text)
{
    if (kernel_error)
    {
        np_text_str(text, net_errno_name(kernel_error));
    }
    else if (!kernel_view.have_address)
    {
        np_text_str(text, "none");
    }
    else
    {
        np_text_ipv4(text, kernel_view.address);
        np_text_char(text, '/');
        np_text_u64(text, kernel_view.prefix);
    }
}

static void write_changed(const char* path, const struct np_text* text, char* previous)
{
    if (text->overflow || !strcmp(text->bytes, previous))
    {
        return;
    }
    if (!net_write_file(path, text->bytes, text->size))
    {
        strcpy(previous, text->bytes);
    }
    else
    {
        struct net_line line;
        net_line_begin(&line, program);
        np_text_str(&line.text, "cannot publish ");
        text_error(&line.text, path, errno);
        net_line_end(&line, 2);
    }
}

#include "netd6.h"

static void ipv6_state(const struct config* config, struct np_text* s, struct net6_snapshot* dns)
{
    unsigned index = (unsigned)kernel_view.index;
    struct net6_snapshot dump;
    if (kernel_error || !kernel_view.up)
    {
        return;
    }
    apply_policy6(config, index, s);
    net_dump6(NET6_ADDR, index, &dump);
    for (int link = 0; link <= 1; link++)
    {
        for (size_t i = 0; i < dump.count; i++)
        {
            const struct net6_record* a = &dump.records[i];
            if ((a->scope == 253) != link)
            {
                continue;
            }
            np_text_str(s, "\naddress6 ");
            np_text_ipv6(s, a->address);
            np_text_char(s, '/');
            np_text_u64(s, a->prefix);
            if (a->flags & 1)
            {
                np_text_str(s, "\ntemporary6 yes");
            }
            if (a->flags & 32)
            {
                np_text_str(s, "\ndeprecated6 yes");
            }
        }
    }
    net_dump6(NET6_ROUTE, index, &dump);
    for (size_t i = 0; i < dump.count; i++)
    {
        const struct net6_record* route = &dump.records[i];
        if (!route->prefix && memcmp(route->via, (uint8_t[16]){0}, 16))
        {
            np_text_str(s, "\ngateway6 ");
            np_text_ipv6(s, route->via);
        }
    }
    if (!config->manual_dns && strcmp(config->ipv6, "off"))
    {
        net_dump6(NET6_RDNSS, index, dns);
    }
}

static void publish_dns(const struct config* config, const struct outcome* result, struct np_text* s, struct np_text* r)
{
    struct net6_snapshot dns = {0};
    if (!result->down)
    {
        ipv6_state(config, s, &dns);
    }
    if (!strcmp(config->ipv6, "off") || result->down)
    {
        np_text_str(r, "# ipv6 off\n");
    }
    if (result->down)
    {
        return;
    }
    if (config->manual_dns)
    {
        np_text_str(r, "# manual dns\n");
    }
    struct np_address servers[NP_NAMESERVERS_MAX];
    size_t count = 0;
    /* Reserve one slot for each available source before filling musl's three. */
    const struct np_address* configured = config->manual_dns ? config->nameservers : result->nameservers;
    size_t total = config->manual_dns ? config->nameserver_count : result->nameserver_count;
    for (size_t i = 0; i < total || i < dns.count; i++)
    {
        for (int ra = 0; ra < 2; ra++)
        {
            struct np_address a = {.family = 6};
            if (ra)
            {
                if (i >= dns.count)
                {
                    continue;
                }
                memcpy(a.bytes, dns.records[i].address, 16);
            }
            else
            {
                if (i >= total)
                {
                    continue;
                }
                a = configured[i];
                if (a.family == 6 && !strcmp(config->ipv6, "off"))
                {
                    continue;
                }
            }
            size_t j = 0;
            while (j < count && memcmp(&servers[j], &a, sizeof(a)))
            {
                ++j;
            }
            if (j < count || count == NP_NAMESERVERS_MAX)
            {
                continue;
            }
            servers[count++] = a;
            np_text_str(s, "\nnameserver ");
            net_address_text(s, &a);
            np_text_str(r, "nameserver ");
            net_address_text(r, &a);
            np_text_str(r, ra ? " # rdnss\n" : "\n");
        }
    }
}

static void publish_at(const struct config* config, const struct outcome* result, uint64_t now)
{
    static char state[NET_FILE_MAX], resolv[1024];
    struct np_text s, r;
    np_text_init(&s, state, sizeof(state));
    np_text_str(&s, "# netd state: written by netd(8), read by ip(8) and sntp(8)\ninterface ");
    np_text_str(&s, config->interface);
    np_text_str(&s, "\nhwaddr ");
    np_text_mac(&s, mac);
    np_text_str(&s, "\nhwaddr-source ");
    np_text_str(&s, mac_source);
    np_text_str(&s, "\nmethod ");
    np_text_str(&s, result->method);
    np_text_str(&s, "\ndhcp ");
    np_text_str(&s, result->dhcp[0] ? result->dhcp : "disabled");
    np_text_str(&s, result->down ? "\nlink down" : carrier ? "\nlink up" : "\nlink unplugged");
    if (result->applied)
    {
        np_text_str(&s, "\naddress ");
        np_text_ipv4(&s, result->address);
        np_text_char(&s, '/');
        np_text_u64(&s, result->prefix);
        for (size_t i = 0; i < result->route_count; i++)
        {
            const struct np_dhcp_route* route = &result->routes[i];
            if (result->bad_routes & (1u << i))
            {
                continue;
            }
            np_text_str(&s, "\nroute ");
            if (route->prefix)
            {
                np_text_ipv4(&s, route->destination);
                np_text_char(&s, '/');
                np_text_u64(&s, route->prefix);
            }
            else
            {
                np_text_str(&s, "default");
            }
            if (memcmp(route->gateway, (uint8_t[4]){0}, 4))
            {
                np_text_str(&s, " via ");
                np_text_ipv4(&s, route->gateway);
            }
        }
    }
    if (result->applied && result->have_gateway && !result->bad_gateway)
    {
        np_text_str(&s, "\ngateway ");
        np_text_ipv4(&s, result->gateway);
    }
    np_text_init(&r, resolv, sizeof(resolv));
    /* Four rounds of two-second attempts ride out a lossy link. */
    np_text_str(&r, "# generated by netd(8)\noptions timeout:2 attempts:4\n");
    if (result->domain[0])
    {
        np_text_str(&s, "\ndomain ");
        np_text_str(&s, result->domain);
        np_text_str(&r, "search ");
        np_text_str(&r, result->domain);
        np_text_char(&r, '\n');
    }
    publish_dns(config, result, &s, &r);
    for (size_t i = 0; i < result->ntp_count; ++i)
    {
        np_text_str(&s, "\nntp ");
        net_address_text(&s, &result->ntp[i]);
    }
    np_text_str(&s, "\nkernel-address ");
    kernel_text(&s);
    np_text_str(&s, "\napplied ");
    np_text_str(&s, result->applied ? "yes" : "no");
    np_text_char(&s, '\n');

    struct net_line line;
    if (mkdir(NET_STATE_DIR, 0755) < 0 && errno != EEXIST)
    {
        net_line_begin(&line, program);
        text_error(&line.text, "cannot create " NET_STATE_DIR " errno", errno);
        net_line_end(&line, 2);
    }
    static char last_state[NET_FILE_MAX], last_resolv[1024];
    write_changed(NET_STATE_PATH, &s, last_state);
    write_changed(NET_STATE_DIR "/lease.conf", &r, last_resolv);
    /* resolved may have selected manual.conf while the lease was changing. */
    static int linked;
    if (!linked && last_resolv[0])
    {
        linked = !symlink("lease.conf", NET_RESOLV_DYNAMIC) || errno == EEXIST;
        if (!linked)
        {
            net_line_begin(&line, program);
            text_error(&line.text, "cannot link " NET_RESOLV_DYNAMIC " errno", errno);
            net_line_end(&line, 2);
        }
    }
    int pending = !linked || strstr(state, "\nmanual6 pending") || strstr(state, "\nerror6 ")
                  || strcmp(state, last_state) || strcmp(resolv, last_resolv);
    next_snapshot = now + (pending ? PROBE_MS : SNAPSHOT_MS);
    if (next_check > next_snapshot)
    {
        next_check = next_snapshot;
    }
}

static void publish(const struct config* config, const struct outcome* result)
{
    publish_at(config, result, net_now_ms());
}

/* A saved policy replaces the temporary name server that resolved selected. */
static void select_lease_dns(void)
{
    static const char staging[] = NET_STATE_DIR "/policy.new";
    unlink(staging);
    if ((symlink("lease.conf", staging) || rename(staging, NET_RESOLV_DYNAMIC)) && errno != ENOENT)
    {
        fail_line("cannot link " NET_RESOLV_DYNAMIC " ", net_errno_name(errno));
    }
}

static void report(const struct config* config, const struct outcome* result)
{
    struct net_line line;
    net_line_begin(&line, program);
    np_text_str(&line.text, config->interface);
    np_text_str(&line.text, " hwaddr ");
    np_text_mac(&line.text, mac);
    np_text_str(&line.text, " (");
    np_text_str(&line.text, mac_source);
    np_text_str(&line.text, ")");
    net_line_end(&line, 1);
    if (result->dhcp[0])
    {
        net_line_begin(&line, program);
        np_text_str(&line.text, "dhcp: ");
        np_text_str(&line.text, result->dhcp);
        net_line_end(&line, 1);
    }
    net_line_begin(&line, program);
    np_text_str(&line.text, "configured ");
    np_text_str(&line.text, config->interface);
    np_text_char(&line.text, ' ');
    np_text_str(&line.text, result->method);
    np_text_char(&line.text, ' ');
    np_text_ipv4(&line.text, result->address);
    np_text_char(&line.text, '/');
    np_text_u64(&line.text, result->prefix);
    if (result->have_gateway && !result->bad_gateway)
    {
        np_text_str(&line.text, " gateway ");
        np_text_ipv4(&line.text, result->gateway);
    }
    for (size_t i = 0; i < result->nameserver_count; ++i)
    {
        np_text_str(&line.text, " dns ");
        net_address_text(&line.text, &result->nameservers[i]);
    }
    for (size_t i = 0; i < result->ntp_count; ++i)
    {
        np_text_str(&line.text, " ntp ");
        net_address_text(&line.text, &result->ntp[i]);
    }
    np_text_str(&line.text, result->applied ? " applied" : " not-applied");
    if (!result->applied)
    {
        if (result->apply_step)
        {
            np_text_char(&line.text, ' ');
            text_error(&line.text, result->apply_step, result->apply_error);
        }
        np_text_str(&line.text, " kernel-address ");
        kernel_text(&line.text);
    }
    net_line_end(&line, 1);
}

static void usage(void)
{
    net_print(2, NULL, "usage: netd [-1] [-n RENEWALS] [-c CONFIG]");
    net_print(
        2,
        NULL,
        "       netd --configure auto|on|off yes|no ADDRESS4/PREFIX ROUTER4 DNS4 ADDRESS6/PREFIX ROUTER6 DNS6"
    );
    exit(2);
}

/* Applies, publishes and reports one outcome. */
static void settle(const struct config* config, struct outcome* result, struct outcome* previous)
{
    apply(config, result, previous);
    publish(config, result);
    report(config, result);
}

static int setup_wait(void)
{
    struct stat marker;
    if (lstat("/etc/okgui/first", &marker))
    {
        return errno == ENOENT ? 0 : -1;
    }
    if (lstat("/etc/users.db", &marker))
    {
        return errno == ENOENT ? 1 : -1;
    }
    if (lstat("/etc/okgui/offline", &marker))
    {
        return errno == ENOENT ? 0 : -1;
    }
    return 1;
}

static int control_open(void)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = "/run/netd.sock"};
    if (geteuid())
    {
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }
    unlink(address.sun_path);
    mode_t mask = umask(0177);
    int failed = bind(fd, (const struct sockaddr*)&address, sizeof(address)) || listen(fd, 2);
    umask(mask);
    if (failed)
    {
        close(fd);
        return -1;
    }
    return fd;
}

static int usable_address(const uint8_t ip[4], unsigned prefix)
{
    uint32_t host = ((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) | ((uint32_t)ip[2] << 8) | ip[3];
    uint32_t mask = UINT32_MAX >> prefix;
    return ip[0] && ip[0] != 127 && ip[0] < 224 && (host & mask) && (host & mask) != mask;
}

/* Keep the boot profile as DHCP's fallback, never the last manual address. */
static int control_parse(const char* line, size_t n, unsigned uid, const struct config* boot, struct config* out)
{
    if (uid || !n || n >= 80 || line[n - 1] != '\n')
    {
        return -1;
    }
    char text[80];
    for (size_t i = 0; i < n - 1; i++)
    {
        if (line[i] < ' ' || line[i] > '~')
        {
            return -1;
        }
        text[i] = line[i];
    }
    text[n - 1] = 0;
    struct config next = *boot;
    if (!strcmp(text, "OKN1 DHCP"))
    {
        next.dhcp = 1;
    }
    else
    {
        if (strncmp(text, "OKN1 FIXED ", 11))
        {
            return -1;
        }
        char* router = strchr(text + 11, ' ');
        if (!router)
        {
            return -1;
        }
        *router++ = 0;
        if (np_ipv4_prefix_parse(text + 11, strlen(text + 11), next.address, &next.prefix) || !next.prefix
            || next.prefix > 30 || !usable_address(next.address, next.prefix))
        {
            return -1;
        }
        next.have_gateway = strcmp(router, "-") != 0;
        if (next.have_gateway)
        {
            if (np_ipv4_parse(router, strlen(router), next.gateway) || !usable_address(next.gateway, next.prefix)
                || !memcmp(next.address, next.gateway, 4))
            {
                return -1;
            }
            for (unsigned i = 0; i < next.prefix; i++)
            {
                if ((next.address[i / 8] ^ next.gateway[i / 8]) & (128u >> (i % 8)))
                {
                    return -1;
                }
            }
        }
        next.dhcp = 0;
        next.have_address = next.fallback_static = 1;
    }
    *out = next;
    return 0;
}

static int reconfigure(const struct config* boot, struct config* config)
{
    int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0)
    {
        return 0;
    }
    struct ucred peer;
    socklen_t len = sizeof(peer);
    char line[80];
    size_t used = 0;
    struct config next;
    int ok = 0;
    uint64_t now;
    if (net_clock_ms(&now) < 0)
    {
        close(fd);
        return 0;
    }
    uint64_t until = now + 250;
    if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) && len == sizeof(peer) && !peer.uid)
    {
        while (used < sizeof(line) && net_wait(fd, POLLIN, until, NULL) > 0)
        {
            ssize_t n = read(fd, line + used, sizeof(line) - used);
            if (n <= 0)
            {
                break;
            }
            used += (size_t)n;
            if (memchr(line, '\n', used))
            {
                /* A queued request may have outlived its caller. */
                char extra;
                ok = !control_parse(line, used, peer.uid, boot, &next) && read(fd, &extra, 1) < 0 && errno == EAGAIN
                     && !net_clock_ms(&now) && now < until;
                break;
            }
        }
    }
    if (ok)
    {
        ok = send(fd, "OKN1 OK\n", 8, MSG_NOSIGNAL) == 8;
        if (ok)
        {
            *config = next;
        }
    }
    else
    {
        (void)send(fd, "OKN1 ERROR\n", 11, MSG_NOSIGNAL);
    }
    close(fd);
    return ok;
}

int main(int argc, char** argv)
{
    if (argc == 10 && !strcmp(argv[1], "--configure"))
    {
        return save_policy(argv + 2);
    }
    STARTUP("netd", "start");
    const char* path = NET_CONFIG_PATH;
    int once = 0;
    uint64_t renewals_left = 0;
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "-1"))
        {
            once = 1;
        }
        else if (!strcmp(argv[i], "-c") && i + 1 < argc)
        {
            path = argv[++i];
        }
        else if (!strcmp(argv[i], "-n") && i + 1 < argc)
        {
            if (np_u64_parse(argv[i + 1], strlen(argv[i + 1]), 1000000, &renewals_left) < 0 || !renewals_left)
            {
                usage();
            }
            ++i;
        }
        else
        {
            usage();
        }
    }
    struct config config, boot;
    struct transport transport = {.fd = -1};
    struct outcome result;
    struct np_dhcp_client client;
    listener = !once && !strcmp(path, NET_CONFIG_PATH) ? control_open() : -1;
    if (!once && !strcmp(path, NET_CONFIG_PATH))
    {
        files = watch_files(argc == 1);
    }
    int asked = 0, waited = 0;
    if (argc == 1)
    {
        // Only a freshly installed desktop can defer automatic network configuration.
        int wait;
        while (!asked && (wait = setup_wait()))
        {
            if (wait < 0)
            {
                return 1;
            }
            waited = 1;
            int ready = wait_dhcp(-1, NULL, files < 0 ? PROBE_MS : -1);
            if (ready < 0)
            {
                sleep(1);
            }
            if (ready == 2)
            {
                if (load_config(path, &config, &boot) < 0)
                {
                    return 1;
                }
                // A temporary choice ends the wait, but only until the next start.
                asked = reconfigure(&boot, &config);
            }
        }
    }
    if (!once)
    {
        routes = watch_routes();
    }
    if (!asked && load_config(path, &config, &boot) < 0)
    {
        return 1;
    }
    if (waited && !asked)
    {
        select_lease_dns(); // A policy saved meanwhile ended the wait.
    }
    STARTUP("netd", "config");
    int reported_down = 0;
    for (;;)
    {
        if (policy_changed(&config))
        {
            if (load_config(path, &config, &boot) < 0)
            {
                return 1;
            }
            select_lease_dns();
        }
        probe_kernel(&config);
        find_hwaddr(&config);
        if (kernel_error == ENODEV || kernel_error == ENETDOWN || (!kernel_error && !kernel_view.up))
        {
            result = (struct outcome){.method = "none", .down = 1, .dhcp = "link-down"};
            publish(&config, &result);
            if (!reported_down)
            {
                fail_line(
                    config.fallback_static && config.have_address ? "cannot configure: "
                                                                  : "no lease and no static fallback: ",
                    result.dhcp
                );
                reported_down = 1;
            }
            if (once)
            {
                return 1;
            }
            int ready = wait_dhcp(-1, NULL, check_interval(&config));
            if (ready == 2)
            {
                reconfigure(&boot, &config);
            }
            if (ready < 0)
            {
                return 1;
            }
            continue;
        }
        reported_down = 0;
        next_check = 0;
        result = (struct outcome){.method = "none"};
        const int fallback = config.fallback_static && config.have_address;
        unsigned retry_s = RETRY_FIRST_S;
        int first = 1;
        for (;;)
        {
            struct outcome next = {.method = "none"};
#if OK_STARTUP_TRACE
            if (first && config.dhcp)
            {
                STARTUP_WAIT("netd", "dhcp");
            }
#endif
            int acquired = config.dhcp ? run_dhcp(&boot, &config, &client, &transport, &next, &result) : -1;
            if (acquired > 0)
            {
                goto restart;
            }
            if (acquired == -2)
            {
                break;
            }
            if (first)
            {
                STARTUP("netd", "configured");
            }
            int bound = acquired == 0;
            if (bound || (fallback && !result.applied))
            {
                if (!bound)
                {
                    use_static(&config, &next);
                }
                settle(&config, &next, first ? NULL : &result);
                result = next;
                if (bound && !result.applied)
                {
                    deconfigure(&config);
                    bound = 0;
                    result = (struct outcome){.method = "none", .dhcp = "apply-failed"};
                    publish(&config, &result);
                }
            }
            else if (first)
            {
                result = next;
                publish(&config, &result);
                report(&config, &result);
                fail_line("no lease and no static fallback: ", result.dhcp);
            }
            if (first)
            {
                STARTUP("netd", bound || fallback ? "ready" : "no-address");
            }
            if (once)
            {
                if (transport.fd >= 0)
                {
                    close(transport.fd);
                }
                return result.applied ? 0 : 1;
            }
            first = 0;
            if (bound)
            {
                retry_s = RETRY_FIRST_S;
            }
            while (bound)
            {
                if (changed(&config, &result, 0))
                {
                    goto reset;
                }
                if (take_replugged())
                {
                    np_dhcp_client_confirm(&client, net_now_ms());
                }
                const int confirming = client.state == NP_DHCP_REBOOTING;
                struct np_dhcp_output out;
                enum np_dhcp_event event = np_dhcp_client_poll(&client, net_now_ms(), &out);
                if (event == NP_DHCP_EVENT_SEND)
                {
                    send_dhcp(&transport, &out);
                }
                if (event == NP_DHCP_EVENT_FAILED)
                {
                    net_print(1, program, "dhcp: lease not confirmed");
                    goto reset;
                }
                if (event == NP_DHCP_EVENT_EXPIRED)
                {
                    net_print(1, program, "dhcp: lease expired");
                    break;
                }
                int ready = wait_dhcp(transport.fd, &client, check_wait());
                if (ready == 2)
                {
                    if (reconfigure(&boot, &config))
                    {
                        goto restart;
                    }
                    continue;
                }
                if (ready < 0)
                {
                    break;
                }
                if (!ready)
                {
                    continue;
                }
                uint8_t datagram[NP_DHCP_MESSAGE_MAX + 64];
                ssize_t got = receive_dhcp(transport.fd, datagram, sizeof(datagram));
                if (got <= 0)
                {
                    continue;
                }
                event = np_dhcp_client_receive(&client, net_now_ms(), datagram, (size_t)got, &out);
                if (event == NP_DHCP_EVENT_NAK)
                {
                    net_print(1, program, "dhcp: lease refused");
                    if (confirming)
                    {
                        goto reset;
                    }
                    break;
                }
                if (event != NP_DHCP_EVENT_BOUND)
                {
                    continue;
                }
                if (changed(&config, &result, 1))
                {
                    goto reset;
                }
                use_lease(&client.lease, &next);
                settle(&config, &next, &result);
                result = next;
                if (!result.applied)
                {
                    break;
                }
                net_print(1, program, "dhcp: lease renewed");
                if (renewals_left && !--renewals_left)
                {
                    close(transport.fd);
                    return 0;
                }
            }
            if (transport.fd >= 0)
            {
                close(transport.fd);
                transport.fd = -1;
            }
            if (bound)
            {
                deconfigure(&config);
                result = (struct outcome){.method = "none", .dhcp = "lease-ended"};
                if (changed(&config, NULL, 1))
                {
                    break;
                }
                if (fallback)
                {
                    use_static(&config, &result);
                    settle(&config, &result, NULL);
                }
                else
                {
                    publish(&config, &result);
                }
            }
            const int again = config.dhcp || (fallback && !result.applied);
            unsigned delay = result.applied || retry_s > config.dhcp_retry_s ? config.dhcp_retry_s : retry_s;
            retry_s = delay * 2;
            uint64_t retry = net_now_ms() + delay * 1000u;
            for (;;)
            {
                if (changed(&config, &result, 0))
                {
                    goto reset;
                }
                uint64_t now = net_now_ms();
                if (take_replugged())
                {
                    retry_s = RETRY_FIRST_S;
                    retry = now;
                }
                if (again && now >= retry)
                {
                    break;
                }
                int ms = check_wait();
                if (again && retry - now < (unsigned)ms)
                {
                    ms = (int)(retry - now);
                }
                int ready = wait_dhcp(-1, NULL, ms);
                if (ready == 2 && reconfigure(&boot, &config))
                {
                    goto restart;
                }
                if (ready < 0)
                {
                    return 1;
                }
            }
        }
    reset:
        if (transport.fd >= 0)
        {
            close(transport.fd);
            transport.fd = -1;
        }
        if (result.applied)
        {
            deconfigure(&config);
        }
        result = (struct outcome){.method = "none", .down = 1, .dhcp = "reset"};
        publish(&config, &result);
        if (once)
        {
            return 1;
        }
        continue;
    restart:
        if (transport.fd >= 0)
        {
            close(transport.fd);
            transport.fd = -1;
        }
        deconfigure(&config);
        if (config.dhcp)
        {
            result = (struct outcome){.method = "none", .dhcp = "acquiring"};
            publish(&config, &result);
        }
    }
}
