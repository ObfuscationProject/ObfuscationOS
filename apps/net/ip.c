/* ip: show the interface, its addresses and routes (iproute2-style output).
 *
 *   ip [-4|-6] {addr|address|a} [show]
 *   ip [-4|-6] {route|r} [show]
 *   ip {link|l} [show]
 *   ip {addr|route|link} {add|del|change|replace|set|flush} ...
 *
 * Addresses come from the kernel itself: the source address it selects for a
 * gateway, for a link-local and for a global IPv6 destination. netd's
 * published state (/run/netd/state) adds the prefix, gateway, method and
 * hardware address. The kernel (module ABI 83) has no user-space interface
 * configuration call, so changes are refused with EOPNOTSUPP. */
#include "net.h"

#include <errno.h>
#include <string.h>

static const char program[] = "ip";
static char state[NET_FILE_MAX];
static size_t state_size;
static int have_state;

static const char *value(const char *key, size_t index, char *out, size_t capacity)
{
    return have_state ? net_config_value(state, state_size, key, index, out, capacity) : NULL;
}

static void usage(void)
{
    net_print(2, NULL, "usage: ip [-4|-6] {addr|route|link} [show]");
}

struct view {
    char interface[16];
    uint8_t mac[6];
    int have_mac;
    struct np_address v4, link6, global6;
    int have_v4, have_link6, have_global6;
    uint8_t address[4], gateway[4];
    unsigned prefix;
    int have_address, have_gateway;
    char method[16];
};

static void gather(struct view *v)
{
    char text[128];
    memset(v, 0, sizeof(*v));
    memcpy(v->interface, "eth0", 5);
    have_state = net_read_file(NET_STATE_PATH, state, sizeof(state), &state_size) == 0;
    if (value("interface", 0, text, sizeof(text)) && strlen(text) < sizeof(v->interface))
        memcpy(v->interface, text, strlen(text) + 1);
    if (value("hwaddr", 0, text, sizeof(text)) && np_mac_parse(text, strlen(text), v->mac) == 0) v->have_mac = 1;
    if (value("address", 0, text, sizeof(text)) &&
        np_ipv4_prefix_parse(text, strlen(text), v->address, &v->prefix) == 0)
        v->have_address = 1;
    if (value("gateway", 0, text, sizeof(text)) && np_ipv4_parse(text, strlen(text), v->gateway) == 0)
        v->have_gateway = 1;
    if (value("method", 0, text, sizeof(text)) && strlen(text) < sizeof(v->method))
        memcpy(v->method, text, strlen(text) + 1);
    /* Kernel views. A connected UDP socket transmits nothing. */
    struct np_address towards = {4, {192, 0, 2, 1}};
    if (v->have_gateway) memcpy(towards.bytes, v->gateway, 4);
    v->have_v4 = net_source_address(&towards, &v->v4) == 0 && v->v4.family == 4;
    struct np_address link = {6, {0xfe, 0x80, [15] = 1}};
    v->have_link6 = net_source_address(&link, &v->link6) == 0 && v->link6.family == 6;
    /* Any global unicast destination selects the autoconfigured address
     * when a router advertised a default route. */
    struct np_address global = {6, {0x20, 0x01, 0x0d, 0xb8, [15] = 1}};
    v->have_global6 = net_source_address(&global, &v->global6) == 0 && v->global6.family == 6 &&
                      (v->global6.bytes[0] & 0xe0) == 0x20;
    if (!v->have_mac && v->have_link6 && v->link6.bytes[11] == 0xff && v->link6.bytes[12] == 0xfe) {
        v->mac[0] = v->link6.bytes[8] ^ 2;
        memcpy(v->mac + 1, v->link6.bytes + 9, 2);
        memcpy(v->mac + 3, v->link6.bytes + 13, 3);
        v->have_mac = 1;
    }
}

static void link_lines(const struct view *v)
{
    struct net_line line;
    net_line_begin(&line, NULL);
    np_text_str(&line.text, "1: ");
    np_text_str(&line.text, v->interface);
    np_text_str(&line.text, ": <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 state ");
    np_text_str(&line.text, v->have_v4 || v->have_link6 ? "UP" : "UNKNOWN");
    net_line_end(&line, 1);
    net_line_begin(&line, NULL);
    np_text_str(&line.text, "    link/ether ");
    if (v->have_mac) np_text_mac(&line.text, v->mac);
    else np_text_str(&line.text, "unknown");
    np_text_str(&line.text, " brd ff:ff:ff:ff:ff:ff");
    net_line_end(&line, 1);
}

