/* ip: show and change the interface, its addresses and routes
 * (iproute2-style).
 *
 *   ip [-4|-6] {addr|address|a} [show]
 *   ip [-4|-6] {route|r} [show]
 *   ip {link|l} [show]
 *   ip addr {add|del} A.B.C.D/N [dev NAME]    ip addr flush dev NAME
 *   ip route {add|del} {default|A.B.C.D/N} [via G] [dev NAME] [metric M]
 *   ip link set [dev] NAME {up|down}
 *
 * IPv4 state is the kernel's own, through the Linux interface ioctls
 * (netcfg.h): flags, MTU, hardware address, address and prefix; changes need
 * root. The kernel has one address per interface, so `addr add` replaces it
 * (and, as on Linux, flushes the IPv4 routes). The kernel has no route
 * listing call (Linux has rtnetlink and /proc/net/route): `ip route` shows
 * the connected route of the address and, when the kernel routes a
 * non-local destination, the default route with netd's gateway. IPv6
 * addresses are the source addresses the kernel selects for a link-local and
 * a global destination. */
#include "net.h"
#include "netcfg.h"

#include <errno.h>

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
    net_print(2, NULL, "       ip link set [dev] NAME {up|down}");
}

struct view
{
    char interface[16];
    struct netcfg_view kernel;
    int kernel_error;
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
    v->default_route = v->have_v4 && netcfg_default_route();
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
    np_text_str(&line.text, v->kernel.up ? ": <BROADCAST,MULTICAST,UP,LOWER_UP> mtu " : ": <BROADCAST,MULTICAST> mtu ");
    np_text_u64(&line.text, v->kernel.mtu);
    np_text_str(&line.text, v->kernel.up ? " state UP" : " state DOWN");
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
        if (v->default_route)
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
        if (v->have_link6)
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
