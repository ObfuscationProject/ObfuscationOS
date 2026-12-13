/* netd: IPv4 interface configuration with a DHCPv4 client (RFC 2131).
 *
 *   netd [-1] [-c CONFIG]
 *
 * netd reads /etc/netd.conf, runs DHCP when `dhcp yes`, and otherwise (or
 * when no lease is obtained) falls back to the static configuration, which is
 * the image's boot-time interface configuration. It publishes the result in
 * /run/netd/state (read by ip and sntp) and /run/netd/resolv.conf (read by the
 * resolver when /etc/resolv.conf is absent). -1 configures once and exits;
 * otherwise netd stays to renew the lease or retry DHCP.
 *
 * The kernel (module ABI 83) has no user-space interface configuration call:
 * the interface address is fixed when the network is activated. A lease whose
 * address differs from the kernel's is reported as not applied. DHCP itself
 * needs a UDP socket bound to port 68 and broadcast transmission; netd
 * reports the exact errors when the kernel refuses either. */
#include "net.h"

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char program[] = "netd";

struct config {
    char interface[16];
    int dhcp, fallback_static, have_hwaddr;
    unsigned dhcp_attempts, dhcp_timeout_ms, dhcp_retry_s;
    uint8_t hwaddr[6];
    uint8_t address[4], gateway[4];
    unsigned prefix;
    int have_address, have_gateway;
    struct np_address nameservers[NP_NAMESERVERS_MAX], ntp[NP_DHCP_LIST_MAX];
    size_t nameserver_count, ntp_count;
    char domain[NP_DHCP_DOMAIN_MAX + 1];
};

struct outcome {
    const char *method;          /* "dhcp" or "static" */
    char dhcp[160];              /* DHCP result text for the state file */
    int applied;                 /* the kernel runs this address */
    uint8_t address[4], gateway[4];
    unsigned prefix;
    int have_gateway;
    struct np_address nameservers[NP_NAMESERVERS_MAX], ntp[NP_DHCP_LIST_MAX];
    size_t nameserver_count, ntp_count;
    char domain[NP_DHCP_DOMAIN_MAX + 1];
    uint32_t lease_s;
    uint8_t server[4];
};

static uint8_t mac[6];
static const char *mac_source = "none";
static struct np_address kernel_v4;
static int kernel_v4_error;

static void fail_line(const char *what, const char *value)
{
    struct net_line line;
    net_line_begin(&line, program);
    np_text_str(&line.text, what);
    np_text_str(&line.text, value);
    net_line_end(&line, 2);
}

static int yes(const char *value) { return !strcmp(value, "yes") || !strcmp(value, "on") || !strcmp(value, "1"); }

