/* Line-oriented driver of lib/netproto for the hosted interoperability tests
 * (tests/tools/test_net_services.py): the Python scripted peer's DHCP, DNS,
 * SNTP and HTTP servers answer messages built here, and the replies are
 * parsed here. Model scope: no sockets, no guest; the DHCP clock is simulated.
 *
 *   netproto_cli dhcp-session MAC SEED BASE_MS ATTEMPTS
 *       out: "SEND <dest> <hex>", "BOUND ...", "NAK", "EXPIRED", "FAILED", "WAIT <ms>"
 *       in:  "RECV <hex>", "TICK <ms>", "QUIT"
 *   netproto_cli dns-query ID NAME TYPE            -> hex
 *   netproto_cli dns-parse ID NAME TYPE HEX        -> "<status> <ttl> <canonical> <address>..."
 *   netproto_cli ntp-request UNIX_S UNIX_NS        -> hex
 *   netproto_cli ntp-parse SENT_HEX REPLY_HEX T4_S T4_NS -> "<status> <stratum> <offset_ns> <delay_ns>"
 *   netproto_cli http-parse < response            -> "<result> <status> <bytes> <sha256> <chunked>"
 */
#include <netproto/netproto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_hex(const uint8_t* bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
    {
        printf("%02x", bytes[i]);
    }
}

static size_t parse_hex(const char* text, uint8_t* out, size_t capacity)
{
    size_t size = strlen(text) / 2;
    if (size > capacity || np_hex_parse(text, 2 * size, out, size) < 0)
    {
        fprintf(stderr, "bad hex\n");
        exit(2);
    }
    return size;
}

static void report(enum np_dhcp_event event, struct np_dhcp_client* c, struct np_dhcp_output* out)
{
    char text[512];
    struct np_text t;
    switch (event)
    {
        case NP_DHCP_EVENT_SEND:
            np_text_init(&t, text, sizeof(text));
            np_text_ipv4(&t, out->destination);
            printf("SEND %s ", text);
            print_hex(out->bytes, out->size);
            printf("\n");
            break;
        case NP_DHCP_EVENT_BOUND:
            np_text_init(&t, text, sizeof(text));
            np_text_ipv4(&t, c->lease.address);
            np_text_char(&t, '/');
            np_text_u64(&t, c->lease.prefix);
            np_text_str(&t, " server ");
            np_text_ipv4(&t, c->lease.server);
            if (c->lease.router_count)
            {
                np_text_str(&t, " router ");
                np_text_ipv4(&t, c->lease.routers[0]);
            }
            if (c->lease.dns_count)
            {
                np_text_str(&t, " dns ");
                np_text_ipv4(&t, c->lease.dns[0]);
            }
            if (c->lease.ntp_count)
            {
                np_text_str(&t, " ntp ");
                np_text_ipv4(&t, c->lease.ntp[0]);
            }
            np_text_str(&t, " domain ");
            np_text_str(&t, c->lease.domain[0] ? c->lease.domain : "-");
            np_text_str(&t, " lease ");
            np_text_u64(&t, c->lease.lease_s);
            np_text_str(&t, " t1 ");
            np_text_u64(&t, c->lease.t1_s);
            np_text_str(&t, " t2 ");
            np_text_u64(&t, c->lease.t2_s);
            printf("BOUND %s\n", text);
            break;
        case NP_DHCP_EVENT_NAK:
            printf("NAK\n");
            break;
        case NP_DHCP_EVENT_EXPIRED:
            printf("EXPIRED\n");
            break;
        case NP_DHCP_EVENT_FAILED:
            printf("FAILED\n");
            break;
        default:
            break;
    }
}

static int dhcp_session(char** argv)
{
    uint8_t mac[6];
    if (np_mac_parse(argv[0], strlen(argv[0]), mac) < 0)
    {
        return 2;
    }
    struct np_dhcp_client c;
    struct np_dhcp_output out;
    uint64_t now = 0;
    np_dhcp_client_init(&c, mac, (uint32_t)strtoul(argv[1], NULL, 0), now);
    c.base_ms = strtoull(argv[2], NULL, 0);
    c.max_attempts = (unsigned)strtoul(argv[3], NULL, 0);
    char line[4096];
    for (;;)
    {
        enum np_dhcp_event event = np_dhcp_client_poll(&c, now, &out);
        report(event, &c, &out);
        printf("WAIT %llu %s\n", (unsigned long long)np_dhcp_client_wait_ms(&c, now), np_dhcp_state_name(c.state));
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin) || !strncmp(line, "QUIT", 4))
        {
            return 0;
        }
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "TICK ", 5))
        {
            now += strtoull(line + 5, NULL, 0);
        }
        else if (!strncmp(line, "RECV ", 5))
        {
            uint8_t bytes[NP_DHCP_MESSAGE_MAX + 64];
            size_t size = parse_hex(line + 5, bytes, sizeof(bytes));
            report(np_dhcp_client_receive(&c, now, bytes, size, &out), &c, &out);
        }
        else
        {
            return 2;
        }
    }
}

