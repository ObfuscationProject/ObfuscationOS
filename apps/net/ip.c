/* ip: show and change the interface, its addresses and routes
 * (iproute2-style).
 *
 *   ip [-4|-6] {addr|address|a} [show]
 *   ip [-4|-6] {route|r} [show]
 *   ip {link|l} [show]
 *   ip [-4|-6] probe ADDRESS PORT
 *   ip addr {add|del} A.B.C.D/N [dev NAME]    ip addr flush dev NAME
 *   ip route {add|del} {default|A.B.C.D/N} [via G] [dev NAME] [metric M]
 *   ip link set [dev] NAME {up|down}
 *
 * IPv4 state is the kernel's own, through the Linux interface ioctls
 * (netcfg.h): flags, MTU, hardware address, address and prefix; changes need
 * root. The kernel has one address per interface, so `addr add` replaces it
 * (and, as on Linux, flushes the IPv4 routes). IPv6 uses route socket
 * dumps with source selection as the fallback on older kernels. */
#include "net.h"
#include "netcfg.h"

#include <errno.h>
#include <unistd.h>

#include <string.h>

static const char program[] = "ip";
static char state[NET_FILE_MAX];
static size_t state_size;
static int have_state;

static const char* value(const char* key, size_t index, char* out, size_t capacity)
{
    return have_state ? net_config_value(state, state_size, key, index, out, capacity) : NULL;
}

static void usage(void)
{
    net_print(2, NULL, "usage: ip [-4|-6] {addr|route|link} [show]");
    net_print(2, NULL, "       ip addr {add|del} A.B.C.D/N [dev NAME] | ip addr flush dev NAME");
    net_print(2, NULL, "       ip route {add|del} {default|A.B.C.D/N} [via G] [dev NAME] [metric M]");
    net_print(2, NULL, "       ip [-4|-6] probe ADDRESS PORT");
    net_print(2, NULL, "       ip link set [dev] NAME {up|down}");
}

struct view
{
    char interface[16];
    struct netcfg_view kernel;
    int kernel_error;
    struct net6_snapshot addresses, routes, servers;
    int dumped_addr, dumped_routes;
    struct np_address link6, global6;
    int have_v4, have_link6, have_global6, default_route;
    uint8_t gateway[4];
    int have_gateway;
    char method[16];
};

static void gather(struct view* v)
{
    char text[128];
    memset(v, 0, sizeof(*v));
    memcpy(v->interface, "eth0", 5);
    have_state = net_read_file(NET_STATE_PATH, state, sizeof(state), &state_size) == 0;
    if (value("interface", 0, text, sizeof(text)) && strlen(text) < sizeof(v->interface))
    {
        memcpy(v->interface, text, strlen(text) + 1);
    }
    if (value("gateway", 0, text, sizeof(text)) && np_ipv4_parse(text, strlen(text), v->gateway) == 0)
    {
        v->have_gateway = 1;
    }
    if (value("method", 0, text, sizeof(text)) && strlen(text) < sizeof(v->method))
    {
        memcpy(v->method, text, strlen(text) + 1);
    }
    v->kernel_error = netcfg_read(v->interface, &v->kernel) < 0 ? errno : 0;
    v->have_v4 = !v->kernel_error && v->kernel.have_address;
    uint8_t address[4];
    unsigned prefix;
    if (!v->have_v4 || !value("address", 0, text, sizeof(text))
        || np_ipv4_prefix_parse(text, strlen(text), address, &prefix) || prefix != v->kernel.prefix
        || memcmp(address, v->kernel.address, 4))
    {
        have_state = v->have_gateway = 0;
        v->method[0] = 0;
    }
    /* A specific DHCP route can cover the default-route probe destination. */
    v->default_route =
        v->have_v4 && (v->have_gateway || !value("route", 0, text, sizeof(text))) && netcfg_default_route();
    unsigned index = (unsigned)v->kernel.index;
    v->dumped_addr = !net_dump6(NET6_ADDR, index, &v->addresses);
    v->dumped_routes = !net_dump6(NET6_ROUTE, index, &v->routes);
    net_dump6(NET6_RDNSS, index, &v->servers);
    if (v->dumped_addr && v->dumped_routes)
    {
        return;
    }
    /* IPv6 views: a connected UDP socket transmits nothing. */
    struct np_address link = {6, {0xfe, 0x80, [15] = 1}};
    v->have_link6 = net_source_address(&link, &v->link6) == 0 && v->link6.family == 6;
    /* Any global unicast destination selects the autoconfigured address
     * when a router advertised a default route. */
    struct np_address global = {6, {0x20, 0x01, 0x0d, 0xb8, [15] = 1}};
    v->have_global6 =
        net_source_address(&global, &v->global6) == 0 && v->global6.family == 6 && (v->global6.bytes[0] & 0xe0) == 0x20;
}