static void show_addresses(const struct view *v, unsigned family)
{
    struct net_line line;
    link_lines(v);
    if (family != 6 && v->have_v4) {
        net_line_begin(&line, NULL);
        np_text_str(&line.text, "    inet ");
        np_text_ipv4(&line.text, v->v4.bytes);
        int known = v->have_address && !memcmp(v->address, v->v4.bytes, 4);
        if (known) {
            np_text_char(&line.text, '/');
            np_text_u64(&line.text, v->prefix);
            uint32_t host = ~np_ipv4_mask(v->prefix);
            uint8_t broadcast[4];
            for (unsigned i = 0; i < 4; ++i) broadcast[i] = (uint8_t)(v->v4.bytes[i] | host >> (24 - 8 * i));
            np_text_str(&line.text, " brd ");
            np_text_ipv4(&line.text, broadcast);
        }
        np_text_str(&line.text, " scope global ");
        np_text_str(&line.text, v->interface);
        np_text_str(&line.text, known ? (strcmp(v->method, "dhcp") ? " (static)" : " (dhcp)") : " (kernel)");
        net_line_end(&line, 1);
    }
    if (family != 4 && v->have_global6) {
        net_line_begin(&line, NULL);
        np_text_str(&line.text, "    inet6 ");
        np_text_ipv6(&line.text, v->global6.bytes);
        np_text_str(&line.text, "/64 scope global dynamic (autoconfigured)");
        net_line_end(&line, 1);
    }
    if (family != 4 && v->have_link6) {
        net_line_begin(&line, NULL);
        np_text_str(&line.text, "    inet6 ");
        np_text_ipv6(&line.text, v->link6.bytes);
        np_text_str(&line.text, "/64 scope link");
        net_line_end(&line, 1);
    }
}

static void show_routes(const struct view *v, unsigned family)
{
    struct net_line line;
    if (family != 6 && v->have_v4) {
        if (v->have_gateway) {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "default via ");
            np_text_ipv4(&line.text, v->gateway);
            np_text_str(&line.text, " dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto ");
            np_text_str(&line.text, v->method[0] ? v->method : "kernel");
            net_line_end(&line, 1);
        }
        if (v->have_address && !memcmp(v->address, v->v4.bytes, 4)) {
            uint32_t mask = np_ipv4_mask(v->prefix);
            uint8_t network[4];
            for (unsigned i = 0; i < 4; ++i) network[i] = (uint8_t)(v->v4.bytes[i] & mask >> (24 - 8 * i));
            net_line_begin(&line, NULL);
            np_text_ipv4(&line.text, network);
            np_text_char(&line.text, '/');
            np_text_u64(&line.text, v->prefix);
            np_text_str(&line.text, " dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto kernel scope link src ");
            np_text_ipv4(&line.text, v->v4.bytes);
            net_line_end(&line, 1);
        }
    }
    if (family != 4) {
        if (v->have_global6) {
            uint8_t prefix[16] = {0};
            memcpy(prefix, v->global6.bytes, 8);
            net_line_begin(&line, NULL);
            np_text_ipv6(&line.text, prefix);
            np_text_str(&line.text, "/64 dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto ra");
            net_line_end(&line, 1);
        }
        if (v->have_link6) {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "fe80::/64 dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto kernel");
            net_line_end(&line, 1);
        }
        if (v->have_global6) {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, "default dev ");
            np_text_str(&line.text, v->interface);
            np_text_str(&line.text, " proto ra");
            net_line_end(&line, 1);
        }
    }
}

static int matches(const char *word, const char *full, size_t minimum)
{
    size_t size = strlen(word);
    return size >= minimum && size <= strlen(full) && !strncmp(word, full, size);
}

int main(int argc, char **argv)
{
    unsigned family = 0;
    int at = 1;
    while (at < argc && argv[at][0] == '-') {
        if (!strcmp(argv[at], "-4")) family = 4;
        else if (!strcmp(argv[at], "-6")) family = 6;
        else { usage(); return 2; }
        ++at;
    }
    if (at >= argc) { usage(); return 2; }
    const char *object = argv[at++];
    int is_addr = matches(object, "address", 1), is_route = matches(object, "route", 1),
        is_link = matches(object, "link", 1);
    if (!is_addr && !is_route && !is_link) { usage(); return 2; }
    if (at < argc && !matches(argv[at], "show", 1) && !matches(argv[at], "list", 2)) {
        const char *verb = argv[at];
        static const char *const changes[] = {"add", "del", "delete", "change", "replace", "set", "flush", "append"};
        for (size_t i = 0; i < sizeof(changes) / sizeof(changes[0]); ++i) {
            if (!strcmp(verb, changes[i])) {
                struct net_line line;
                net_line_begin(&line, program);
                np_text_str(&line.text, object);
                np_text_char(&line.text, ' ');
                np_text_str(&line.text, verb);
                np_text_str(&line.text, ": ");
                np_text_str(&line.text, net_errno_name(EOPNOTSUPP));
                np_text_str(&line.text, " (the kernel has no runtime interface configuration call; "
                                        "edit " NET_CONFIG_PATH " for the next activation)");
                net_line_end(&line, 2);
                return 2;
            }
        }
        usage();
        return 2;
    }
    struct view v;
    gather(&v);
    if (is_link) link_lines(&v);
    else if (is_addr) show_addresses(&v, family);
    else show_routes(&v, family);
    return v.have_v4 || v.have_link6 ? 0 : 1;
}