static void collect(void* context, const uint8_t* bytes, size_t size)
{
    np_sha256_update(context, bytes, size);
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return 2;
    }
    const char* command = argv[1];
    if (!strcmp(command, "dhcp-session") && argc == 6)
    {
        return dhcp_session(argv + 2);
    }
    if (!strcmp(command, "dns-query") && argc == 5)
    {
        uint8_t query[NP_DNS_MESSAGE_MAX];
        int size = np_dns_query_build(
            (uint16_t)strtoul(argv[2], NULL, 0),
            argv[3],
            (uint16_t)strtoul(argv[4], NULL, 0),
            query,
            sizeof(query)
        );
        if (size < 0)
        {
            return 1;
        }
        print_hex(query, (size_t)size);
        printf("\n");
        return 0;
    }
    if (!strcmp(command, "dns-parse") && argc == 6)
    {
        uint8_t reply[NP_DNS_MESSAGE_MAX];
        size_t size = parse_hex(argv[5], reply, sizeof(reply));
        struct np_dns_answer answer;
        np_dns_response_parse(
            reply,
            size,
            (uint16_t)strtoul(argv[2], NULL, 0),
            argv[3],
            (uint16_t)strtoul(argv[4], NULL, 0),
            &answer
        );
        printf("%d %u %s", (int)answer.status, answer.ttl, answer.canonical);
        for (size_t i = 0; i < answer.count; ++i)
        {
            char text[64];
            struct np_text t;
            np_text_init(&t, text, sizeof(text));
            if (answer.addresses[i].family == 6)
            {
                np_text_ipv6(&t, answer.addresses[i].bytes);
            }
            else
            {
                np_text_ipv4(&t, answer.addresses[i].bytes);
            }
            printf(" %s", text);
        }
        printf("\n");
        return 0;
    }
    if (!strcmp(command, "ntp-request") && argc == 4)
    {
        uint8_t packet[NP_NTP_PACKET];
        np_ntp_request_build(packet, np_ntp_from_unix(strtoll(argv[2], NULL, 0), (uint32_t)strtoul(argv[3], NULL, 0)));
        print_hex(packet, sizeof(packet));
        printf("\n");
        return 0;
    }
    if (!strcmp(command, "ntp-parse") && argc == 6)
    {
        uint8_t sent[NP_NTP_PACKET], reply[128];
        parse_hex(argv[2], sent, sizeof(sent));
        size_t size = parse_hex(argv[3], reply, sizeof(reply));
        uint64_t t1 = 0;
        for (unsigned i = 0; i < 8; ++i)
        {
            t1 = t1 << 8 | sent[40 + i];
        }
        struct np_ntp_reply r;
        np_ntp_response_parse(reply, size, t1, &r);
        int64_t offset = 0, delay = 0;
        uint64_t t4 = np_ntp_from_unix(strtoll(argv[4], NULL, 0), (uint32_t)strtoul(argv[5], NULL, 0));
        if (r.status == NP_NTP_OK)
        {
            np_ntp_offset(t1, r.receive, r.transmit, t4, &offset, &delay);
        }
        printf("%d %u %lld %lld\n", (int)r.status, r.stratum, (long long)offset, (long long)delay);
        return 0;
    }
    if (!strcmp(command, "http-parse") && argc == 2)
    {
        struct np_sha256 hash;
        struct np_http_parser parser;
        np_sha256_init(&hash);
        np_http_parser_init(&parser, collect, &hash);
        enum np_http_status status = NP_HTTP_MORE;
        uint8_t buffer[1000];
        size_t got;
        while (status == NP_HTTP_MORE && (got = fread(buffer, 1, sizeof(buffer), stdin)) > 0)
        {
            status = np_http_feed(&parser, buffer, got);
        }
        if (status == NP_HTTP_MORE)
        {
            status = np_http_finish(&parser);
        }
        uint8_t digest[32];
        np_sha256_final(&hash, digest);
        printf(
            "%s %u %llu ",
            status == NP_HTTP_DONE ? "done" : parser.error,
            parser.status,
            (unsigned long long)parser.body_bytes
        );
        print_hex(digest, 32);
        printf(" %d\n", parser.chunked);
        return 0;
    }
    fprintf(stderr, "unknown command\n");
    return 2;
}