static void link_lines(const struct view* v)
{
    struct net_line line;
    net_line_begin(&line, NULL);
    np_text_u64(&line.text, v->kernel_error ? 1 : (uint64_t)v->kernel.index);
    np_text_str(&line.text, ": ");
    np_text_str(&line.text, v->interface);
    if (v->kernel_error)
    {
        np_text_str(&line.text, ": ");
        np_text_str(&line.text, net_errno_name(v->kernel_error));
        net_line_end(&line, 1);
        return;
    }
    np_text_str(
        &line.text,
        v->kernel.running ? ": <BROADCAST,MULTICAST,UP,LOWER_UP> mtu "
        : v->kernel.up    ? ": <NO-CARRIER,BROADCAST,MULTICAST,UP> mtu "
                          : ": <BROADCAST,MULTICAST> mtu "
    );
    np_text_u64(&line.text, v->kernel.mtu);
    np_text_str(&line.text, v->kernel.running ? " state UP" : " state DOWN");
    net_line_end(&line, 1);
    net_line_begin(&line, NULL);
    np_text_str(&line.text, "    link/ether ");
    if (v->kernel.have_mac)
    {
        np_text_mac(&line.text, v->kernel.mac);
    }
    else
    {
        np_text_str(&line.text, "unknown");
    }
    np_text_str(&line.text, " brd ff:ff:ff:ff:ff:ff");
    net_line_end(&line, 1);
}

static void lifetime(struct np_text* line, const struct net6_record* record)
{
    if (record->lifetime != UINT32_MAX)
    {
        np_text_str(line, " expires ");
        np_text_u64(line, record->lifetime);
        np_text_char(line, 's');
    }
}

static void show_addresses(const struct view* v, unsigned family)
{
    struct net_line line;
    link_lines(v);
    if (family != 6 && v->have_v4)
    {
        net_line_begin(&line, NULL);
        np_text_str(&line.text, "    inet ");
        np_text_ipv4(&line.text, v->kernel.address);
        np_text_char(&line.text, '/');
        np_text_u64(&line.text, v->kernel.prefix);
        if (v->kernel.prefix < 31)
        {
            np_text_str(&line.text, " brd ");
            np_text_ipv4(&line.text, v->kernel.broadcast);
        }
        np_text_str(&line.text, " scope global ");
        np_text_str(&line.text, v->interface);
        if (v->method[0])
        {
            np_text_str(&line.text, " (");
            np_text_str(&line.text, v->method);
            np_text_char(&line.text, ')');
        }
        net_line_end(&line, 1);
    }
    if (family != 4 && v->dumped_addr)
    {
        for (size_t i = 0; i < v->addresses.count; i++)
        {
            const struct net6_record* a = &v->addresses.records[i];
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "    inet6 ");
            np_text_ipv6(&line.text, a->address);
            np_text_char(&line.text, '/');
            np_text_u64(&line.text, a->prefix);
            np_text_str(&line.text, a->scope == 253 ? " scope link" : " scope global");
            if (a->flags & 1)
            {
                np_text_str(&line.text, " temporary");
            }
            if (a->flags & 32)
            {
                np_text_str(&line.text, " deprecated");
            }
            lifetime(&line.text, a);
            net_line_end(&line, 1);
        }
        return;
    }
    if (family != 4 && v->have_global6)
    {
        net_line_begin(&line, NULL);
        np_text_str(&line.text, "    inet6 ");
        np_text_ipv6(&line.text, v->global6.bytes);
        np_text_str(&line.text, "/64 scope global dynamic (autoconfigured)");
        net_line_end(&line, 1);
    }
    if (family != 4 && v->have_link6)
    {
        net_line_begin(&line, NULL);
        np_text_str(&line.text, "    inet6 ");
        np_text_ipv6(&line.text, v->link6.bytes);
        np_text_str(&line.text, "/64 scope link");
        net_line_end(&line, 1);
    }
}