static int load_config(const char *path, struct config *config)
{
    static char text[NET_FILE_MAX];
    char value[128];
    size_t size;
    memset(config, 0, sizeof(*config));
    memcpy(config->interface, "eth0", 5);
    config->dhcp = 1;
    config->fallback_static = 1;
    config->dhcp_attempts = 3;
    config->dhcp_timeout_ms = 2000;
    config->dhcp_retry_s = 300;
    if (net_read_file(path, text, sizeof(text), &size) < 0) {
        fail_line("cannot read configuration ", path);
        return -1;
    }
    uint64_t number;
    if (net_config_value(text, size, "interface", 0, value, sizeof(value)) && strlen(value) < sizeof(config->interface))
        memcpy(config->interface, value, strlen(value) + 1);
    if (net_config_value(text, size, "dhcp", 0, value, sizeof(value))) config->dhcp = yes(value);
    if (net_config_value(text, size, "fallback", 0, value, sizeof(value)))
        config->fallback_static = !strcmp(value, "static");
    if (net_config_value(text, size, "dhcp-attempts", 0, value, sizeof(value)) &&
        np_u64_parse(value, strlen(value), 16, &number) == 0 && number)
        config->dhcp_attempts = (unsigned)number;
    if (net_config_value(text, size, "dhcp-timeout-ms", 0, value, sizeof(value)) &&
        np_u64_parse(value, strlen(value), 64000, &number) == 0 && number >= 100)
        config->dhcp_timeout_ms = (unsigned)number;
    if (net_config_value(text, size, "dhcp-retry-s", 0, value, sizeof(value)) &&
        np_u64_parse(value, strlen(value), 86400, &number) == 0 && number)
        config->dhcp_retry_s = (unsigned)number;
    if (net_config_value(text, size, "hwaddr", 0, value, sizeof(value))) {
        if (np_mac_parse(value, strlen(value), config->hwaddr) < 0) { fail_line("invalid hwaddr ", value); return -1; }
        config->have_hwaddr = 1;
    }
    if (net_config_value(text, size, "address", 0, value, sizeof(value))) {
        if (np_ipv4_prefix_parse(value, strlen(value), config->address, &config->prefix) < 0 || !config->prefix ||
            config->prefix > 30) {
            fail_line("invalid address ", value);
            return -1;
        }
        config->have_address = 1;
    }
    if (net_config_value(text, size, "gateway", 0, value, sizeof(value))) {
        if (np_ipv4_parse(value, strlen(value), config->gateway) < 0) { fail_line("invalid gateway ", value); return -1; }
        config->have_gateway = 1;
    }
    for (size_t i = 0; i < NP_NAMESERVERS_MAX; ++i) {
        if (!net_config_value(text, size, "nameserver", i, value, sizeof(value))) break;
        if (net_address_parse(value, &config->nameservers[config->nameserver_count]) < 0) {
            fail_line("invalid nameserver ", value);
            return -1;
        }
        ++config->nameserver_count;
    }
    for (size_t i = 0; i < NP_DHCP_LIST_MAX; ++i) {
        if (!net_config_value(text, size, "ntp", i, value, sizeof(value))) break;
        if (net_address_parse(value, &config->ntp[config->ntp_count]) < 0) { fail_line("invalid ntp ", value); return -1; }
        ++config->ntp_count;
    }
    if (net_config_value(text, size, "domain", 0, value, sizeof(value)) && strlen(value) <= NP_DHCP_DOMAIN_MAX)
        memcpy(config->domain, value, strlen(value) + 1);
    if (!config->dhcp && !config->have_address) {
        fail_line("configuration has neither dhcp nor an address: ", path);
        return -1;
    }
    return 0;
}

/* The hardware address: configured, or recovered from the modified EUI-64
 * interface identifier of the kernel's IPv6 link-local address (RFC 4291
 * appendix A), which the kernel derives from the MAC. */