static void show_routes(const struct view* v, unsigned family)
{
    struct net_line line;
    if (family != 6 && v->have_v4)
    {
        char route[64];
        int has_default = 0;
        for (size_t i = 0; value("route", i, route, sizeof(route)); i++)
        {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, route);
            np_text_str(&line.text, " dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto dhcp");
            net_line_end(&line, 1);
            if (!strcmp(route, "default") || !strncmp(route, "default via ", 12))
            {
                has_default = 1;
            }
        }
        if (v->default_route && !has_default)
        {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "default ");
            if (v->have_gateway)
            {
                np_text_str(&line.text, "via ");
                np_text_ipv4(&line.text, v->gateway);
                np_text_char(&line.text, ' ');
            }
            np_text_str(&line.text, "dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto ");
            np_text_str(&line.text, v->method[0] ? v->method : "boot");
            net_line_end(&line, 1);
        }
        uint32_t mask = np_ipv4_mask(v->kernel.prefix);
        uint8_t network[4];
        for (unsigned i = 0; i < 4; ++i)
        {
            network[i] = (uint8_t)(v->kernel.address[i] & mask >> (24 - 8 * i));
        }
        net_line_begin(&line, NULL);
        np_text_ipv4(&line.text, network);
        np_text_char(&line.text, '/');
        np_text_u64(&line.text, v->kernel.prefix);
        np_text_str(&line.text, " dev ");
        np_text_str(&line.text, v->interface);
        np_text_str(&line.text, " proto kernel scope link src ");
        np_text_ipv4(&line.text, v->kernel.address);
        net_line_end(&line, 1);
    }
    if (family != 4)
    {
        if (v->dumped_routes)
        {
            for (size_t i = 0; i < v->routes.count; i++)
            {
                const struct net6_record* r = &v->routes.records[i];
                net_line_begin(&line, NULL);
                if (r->prefix)
                {
                    np_text_ipv6(&line.text, r->address);
                    np_text_char(&line.text, '/');
                    np_text_u64(&line.text, r->prefix);
                }
                else
                {
                    np_text_str(&line.text, "default");
                }
                if (memcmp(r->via, (uint8_t[16]){0}, 16))
                {
                    np_text_str(&line.text, " via ");
                    np_text_ipv6(&line.text, r->via);
                }
                np_text_str(&line.text, " dev ");
                np_text_str(&line.text, v->interface);
                np_text_str(&line.text, r->protocol == 9 ? " proto ra metric " : " proto kernel metric ");
                np_text_u64(&line.text, r->metric);
                lifetime(&line.text, r);
                net_line_end(&line, 1);
            }
            for (size_t i = 0; i < v->servers.count; i++)
            {
                const struct net6_record* r = &v->servers.records[i];
                net_line_begin(&line, NULL);
                np_text_str(&line.text, "rdnss ");
                np_text_ipv6(&line.text, r->address);
                np_text_str(&line.text, " from ");
                np_text_ipv6(&line.text, r->via);
                lifetime(&line.text, r);
                net_line_end(&line, 1);
            }
            return;
        }
        if (v->have_global6)
        {
            uint8_t prefix[16] = {0};
            memcpy(prefix, v->global6.bytes, 8);
            net_line_begin(&line, NULL);
            np_text_ipv6(&line.text, prefix);
            np_text_str(&line.text, "/64 dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto ra");
            net_line_end(&line, 1);
        }
        if (!v->dumped_routes && v->have_link6)
        {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "fe80::/64 dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto kernel");
            net_line_end(&line, 1);
        }
        if (v->have_global6)
        {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "default dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto ra");
            net_line_end(&line, 1);
        }
    }
}

static int matches(const char* word, const char* full, size_t minimum)
{
    size_t size = strlen(word);
    return size >= minimum && size <= strlen(full) && !strncmp(word, full, size);
}

int main(int argc, char** argv)
{
    unsigned family = 0;
    int at = 1;
    while (at < argc && argv[at][0] == '-')
    {
        if (!strcmp(argv[at], "-4"))
        {
            family = 4;
        }
        else if (!strcmp(argv[at], "-6"))
        {
            family = 6;
        }
        else
        {
            usage();
            return 2;
        }
        ++at;
    }
    if (at >= argc)
    {
        usage();
        return 2;
    }
    const char* object = argv[at++];
    if (!strcmp(object, "probe"))
    {
        struct net_resolution target = {.count = 1};
        uint64_t port;
        if (argc - at != 2 || net_address_parse(argv[at], target.addresses)
            || (family && family != target.addresses[0].family)
            || np_u64_parse(argv[at + 1], strlen(argv[at + 1]), 65535, &port) || !port)
        {
            usage();
            return 2;
        }
        size_t chosen;
        uint64_t start = net_now_ms();
        int fd = net_connect(&target, (uint16_t)port, start + 3000, &chosen);
        if (fd < 0)
        {
            net_print(2, program, net_errno_name(errno));
            return 1;
        }
        close(fd);
        struct net_line line;
        net_line_begin(&line, program);
        np_text_str(&line.text, "TCP connected to ");
        net_address_text(&line.text, target.addresses);
        np_text_str(&line.text, " in ");
        np_text_u64(&line.text, net_now_ms() - start);
        np_text_str(&line.text, " ms");
        net_line_end(&line, 1);
        return 0;
    }
    int is_addr = matches(object, "address", 1), is_route = matches(object, "route", 1),
        is_link = matches(object, "link", 1);
    if (!is_addr && !is_route && !is_link)
    {
        usage();
        return 2;
    }
    if (at < argc && !matches(argv[at], "show", 1) && !matches(argv[at], "list", 2))
    {
        struct netcfg_command command;
        const char *error, *step = "";
        if (netcfg_parse(argc - at + 1, argv + at - 1, &command, &error) < 0)
        {
            struct net_line line;
            net_line_begin(&line, program);
            np_text_str(&line.text, error);
            net_line_end(&line, 2);
            usage();
            return 2;
        }
        if (netcfg_apply(&command, &step) < 0)
        {
            struct net_line line;
            net_line_begin(&line, program);
            np_text_str(&line.text, object);
            np_text_char(&line.text, ' ');
            np_text_str(&line.text, argv[at]);
            np_text_str(&line.text, ": ");
            np_text_str(&line.text, step);
            np_text_char(&line.text, '=');
            np_text_str(&line.text, net_errno_name(errno));
            net_line_end(&line, 2);
            return 2;
        }
        return 0;
    }
    struct view v;
    gather(&v);
    if (is_link)
    {
        link_lines(&v);
    }
    else if (is_addr)
    {
        show_addresses(&v, family);
    }
    else
    {
        show_routes(&v, family);
    }
    return v.kernel_error ? 1 : 0;
}