static void find_hwaddr(const struct config *config)
{
    if (config->have_hwaddr) {
        memcpy(mac, config->hwaddr, 6);
        mac_source = "config";
        return;
    }
    struct np_address router = {6, {0xfe, 0x80, [15] = 1}}, source;
    if (net_source_address(&router, &source) == 0 && source.family == 6 && source.bytes[0] == 0xfe &&
        (source.bytes[1] & 0xc0) == 0x80 && source.bytes[11] == 0xff && source.bytes[12] == 0xfe) {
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

static void probe_kernel(const struct config *config)
{
    /* The kernel's source address towards the gateway (or any routable
     * address) is the address it runs. The first socket call also brings the
     * link up. */
    struct np_address towards = {4, {192, 0, 2, 1}};
    if (config->have_gateway) memcpy(towards.bytes, config->gateway, 4);
    kernel_v4_error = net_source_address(&towards, &kernel_v4) < 0 ? errno : 0;
}

/* ---- DHCP transport ---------------------------------------------------------- */

struct transport {
    int fd;
    int option_error, bind_error, send_error;
};

static int send_dhcp(struct transport *t, const struct np_dhcp_output *out)
{
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(NP_DHCP_SERVER_PORT);
    memcpy(&to.sin_addr, out->destination, 4);
    if (sendto(t->fd, out->bytes, out->size, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
        t->send_error = errno;
        return -1;
    }
    return 0;
}

/* The client transport: UDP bound to 0.0.0.0:68 with SO_BROADCAST. When the
 * bind is refused, one DISCOVER is still offered to 255.255.255.255:67 from
 * the unbound socket so that the report names every refusal. */
static int open_transport(struct transport *t)
{
    t->option_error = t->bind_error = t->send_error = 0;
    t->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (t->fd < 0) { t->bind_error = errno; return -1; }
    /* Kernel UDP calls never sleep: blocking sendto/recvfrom are EOPNOTSUPP. */
    if (net_set_nonblocking(t->fd) < 0) {
        t->bind_error = errno;
        close(t->fd);
        t->fd = -1;
        return -1;
    }
    int one = 1;
    if (setsockopt(t->fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) < 0) t->option_error = errno;
    struct sockaddr_in any;
    memset(&any, 0, sizeof(any));
    any.sin_family = AF_INET;
    any.sin_port = htons(NP_DHCP_CLIENT_PORT);
    if (bind(t->fd, (struct sockaddr *)&any, sizeof(any)) < 0) {
        t->bind_error = errno;
        struct np_dhcp_client probe;
        struct np_dhcp_output out;
        np_dhcp_client_init(&probe, mac, net_random32(), net_now_ms());
        if (np_dhcp_client_poll(&probe, net_now_ms(), &out) == NP_DHCP_EVENT_SEND) send_dhcp(t, &out);
        close(t->fd);
        t->fd = -1;
        return -1;
    }
    return 0;
}

static void text_error(struct np_text *text, const char *what, int error)
{
    np_text_str(text, what);
    np_text_char(text, '=');
    np_text_str(text, net_errno_name(error));
}

/* Runs the client until BOUND, FAILED or the transport fails. */
static int run_dhcp(const struct config *config, struct np_dhcp_client *client, struct transport *t,
                    struct outcome *result)
{
    struct np_text text;
    np_text_init(&text, result->dhcp, sizeof(result->dhcp));
    if (open_transport(t) < 0) {
        np_text_str(&text, "unavailable ");
        text_error(&text, "bind-port-68", t->bind_error);
        np_text_char(&text, ' ');
        text_error(&text, "so-broadcast", t->option_error);
        np_text_char(&text, ' ');
        text_error(&text, "broadcast-send", t->send_error);
        return -1;
    }
    np_dhcp_client_init(client, mac, net_random32(), net_now_ms());
    client->base_ms = config->dhcp_timeout_ms;
    client->max_attempts = config->dhcp_attempts;
    struct np_dhcp_output out;
    uint8_t datagram[NP_DHCP_MESSAGE_MAX + 64];
    for (;;) {
        uint64_t now = net_now_ms();
        enum np_dhcp_event event = np_dhcp_client_poll(client, now, &out);
        if (event == NP_DHCP_EVENT_SEND && send_dhcp(t, &out) < 0) {
            np_text_str(&text, "unavailable ");
            text_error(&text, "broadcast-send", t->send_error);
            return -1;
        }
        if (event == NP_DHCP_EVENT_FAILED) {
            np_text_str(&text, "no-answer attempts=");
            np_text_u64(&text, config->dhcp_attempts);
            return -1;
        }
        uint64_t wait = np_dhcp_client_wait_ms(client, now);
        struct pollfd entry = {t->fd, POLLIN, 0};
        int ready = poll(&entry, 1, wait > 1000 ? 1000 : (int)wait);
        if (ready <= 0) continue;
        ssize_t got = recv(t->fd, datagram, sizeof(datagram), 0);
        if (got <= 0) continue;
        event = np_dhcp_client_receive(client, net_now_ms(), datagram, (size_t)got, &out);
        if (event == NP_DHCP_EVENT_SEND && send_dhcp(t, &out) < 0) {
            np_text_str(&text, "unavailable ");
            text_error(&text, "broadcast-send", t->send_error);
            return -1;
        }
        if (event == NP_DHCP_EVENT_BOUND) {
            const struct np_dhcp_lease *lease = &client->lease;
            np_text_str(&text, "bound server ");
            np_text_ipv4(&text, lease->server);
            np_text_str(&text, " lease ");
            np_text_u64(&text, lease->lease_s);
            result->method = "dhcp";
            memcpy(result->address, lease->address, 4);
            result->prefix = lease->prefix;
            result->have_gateway = lease->router_count > 0;
            if (result->have_gateway) memcpy(result->gateway, lease->routers[0], 4);
            result->nameserver_count = 0;
            for (size_t i = 0; i < lease->dns_count && i < NP_NAMESERVERS_MAX; ++i) {
                result->nameservers[i].family = 4;
                memcpy(result->nameservers[i].bytes, lease->dns[i], 4);
                result->nameserver_count = i + 1;
            }
            result->ntp_count = 0;
            for (size_t i = 0; i < lease->ntp_count; ++i) {
                result->ntp[i].family = 4;
                memcpy(result->ntp[i].bytes, lease->ntp[i], 4);
                result->ntp_count = i + 1;
            }
            memcpy(result->domain, lease->domain, sizeof(result->domain));
            result->lease_s = lease->lease_s;
            memcpy(result->server, lease->server, 4);
            return 0;
        }
    }
}

static void use_static(const struct config *config, struct outcome *result)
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

static void publish(const struct config *config, struct outcome *result)
{
    static char state[NET_FILE_MAX], resolv[1024];
    struct np_text s, r;
    result->applied = !kernel_v4_error && kernel_v4.family == 4 && !memcmp(kernel_v4.bytes, result->address, 4);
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
    np_text_str(&s, "\naddress ");
    np_text_ipv4(&s, result->address);
    np_text_char(&s, '/');
    np_text_u64(&s, result->prefix);
    if (result->have_gateway) {
        np_text_str(&s, "\ngateway ");
        np_text_ipv4(&s, result->gateway);
    }
    np_text_init(&r, resolv, sizeof(resolv));
    /* Four rounds of two-second attempts ride out a lossy link. */
    np_text_str(&r, "# generated by netd(8)\noptions timeout:2 attempts:4\n");
    if (result->domain[0]) {
        np_text_str(&s, "\ndomain ");
        np_text_str(&s, result->domain);
        np_text_str(&r, "search ");
        np_text_str(&r, result->domain);
        np_text_char(&r, '\n');
    }
    for (size_t i = 0; i < result->nameserver_count; ++i) {
        np_text_str(&s, "\nnameserver ");
        net_address_text(&s, &result->nameservers[i]);
        np_text_str(&r, "nameserver ");
        net_address_text(&r, &result->nameservers[i]);
        np_text_char(&r, '\n');
    }
    for (size_t i = 0; i < result->ntp_count; ++i) {
        np_text_str(&s, "\nntp ");
        net_address_text(&s, &result->ntp[i]);
    }
    np_text_str(&s, "\nkernel-address ");
    if (kernel_v4_error) np_text_str(&s, net_errno_name(kernel_v4_error));
    else net_address_text(&s, &kernel_v4);
    np_text_str(&s, "\napplied ");
    np_text_str(&s, result->applied ? "yes" : "no");
    np_text_char(&s, '\n');

    struct net_line line;
    if (mkdir(NET_STATE_DIR, 0755) < 0 && errno != EEXIST) {
        net_line_begin(&line, program);
        text_error(&line.text, "cannot create " NET_STATE_DIR " errno", errno);
        net_line_end(&line, 2);
    }
    if (net_write_file(NET_STATE_PATH, state, s.size) < 0) {
        net_line_begin(&line, program);
        text_error(&line.text, "cannot write " NET_STATE_PATH " errno", errno);
        net_line_end(&line, 2);
    }
    if (net_write_file(NET_RESOLV_DYNAMIC, resolv, r.size) < 0) {
        net_line_begin(&line, program);
        text_error(&line.text, "cannot write " NET_RESOLV_DYNAMIC " errno", errno);
        net_line_end(&line, 2);
    }
}

static void report(const struct config *config, const struct outcome *result)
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
    if (result->dhcp[0]) {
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
    if (result->have_gateway) {
        np_text_str(&line.text, " gateway ");
        np_text_ipv4(&line.text, result->gateway);
    }
    for (size_t i = 0; i < result->nameserver_count; ++i) {
        np_text_str(&line.text, " dns ");
        net_address_text(&line.text, &result->nameservers[i]);
    }
    for (size_t i = 0; i < result->ntp_count; ++i) {
        np_text_str(&line.text, " ntp ");
        net_address_text(&line.text, &result->ntp[i]);
    }
    np_text_str(&line.text, result->applied ? " applied" : " not-applied kernel-address ");
    if (!result->applied) {
        if (kernel_v4_error) np_text_str(&line.text, net_errno_name(kernel_v4_error));
        else net_address_text(&line.text, &kernel_v4);
    }
    net_line_end(&line, 1);
}

static void usage(void)
{
    net_print(2, NULL, "usage: netd [-1] [-c CONFIG]");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *path = NET_CONFIG_PATH;
    int once = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-1")) once = 1;
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) path = argv[++i];
        else usage();
    }
    struct config config;
    if (load_config(path, &config) < 0) return 1;
    probe_kernel(&config);
    find_hwaddr(&config);
    struct outcome result;
    struct np_dhcp_client client;
    struct transport transport = {-1, 0, 0, 0};
    memset(&result, 0, sizeof(result));
    int bound = config.dhcp && run_dhcp(&config, &client, &transport, &result) == 0;
    if (!bound) {
        if (!config.fallback_static || !config.have_address) {
            report(&config, &(struct outcome){.method = "none", .dhcp = {0}});
            fail_line("no lease and no static fallback: ", result.dhcp);
            return 1;
        }
        char dhcp[sizeof(result.dhcp)];
        memcpy(dhcp, result.dhcp, sizeof(dhcp));
        use_static(&config, &result);
        memcpy(result.dhcp, dhcp, sizeof(dhcp));
    }
    publish(&config, &result);
    report(&config, &result);
    if (once) {
        if (transport.fd >= 0) close(transport.fd);
        /* -1 succeeds when the kernel runs the published address. */
        return result.applied ? 0 : 1;
    }
    /* Daemon: renew a lease, or retry DHCP after dhcp-retry-s. */
    for (;;) {
        if (bound) {
            struct np_dhcp_output out;
            uint64_t now = net_now_ms();
            enum np_dhcp_event event = np_dhcp_client_poll(&client, now, &out);
            if (event == NP_DHCP_EVENT_SEND) send_dhcp(&transport, &out);
            if (event == NP_DHCP_EVENT_EXPIRED) {
                net_print(1, program, "dhcp: lease expired");
                bound = 0;
                continue;
            }
            struct pollfd entry = {transport.fd, POLLIN, 0};
            uint64_t wait = np_dhcp_client_wait_ms(&client, now);
            if (poll(&entry, 1, wait > 60000 ? 60000 : (int)wait) > 0) {
                uint8_t datagram[NP_DHCP_MESSAGE_MAX + 64];
                ssize_t got = recv(transport.fd, datagram, sizeof(datagram), 0);
                if (got > 0) {
                    event = np_dhcp_client_receive(&client, net_now_ms(), datagram, (size_t)got, &out);
                    if (event == NP_DHCP_EVENT_SEND) send_dhcp(&transport, &out);
                    if (event == NP_DHCP_EVENT_BOUND) net_print(1, program, "dhcp: lease renewed");
                    if (event == NP_DHCP_EVENT_NAK) { net_print(1, program, "dhcp: lease refused"); bound = 0; }
                }
            }
            continue;
        }
        if (transport.fd >= 0) { close(transport.fd); transport.fd = -1; }
        struct timespec pause = {(time_t)config.dhcp_retry_s, 0};
        while (nanosleep(&pause, &pause) < 0 && errno == EINTR) {}
        if (!config.dhcp) continue;
        struct outcome next;
        memset(&next, 0, sizeof(next));
        if (run_dhcp(&config, &client, &transport, &next) == 0) {
            bound = 1;
            probe_kernel(&config);
            publish(&config, &next);
            report(&config, &next);
        }
    }
}
