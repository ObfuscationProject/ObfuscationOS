/* Hosted unit tests for lib/netproto (scope=model: no sockets, no guest).
 * Run by tests/tools/test_netproto.py with ASan and UBSan. */
#include <netproto/netproto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            ++failures;                                                                                                \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition);                              \
        }                                                                                                              \
    } while (0)

static void hex_of(const uint8_t* bytes, size_t size, char* out)
{
    struct np_text t;
    np_text_init(&t, out, 2 * size + 1);
    np_text_hex(&t, bytes, size);
}

/* ---- text ------------------------------------------------------------------ */

static const char* ipv6_text(const char* input)
{
    static char out[64];
    uint8_t address[16];
    struct np_text t;
    if (np_ipv6_parse(input, strlen(input), address) < 0)
    {
        return "invalid";
    }
    np_text_init(&t, out, sizeof(out));
    np_text_ipv6(&t, address);
    return out;
}

static void test_text(void)
{
    uint8_t a[4], mac[6];
    char buffer[64];
    struct np_text t;
    CHECK(np_ipv4_parse("192.0.2.1", 9, a) == 0 && a[0] == 192 && a[3] == 1);
    CHECK(np_ipv4_parse("0.0.0.0", 7, a) == 0);
    CHECK(np_ipv4_parse("192.0.2.01", 10, a) < 0);
    CHECK(np_ipv4_parse("256.0.0.1", 9, a) < 0);
    CHECK(np_ipv4_parse("1.2.3", 5, a) < 0);
    CHECK(np_ipv4_parse("1.2.3.4.", 8, a) < 0);
    CHECK(np_ipv4_parse("1.2.3.4 ", 8, a) < 0);
    unsigned prefix;
    CHECK(np_ipv4_prefix_parse("10.1.2.3/8", 10, a, &prefix) == 0 && prefix == 8 && a[0] == 10);
    CHECK(np_ipv4_prefix_parse("10.1.2.3/33", 11, a, &prefix) < 0);
    CHECK(!strcmp(ipv6_text("2001:db8:0:0:0:0:0:1"), "2001:db8::1"));
    CHECK(!strcmp(ipv6_text("2001:DB8::"), "2001:db8::"));
    CHECK(!strcmp(ipv6_text("::"), "::"));
    CHECK(!strcmp(ipv6_text("::1"), "::1"));
    CHECK(!strcmp(ipv6_text("fe80::11:22ff:fe33:4455"), "fe80::11:22ff:fe33:4455"));
    CHECK(!strcmp(ipv6_text("2001:db8:0:1:0:0:0:1"), "2001:db8:0:1::1"));
    CHECK(!strcmp(ipv6_text("2001:0:0:1:0:0:0:1"), "2001:0:0:1::1"));
    CHECK(!strcmp(ipv6_text("1:0:0:2:0:0:3:4"), "1::2:0:0:3:4"));
    CHECK(!strcmp(ipv6_text("1:2:3:4:5:6:7:0"), "1:2:3:4:5:6:7:0"));
    CHECK(!strcmp(ipv6_text("::ffff:192.0.2.1"), "::ffff:c000:201"));
    CHECK(!strcmp(ipv6_text("1:::2"), "invalid"));
    CHECK(!strcmp(ipv6_text("1::2::3"), "invalid"));
    CHECK(!strcmp(ipv6_text("1:2:3:4:5:6:7:8:9"), "invalid"));
    CHECK(!strcmp(ipv6_text("12345::"), "invalid"));
    CHECK(!strcmp(ipv6_text(":1::"), "invalid"));
    CHECK(!strcmp(ipv6_text("1:"), "invalid"));
    CHECK(!strcmp(ipv6_text("1:2:3:4:5:6:7::8"), "invalid"));
    CHECK(np_mac_parse("02:11:22:33:44:55", 17, mac) == 0 && mac[0] == 2 && mac[5] == 0x55);
    CHECK(np_mac_parse("02:11:22:33:44:5", 16, mac) < 0);
    np_text_init(&t, buffer, sizeof(buffer));
    np_text_mac(&t, mac);
    CHECK(!strcmp(buffer, "02:11:22:33:44:55"));
    np_text_init(&t, buffer, sizeof(buffer));
    np_text_fixed(&t, -1234567, 3);
    np_text_char(&t, ' ');
    np_text_fixed(&t, 5, 3);
    np_text_char(&t, ' ');
    np_text_i64(&t, INT64_MIN);
    CHECK(!strcmp(buffer, "-1234.567 +0.005 -9223372036854775808"));
    np_text_init(&t, buffer, 4);
    np_text_str(&t, "abcd");
    CHECK(t.overflow && t.size == 0 && buffer[0] == 0);
    uint64_t value;
    CHECK(np_u64_parse("18446744073709551615", 20, UINT64_MAX, &value) == 0 && value == UINT64_MAX);
    CHECK(np_u64_parse("18446744073709551616", 20, UINT64_MAX, &value) < 0);
    CHECK(np_u64_parse("", 0, 10, &value) < 0);
    CHECK(np_u64_parse("9", 1, 5, &value) < 0 && np_u64_parse("5", 1, 5, &value) == 0 && value == 5);
    uint8_t mask[4] = {255, 255, 255, 0};
    CHECK(np_ipv4_mask_prefix(mask) == 24);
    mask[3] = 1;
    CHECK(np_ipv4_mask_prefix(mask) == -1);
    CHECK(np_ipv4_mask(0) == 0 && np_ipv4_mask(32) == 0xffffffffu && np_ipv4_mask(20) == 0xfffff000u);
}

static void test_names(void)
{
    char name[NP_NAME_MAX + 1];
    CHECK(np_name_normalize("Files.Example.TEST.", 19, name) == 18 && !strcmp(name, "files.example.test"));
    CHECK(np_name_normalize("a-b.c", 5, name) == 5);
    CHECK(np_name_normalize("-a.c", 4, name) < 0);
    CHECK(np_name_normalize("a-.c", 4, name) < 0);
    CHECK(np_name_normalize("a..c", 4, name) < 0);
    CHECK(np_name_normalize(".", 1, name) < 0);
    CHECK(np_name_normalize("a_b", 3, name) < 0);
    char label[70];
    memset(label, 'a', 64);
    CHECK(np_name_normalize(label, 63, name) == 63);
    CHECK(np_name_normalize(label, 64, name) < 0);

    static const char hosts[] = "# comment\n"
                                "127.0.0.1 localhost\n"
                                "::1 localhost ip6-localhost\n"
                                "192.0.2.10   Files.Example.Test  files # trailing comment\n"
                                "bogus line here\n"
                                "2001:db8::10\tfiles.example.test\n"
                                "192.0.2.11 other.example.test";
    struct np_address found[NP_ADDRESSES_MAX];
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "localhost", 0, found, NP_ADDRESSES_MAX) == 2);
    CHECK(found[0].family == 4 && found[1].family == 6 && found[1].bytes[15] == 1);
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "files.example.test.", 4, found, NP_ADDRESSES_MAX) == 1);
    CHECK(found[0].bytes[3] == 10);
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "FILES.example.test", 6, found, NP_ADDRESSES_MAX) == 1);
    CHECK(found[0].bytes[15] == 0x10);
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "other.example.test", 0, found, NP_ADDRESSES_MAX) == 1);
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "line", 0, found, NP_ADDRESSES_MAX) == 0);
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "comment", 0, found, NP_ADDRESSES_MAX) == 0);
    CHECK(np_hosts_lookup(hosts, strlen(hosts), "localhost", 0, found, 1) == 1);

    static const char resolv[] = "# generated\n; also a comment\n"
                                 "nameserver 192.0.2.1\n"
                                 "nameserver 2001:db8::53\n"
                                 "nameserver not-an-address\n"
                                 "search example.test\n"
                                 "options ndots:1 timeout:3 attempts:4\n"
                                 "nameserver 192.0.2.2\n"
                                 "nameserver 192.0.2.3\n";
    struct np_resolv_conf conf;
    np_resolv_parse(resolv, strlen(resolv), &conf);
    CHECK(conf.count == 3 && conf.nameservers[0].family == 4 && conf.nameservers[1].family == 6);
    CHECK(conf.nameservers[2].bytes[3] == 2);
    CHECK(conf.timeout_s == 3 && conf.attempts == 4);
    np_resolv_parse("options timeout:0 attempts:9\n", 29, &conf);
    CHECK(conf.count == 0 && conf.timeout_s == 2 && conf.attempts == 2);
}

/* ---- DNS ------------------------------------------------------------------- */

struct dns_writer
{
    uint8_t bytes[NP_DNS_MESSAGE_MAX];
    size_t size;
};

static void w8(struct dns_writer* w, unsigned v)
{
    w->bytes[w->size++] = (uint8_t)v;
}

static void w16(struct dns_writer* w, unsigned v)
{
    w8(w, v >> 8);
    w8(w, v & 0xff);
}

static void w32(struct dns_writer* w, uint32_t v)
{
    w16(w, v >> 16);
    w16(w, v & 0xffff);
}

static void wname(struct dns_writer* w, const char* name)
{
    int n = np_dns_name_encode(name, w->bytes + w->size, sizeof(w->bytes) - w->size);
    if (n > 0)
    {
        w->size += (size_t)n;
    }
}

static void dns_header(struct dns_writer* w, unsigned id, unsigned flags, unsigned answers)
{
    w->size = 0;
    w16(w, id);
    w16(w, flags);
    w16(w, 1);
    w16(w, answers);
    w16(w, 0);
    w16(w, 0);
}

static void test_dns(void)
{
    uint8_t query[NP_DNS_MESSAGE_MAX];
    char hex[2 * NP_DNS_MESSAGE_MAX + 1];
    int size = np_dns_query_build(0x1234, "Files.Example.Test", NP_DNS_A, query, sizeof(query));
    CHECK(size == 12 + 20 + 4);
    hex_of(query, (size_t)size, hex);
    CHECK(!strcmp(
        hex,
        "123401000001000000000000"
        "0566696c6573076578616d706c650474657374"
        "00"
        "0001"
        "0001"
    ));
    CHECK(np_dns_query_build(1, "bad..name", NP_DNS_A, query, sizeof(query)) < 0);
    CHECK(np_dns_query_build(1, "files.example.test", NP_DNS_A, query, 30) < 0);

    struct np_dns_answer answer;
    struct dns_writer w;
    /* A reply with a compressed owner name and two addresses. */
    dns_header(&w, 0x1234, 0x8180, 2);
    wname(&w, "files.example.test");
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w16(&w, 0xc00c);
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w32(&w, 300);
    w16(&w, 4);
    w32(&w, 0xc0000264);
    w16(&w, 0xc00c);
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w32(&w, 60);
    w16(&w, 4);
    w32(&w, 0xc0000265);
    np_dns_response_parse(w.bytes, w.size, 0x1234, "FILES.example.test.", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_OK && answer.count == 2 && answer.ttl == 60);
    CHECK(
        answer.addresses[0].family == 4 && answer.addresses[0].bytes[3] == 100 && answer.addresses[1].bytes[3] == 101
    );
    /* A single wire label containing a dot is not two labels. A zero byte
     * inside a label cannot terminate the question name early either. */
    struct dns_writer other = w;
    other.bytes[12] = 13;
    other.bytes[18] = '.';
    np_dns_response_parse(other.bytes, other.size, 0x1234, "files.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MISMATCH && !answer.count);
    other.bytes[18] = 0;
    np_dns_response_parse(other.bytes, other.size, 0x1234, "files", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MISMATCH && !answer.count);
    /* Mismatches are ignored: wrong ID, a query (QR clear), another name or type. */
    np_dns_response_parse(w.bytes, w.size, 0x1235, "files.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MISMATCH);
    np_dns_response_parse(w.bytes, w.size, 0x1234, "other.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MISMATCH);
    np_dns_response_parse(w.bytes, w.size, 0x1234, "files.example.test", NP_DNS_AAAA, &answer);
    CHECK(answer.status == NP_DNS_MISMATCH);
    w.bytes[2] &= 0x7f;
    np_dns_response_parse(w.bytes, w.size, 0x1234, "files.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MISMATCH);
    w.bytes[2] |= 0x80;
    /* Truncation by length: the answer runs past the end. */
    np_dns_response_parse(w.bytes, w.size - 2, 0x1234, "files.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MALFORMED && answer.count == 0);
    /* Every single-byte truncation is refused or parsed, never overrun (ASan). */
    for (size_t cut = 0; cut < w.size; ++cut)
    {
        np_dns_response_parse(w.bytes, cut, 0x1234, "files.example.test", NP_DNS_A, &answer);
    }

    /* CNAME chain www -> alias -> files with AAAA at the end. */
    dns_header(&w, 7, 0x8180, 3);
    wname(&w, "www.example.test");
    w16(&w, NP_DNS_AAAA);
    w16(&w, 1);
    size_t alias_at;
    w16(&w, 0xc00c);
    w16(&w, NP_DNS_CNAME);
    w16(&w, 1);
    w32(&w, 120);
    w16(&w, 8);
    alias_at = w.size;
    w8(&w, 5);
    w.bytes[w.size++] = 'a';
    w.bytes[w.size++] = 'l';
    w.bytes[w.size++] = 'i';
    w.bytes[w.size++] = 'a';
    w.bytes[w.size++] = 's';
    w16(&w, 0xc010); /* alias + ".example.test" */
    w16(&w, (unsigned)(0xc000 | alias_at));
    w16(&w, NP_DNS_CNAME);
    w16(&w, 1);
    w32(&w, 90);
    w16(&w, 8);
    size_t files_at = w.size;
    w8(&w, 5);
    memcpy(w.bytes + w.size, "files", 5);
    w.size += 5;
    w16(&w, 0xc010);
    w16(&w, (unsigned)(0xc000 | files_at));
    w16(&w, NP_DNS_AAAA);
    w16(&w, 1);
    w32(&w, 200);
    w16(&w, 16);
    static const uint8_t six[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0};
    memcpy(w.bytes + w.size, six, 16);
    w.size += 16;
    np_dns_response_parse(w.bytes, w.size, 7, "www.example.test", NP_DNS_AAAA, &answer);
    CHECK(answer.status == NP_DNS_OK && answer.count == 1 && answer.addresses[0].family == 6);
    CHECK(!memcmp(answer.addresses[0].bytes, six, 16) && answer.ttl == 90);
    CHECK(!strcmp(answer.canonical, "files.example.test"));
    for (size_t cut = 0; cut < w.size; ++cut)
    {
        np_dns_response_parse(w.bytes, cut, 7, "www.example.test", NP_DNS_AAAA, &answer);
    }

    /* A CNAME loop is refused after eight links. */
    dns_header(&w, 8, 0x8180, 1);
    wname(&w, "loop.example.test");
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w16(&w, 0xc00c);
    w16(&w, NP_DNS_CNAME);
    w16(&w, 1);
    w32(&w, 1);
    w16(&w, 2);
    w16(&w, 0xc00c);
    np_dns_response_parse(w.bytes, w.size, 8, "loop.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MALFORMED);

    /* Forward and self pointers are refused (no unbounded walks). */
    dns_header(&w, 9, 0x8180, 1);
    wname(&w, "files.example.test");
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    size_t self = w.size;
    w16(&w, (unsigned)(0xc000 | self));
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w32(&w, 1);
    w16(&w, 4);
    w32(&w, 1);
    np_dns_response_parse(w.bytes, w.size, 9, "files.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MALFORMED);

    /* RCODEs, TC and NODATA. */
    dns_header(&w, 10, 0x8183, 0);
    wname(&w, "missing.example.test");
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    np_dns_response_parse(w.bytes, w.size, 10, "missing.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_NXDOMAIN && answer.rcode == 3);
    w.bytes[3] = 0x82;
    np_dns_response_parse(w.bytes, w.size, 10, "missing.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_SERVFAIL);
    w.bytes[3] = 0x80;
    np_dns_response_parse(w.bytes, w.size, 10, "missing.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_NODATA);
    w.bytes[2] |= 0x02;
    np_dns_response_parse(w.bytes, w.size, 10, "missing.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_TRUNCATED);
    /* An A record of the wrong size is malformed. */
    dns_header(&w, 11, 0x8180, 1);
    wname(&w, "files.example.test");
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w16(&w, 0xc00c);
    w16(&w, NP_DNS_A);
    w16(&w, 1);
    w32(&w, 1);
    w16(&w, 3);
    w8(&w, 1);
    w8(&w, 2);
    w8(&w, 3);
    np_dns_response_parse(w.bytes, w.size, 11, "files.example.test", NP_DNS_A, &answer);
    CHECK(answer.status == NP_DNS_MALFORMED);
}

/* ---- DHCP ------------------------------------------------------------------ */

static const uint8_t client_mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
static const uint8_t server_ip[4] = {192, 0, 2, 1};
static const uint8_t offered_ip[4] = {192, 0, 2, 50};

static size_t server_reply(uint8_t type, uint32_t xid, const uint8_t yiaddr[4], uint32_t lease, uint8_t* out)
{
    struct np_dhcp_message m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.xid = xid;
    m.flags = 0x8000;
    memcpy(m.yiaddr, yiaddr, 4);
    memcpy(m.chaddr, client_mac, 6);
    m.has_server_id = 1;
    memcpy(m.server_id, server_ip, 4);
    m.has_lease = 1;
    m.lease_s = lease;
    m.has_mask = 1;
    m.mask[0] = m.mask[1] = m.mask[2] = 255;
    m.router_count = 1;
    memcpy(m.routers[0], server_ip, 4);
    m.dns_count = 2;
    memcpy(m.dns[0], server_ip, 4);
    m.dns[1][0] = 192;
    m.dns[1][3] = 53;
    m.ntp_count = 1;
    memcpy(m.ntp[0], server_ip, 4);
    memcpy(m.domain, "example.test", 13);
    int size = np_dhcp_build_reply(&m, out, NP_DHCP_MESSAGE_MAX);
    return size < 0 ? 0 : (size_t)size;
}

static void test_dhcp_codec(void)
{
    struct np_dhcp_message m, parsed;
    uint8_t bytes[NP_DHCP_MESSAGE_MAX];
    memset(&m, 0, sizeof(m));
    m.type = NP_DHCP_DISCOVER;
    m.xid = 0xdeadbeef;
    m.flags = 0x8000;
    memcpy(m.chaddr, client_mac, 6);
    int size = np_dhcp_build(&m, bytes, sizeof(bytes));
    CHECK(size == (int)NP_DHCP_MESSAGE_MIN);
    CHECK(bytes[0] == 1 && bytes[1] == 1 && bytes[2] == 6 && bytes[4] == 0xde && bytes[7] == 0xef);
    CHECK(bytes[10] == 0x80 && bytes[11] == 0 && !memcmp(bytes + 28, client_mac, 6));
    CHECK(bytes[236] == 99 && bytes[237] == 130 && bytes[238] == 83 && bytes[239] == 99);
    CHECK(bytes[240] == 53 && bytes[241] == 1 && bytes[242] == 1);
    CHECK(bytes[243] == 61 && bytes[244] == 7 && bytes[245] == 1 && !memcmp(bytes + 246, client_mac, 6));
    CHECK(np_dhcp_parse(bytes, (size_t)size, &parsed) == 0 && parsed.op == 1 && parsed.type == NP_DHCP_DISCOVER);
    CHECK(
        parsed.xid == 0xdeadbeef && parsed.parameter_count == 9 && parsed.parameters[1] == 121
        && parsed.parameters[2] == 3
    );
    CHECK(np_dhcp_build(&m, bytes, 299) < 0);
    m.type = NP_DHCP_OFFER;
    CHECK(np_dhcp_build(&m, bytes, sizeof(bytes)) < 0);

    size_t reply = server_reply(NP_DHCP_ACK, 77, offered_ip, 3600, bytes);
    CHECK(reply >= NP_DHCP_MESSAGE_MIN);
    CHECK(np_dhcp_parse(bytes, reply, &parsed) == 0 && parsed.op == 2 && parsed.type == NP_DHCP_ACK);
    CHECK(parsed.has_server_id && !memcmp(parsed.server_id, server_ip, 4) && parsed.lease_s == 3600);
    CHECK(parsed.dns_count == 2 && parsed.dns[1][3] == 53 && parsed.router_count == 1 && parsed.ntp_count == 1);
    CHECK(!strcmp(parsed.domain, "example.test") && np_ipv4_mask_prefix(parsed.mask) == 24);
    /* Missing END, bad cookie, short options are refused. */
    uint8_t broken[NP_DHCP_MESSAGE_MAX];
    memcpy(broken, bytes, reply);
    broken[236] = 0;
    CHECK(np_dhcp_parse(broken, reply, &parsed) < 0);
    CHECK(np_dhcp_parse(bytes, 239, &parsed) < 0);
    for (size_t cut = 240; cut < reply; ++cut)
    {
        np_dhcp_parse(bytes, cut, &parsed);
    }
    memcpy(broken, bytes, reply);
    broken[243] = 200; /* the server-identifier length runs past the end */
    CHECK(np_dhcp_parse(broken, 250, &parsed) < 0);

    /* Option overload: DNS servers continue in `file`, the domain in `sname`;
     * a repeated router option concatenates (RFC 3396). */
    uint8_t over[NP_DHCP_MESSAGE_MAX];
    memset(over, 0, sizeof(over));
    over[0] = 2;
    over[1] = 1;
    over[2] = 6;
    over[7] = 9;
    memcpy(over + 236, (const uint8_t[]){99, 130, 83, 99}, 4);
    static const uint8_t main_options[] = {53, 1,   5, 52, 1, 3, 6, 4,   192, 0, 2,   1,  3,
                                           4,  192, 0, 2,  1, 3, 4, 192, 0,   2, 254, 255};
    memcpy(over + 240, main_options, sizeof(main_options));
    static const uint8_t file_options[] = {6, 4, 192, 0, 2, 2, 51, 4, 0, 0, 0, 60, 255};
    memcpy(over + 108, file_options, sizeof(file_options));
    static const uint8_t sname_options[] = {15, 4, 't', 'e', 's', 't', 255};
    memcpy(over + 44, sname_options, sizeof(sname_options));
    CHECK(np_dhcp_parse(over, 300, &parsed) == 0);
    CHECK(parsed.type == NP_DHCP_ACK && parsed.dns_count == 2 && parsed.dns[1][3] == 2 && parsed.lease_s == 60);
    CHECK(parsed.router_count == 2 && parsed.routers[1][3] == 254 && !strcmp(parsed.domain, "test"));
    /* Split a non-octet prefix across option areas. */
    memcpy(over + 240 + sizeof(main_options) - 1, (uint8_t[]){121, 3, 19, 198, 51, 255}, 6);
    memcpy(over + 108 + sizeof(file_options) - 1, (uint8_t[]){121, 5, 127, 192, 0, 2, 1, 255}, 8);
    CHECK(!np_dhcp_parse(over, 300, &parsed) && parsed.route_count == 1 && parsed.routes[0].destination[2] == 96);
    over[240 + sizeof(main_options) + 1] = 33;
    CHECK(np_dhcp_parse(over, 300, &parsed) < 0);
    over[240 + sizeof(main_options) + 1] = 32;
    CHECK(np_dhcp_parse(over, 300, &parsed) < 0);
    over[240 + sizeof(main_options) - 1] = 255;
    over[108 + sizeof(file_options) - 1] = 0; /* `file` without END */
    memset(over + 108 + sizeof(file_options) - 1, 0, 128 - sizeof(file_options) + 1);
    CHECK(np_dhcp_parse(over, 300, &parsed) < 0);
}

static void test_dhcp_client(void)
{
    struct np_dhcp_client c;
    struct np_dhcp_output out;
    struct np_dhcp_message m;
    uint8_t reply[NP_DHCP_MESSAGE_MAX];
    uint64_t now = 1000;
    np_dhcp_client_init(&c, client_mac, 42, now);
    CHECK(c.state == NP_DHCP_INIT);
    CHECK(np_dhcp_client_poll(&c, now, &out) == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_SELECTING);
    CHECK(np_dhcp_parse(out.bytes, out.size, &m) == 0 && m.type == NP_DHCP_DISCOVER && m.xid == c.xid);
    CHECK(out.destination[0] == 255 && m.flags == 0x8000);
    uint32_t xid = c.xid;
    /* Retransmission: 4 s +-1 s, then 8 s +-1 s. */
    uint64_t first = np_dhcp_client_wait_ms(&c, now);
    CHECK(first >= 3000 && first <= 5000);
    CHECK(np_dhcp_client_poll(&c, now + first - 1, &out) == NP_DHCP_EVENT_NONE);
    now += first;
    CHECK(np_dhcp_client_poll(&c, now, &out) == NP_DHCP_EVENT_SEND);
    CHECK(np_dhcp_parse(out.bytes, out.size, &m) == 0 && m.xid == xid && m.secs == first / 1000);
    uint64_t second = np_dhcp_client_wait_ms(&c, now);
    CHECK(second >= 7000 && second <= 9000);
    /* Foreign replies are ignored: another xid, another client. */
    size_t size = server_reply(NP_DHCP_OFFER, xid + 1, offered_ip, 3600, reply);
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_NONE);
    size = server_reply(NP_DHCP_OFFER, xid, offered_ip, 3600, reply);
    reply[33] ^= 1;
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_NONE);
    reply[33] ^= 1;
    reply[19] = 255;
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_NONE);
    memcpy(reply + 243, (uint8_t[]){6, 3, 192, 0, 2, 255}, 6);
    CHECK(np_dhcp_parse(reply, size, &m) < 0);
    /* An ACK in SELECTING is not an offer. */
    size_t ack = server_reply(NP_DHCP_ACK, xid, offered_ip, 3600, reply);
    CHECK(np_dhcp_client_receive(&c, now, reply, ack, &out) == NP_DHCP_EVENT_NONE);
    size = server_reply(NP_DHCP_OFFER, xid, offered_ip, 3600, reply);
    now += 100;
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_REQUESTING);
    CHECK(np_dhcp_parse(out.bytes, out.size, &m) == 0 && m.type == NP_DHCP_REQUEST && m.xid == xid);
    CHECK(
        m.has_requested && !memcmp(m.requested, offered_ip, 4) && m.has_server_id && !memcmp(m.server_id, server_ip, 4)
    );
    CHECK(out.destination[0] == 255);
    uint64_t requested_at = now;
    /* A NAK from another server than the selected one is ignored. */
    size = server_reply(NP_DHCP_NAK, xid, (const uint8_t[]){0, 0, 0, 0}, 0, reply);
    reply[245] = 9; /* server identifier option follows type: 53,1,6, 54,4,a.b.c.d */
    CHECK(reply[243] == 54);
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_NONE);
    /* ACK for another address is ignored; the right ACK binds. */
    size = server_reply(NP_DHCP_ACK, xid, server_ip, 3600, reply);
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_NONE);
    size = server_reply(NP_DHCP_ACK, xid, offered_ip, 100, reply);
    now += 50;
    CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_BOUND && c.state == NP_DHCP_BOUND);
    CHECK(!memcmp(c.lease.address, offered_ip, 4) && c.lease.prefix == 24 && c.lease.dns_count == 2);
    /* Replug with a single millisecond left on the lease. The next
     * retransmission is seconds away, but the address must expire first. */
    struct np_dhcp_client replug = c;
    uint64_t end = requested_at + 100000;
    CHECK(!np_dhcp_client_confirm(&replug, end - 1));
    CHECK(np_dhcp_client_poll(&replug, end - 1, &out) == NP_DHCP_EVENT_SEND);
    CHECK(np_dhcp_client_wait_ms(&replug, end - 1) == 1);
    CHECK(!np_dhcp_client_wait_ms(&replug, end));
    CHECK(np_dhcp_client_poll(&replug, end, &out) == NP_DHCP_EVENT_EXPIRED);
    struct np_dhcp_client conflict = c;
    CHECK(np_dhcp_client_receive(&conflict, now, reply, ack, &out) == NP_DHCP_EVENT_NONE);
    CHECK(!np_dhcp_decline(&conflict, now, &out));
    CHECK(!np_dhcp_parse(out.bytes, out.size, &m) && m.type == NP_DHCP_DECLINE && m.has_requested && m.has_server_id);
    CHECK(!memcmp(m.requested, offered_ip, 4) && !memcmp(m.server_id, server_ip, 4) && !m.flags && !m.ciaddr[0]);
    CHECK(!memcmp(out.destination, (uint8_t[]){255, 255, 255, 255}, 4));
    CHECK(np_dhcp_client_poll(&conflict, now + 9999, &out) == NP_DHCP_EVENT_NONE);
    CHECK(np_dhcp_client_poll(&conflict, now + 10000, &out) == NP_DHCP_EVENT_SEND && conflict.xid != xid);
    CHECK(np_dhcp_client_receive(&conflict, now + 10001, reply, ack, &out) == NP_DHCP_EVENT_NONE);
    CHECK(c.lease.lease_s == 100 && c.lease.t1_s == 50 && c.lease.t2_s == 87 && c.lease.acquired_ms == requested_at);
    CHECK(!strcmp(c.lease.domain, "example.test") && c.lease.ntp_count == 1);
    /* T1: unicast renewal to the server with ciaddr. */
    CHECK(np_dhcp_client_wait_ms(&c, now) == requested_at + 50000 - now);
    CHECK(np_dhcp_client_poll(&c, requested_at + 49999, &out) == NP_DHCP_EVENT_NONE);
    now = requested_at + 50000;
    CHECK(np_dhcp_client_poll(&c, now, &out) == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_RENEWING);
    CHECK(
        np_dhcp_parse(out.bytes, out.size, &m) == 0 && m.type == NP_DHCP_REQUEST && !m.has_requested && !m.has_server_id
    );
    CHECK(!memcmp(m.ciaddr, offered_ip, 4) && !memcmp(out.destination, server_ip, 4) && m.flags == 0);
    /* Next renewal transmission: half of the 37 s until T2, floored at the remainder (37 s < 60 s). */
    CHECK(np_dhcp_client_wait_ms(&c, now) == 37000);
    /* T2: broadcast rebinding. */
    now = requested_at + 87000;
    size = server_reply(NP_DHCP_ACK, c.xid, offered_ip, 100, reply);
    reply[248] ^= 1;
    CHECK(np_dhcp_client_receive(&c, now - 1, reply, size, &out) == NP_DHCP_EVENT_NONE);
    CHECK(np_dhcp_client_receive(&c, requested_at + 100000, reply, size, &out) == NP_DHCP_EVENT_NONE);
    CHECK(np_dhcp_client_poll(&c, now, &out) == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_REBINDING);
    CHECK(np_dhcp_parse(out.bytes, out.size, &m) == 0 && out.destination[0] == 255 && !memcmp(m.ciaddr, offered_ip, 4));
    /* A rebinding ACK renews the lease from the time of that request. */
    size = server_reply(NP_DHCP_ACK, c.xid, offered_ip, 100, reply);
    struct np_dhcp_client late = c;
    CHECK(np_dhcp_client_receive(&late, requested_at + 100000, reply, size, &out) == NP_DHCP_EVENT_NONE);
    reply[248] ^= 1;
    CHECK(np_dhcp_client_receive(&c, now + 10, reply, size, &out) == NP_DHCP_EVENT_BOUND);
    CHECK(c.lease.server[3] == reply[248]);
    CHECK(c.lease.acquired_ms == now && c.state == NP_DHCP_BOUND);
    /* Without answers the lease expires and the client restarts. */
    uint64_t base = c.lease.acquired_ms;
    CHECK(np_dhcp_client_poll(&c, base + 50000, &out) == NP_DHCP_EVENT_SEND);
    CHECK(np_dhcp_client_poll(&c, base + 87000, &out) == NP_DHCP_EVENT_SEND);
    CHECK(np_dhcp_client_poll(&c, base + 100000, &out) == NP_DHCP_EVENT_EXPIRED && c.state == NP_DHCP_INIT);
    CHECK(np_dhcp_client_poll(&c, base + 100000, &out) == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_SELECTING);
    /* A NAK while renewing restarts. */
    size = server_reply(NP_DHCP_OFFER, c.xid, offered_ip, 100, reply);
    CHECK(np_dhcp_client_receive(&c, base + 100001, reply, size, &out) == NP_DHCP_EVENT_SEND);
    size = server_reply(NP_DHCP_NAK, c.xid, (const uint8_t[]){0, 0, 0, 0}, 0, reply);
    CHECK(np_dhcp_client_receive(&c, base + 100002, reply, size, &out) == NP_DHCP_EVENT_NAK && c.state == NP_DHCP_INIT);

    /* Bounded attempts: FAILED after max_attempts unanswered DISCOVERs. */
    np_dhcp_client_init(&c, client_mac, 7, 0);
    c.base_ms = 1000;
    c.max_attempts = 3;
    now = 0;
    unsigned sent = 0;
    enum np_dhcp_event event;
    for (int i = 0; i < 20; ++i)
    {
        event = np_dhcp_client_poll(&c, now, &out);
        if (event == NP_DHCP_EVENT_SEND)
        {
            ++sent;
        }
        if (event == NP_DHCP_EVENT_FAILED)
        {
            break;
        }
        now += np_dhcp_client_wait_ms(&c, now);
    }
    CHECK(event == NP_DHCP_EVENT_FAILED && sent == 3 && c.state == NP_DHCP_FAILED);
    CHECK(now >= 1000 - 250 + 2000 - 250 + 4000 - 250 && now <= 1250 + 2250 + 4250);
    CHECK(np_dhcp_client_wait_ms(&c, now) == UINT64_MAX);

    /* A server that offers and then refuses, or never answers the REQUEST. */
    for (int silent = 0; silent < 2; ++silent)
    {
        np_dhcp_client_init(&c, client_mac, 7, 0);
        c.base_ms = 1000;
        c.max_attempts = 3;
        now = 0;
        sent = 0;
        do
        {
            event = np_dhcp_client_poll(&c, now, &out);
            if (event == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_SELECTING)
            {
                ++sent;
                size = server_reply(NP_DHCP_OFFER, c.xid, offered_ip, 100, reply);
                CHECK(np_dhcp_client_receive(&c, now, reply, size, &out) == NP_DHCP_EVENT_SEND);
                if (!silent)
                {
                    size = server_reply(NP_DHCP_NAK, c.xid, (const uint8_t[]){0, 0, 0, 0}, 0, reply);
                    event = np_dhcp_client_receive(&c, now, reply, size, &out);
                    CHECK(event == (sent < 3 ? NP_DHCP_EVENT_NAK : NP_DHCP_EVENT_FAILED));
                }
            }
            now += event == NP_DHCP_EVENT_FAILED ? 0 : np_dhcp_client_wait_ms(&c, now);
        } while (event != NP_DHCP_EVENT_FAILED && now < 100000);
        CHECK(event == NP_DHCP_EVENT_FAILED && sent == 3 && c.state == NP_DHCP_FAILED && c.refused == 3);
        CHECK(now >= 750 + 1750 && now < 60000);
    }
}

static void test_dhcp_confirm(void)
{
    struct np_dhcp_client c;
    struct np_dhcp_output out;
    struct np_dhcp_message m;
    uint8_t reply[NP_DHCP_MESSAGE_MAX];
    np_dhcp_client_init(&c, client_mac, 42, 0);
    CHECK(np_dhcp_client_confirm(&c, 0) == -1);
    CHECK(np_dhcp_client_poll(&c, 0, &out) == NP_DHCP_EVENT_SEND);
    size_t size = server_reply(NP_DHCP_OFFER, c.xid, offered_ip, 100, reply);
    CHECK(np_dhcp_client_receive(&c, 0, reply, size, &out) == NP_DHCP_EVENT_SEND);
    size = server_reply(NP_DHCP_ACK, c.xid, offered_ip, 100, reply);
    CHECK(np_dhcp_client_receive(&c, 0, reply, size, &out) == NP_DHCP_EVENT_BOUND);
    c.max_attempts = 3;
    const struct np_dhcp_client bound = c;

    CHECK(!np_dhcp_client_confirm(&c, 1000) && c.xid != bound.xid);
    CHECK(np_dhcp_client_poll(&c, 1000, &out) == NP_DHCP_EVENT_SEND && c.state == NP_DHCP_REBOOTING);
    CHECK(!np_dhcp_parse(out.bytes, out.size, &m) && m.type == NP_DHCP_REQUEST && !m.ciaddr[0] && m.flags == 0x8000);
    CHECK(m.has_requested && !memcmp(m.requested, offered_ip, 4) && !m.has_server_id && out.destination[0] == 255);
    /* Any server of the network may answer. */
    size = server_reply(NP_DHCP_ACK, c.xid, offered_ip, 100, reply);
    reply[248] ^= 1;
    CHECK(np_dhcp_client_receive(&c, 1001, reply, size, &out) == NP_DHCP_EVENT_BOUND && c.lease.acquired_ms == 1000);

    c = bound;
    CHECK(!np_dhcp_client_confirm(&c, 1000) && np_dhcp_client_poll(&c, 1000, &out) == NP_DHCP_EVENT_SEND);
    size = server_reply(NP_DHCP_NAK, c.xid, (const uint8_t[]){0, 0, 0, 0}, 0, reply);
    CHECK(np_dhcp_client_receive(&c, 1001, reply, size, &out) == NP_DHCP_EVENT_NAK && c.state == NP_DHCP_INIT);

    c = bound;
    CHECK(!np_dhcp_client_confirm(&c, 1000));
    uint64_t now = 1000;
    enum np_dhcp_event event;
    unsigned sent = 0;
    while ((event = np_dhcp_client_poll(&c, now, &out)) != NP_DHCP_EVENT_FAILED && now < 90000)
    {
        sent += event == NP_DHCP_EVENT_SEND;
        now += np_dhcp_client_wait_ms(&c, now);
    }
    CHECK(event == NP_DHCP_EVENT_FAILED && sent == 3);
    c = bound;
    CHECK(!np_dhcp_client_confirm(&c, 99999) && np_dhcp_client_poll(&c, 100000, &out) == NP_DHCP_EVENT_EXPIRED);
}

/* ---- NTP ------------------------------------------------------------------- */

static void test_ntp(void)
{
    CHECK(np_ntp_from_unix(0, 0) == (uint64_t)2208988800u << 32);
    CHECK(np_ntp_from_unix(1, 500000000) == ((uint64_t)2208988801u << 32 | 0x80000000u));
    int64_t seconds;
    uint32_t nanoseconds;
    np_ntp_to_unix((uint64_t)2208988800u << 32 | 0x40000000u, &seconds, &nanoseconds);
    CHECK(seconds == 0 && nanoseconds == 250000000);
    /* Era 1: 2036-02-07T06:28:16Z is NTP second 0 again. */
    CHECK(np_ntp_from_unix(2085978496, 0) == 0);
    np_ntp_to_unix(0, &seconds, &nanoseconds);
    CHECK(seconds == 2085978496 && nanoseconds == 0);
    np_ntp_to_unix(np_ntp_from_unix(1765280000, 123456789), &seconds, &nanoseconds);
    CHECK(seconds == 1765280000 && nanoseconds >= 123456788 && nanoseconds <= 123456789);
    np_ntp_to_unix(np_ntp_from_unix(4000000000, 0), &seconds, &nanoseconds);
    CHECK(seconds == 4000000000);

    uint8_t packet[NP_NTP_PACKET];
    uint64_t t1 = np_ntp_from_unix(1000, 0);
    np_ntp_request_build(packet, t1);
    CHECK(packet[0] == 0x23 && packet[1] == 0 && packet[40] == (uint8_t)(t1 >> 56) && packet[47] == 0);

    /* Server 2.5 s ahead, 100 ms each way, 10 ms processing. */
    uint64_t t2 = np_ntp_from_unix(1002, 600000000), t3 = np_ntp_from_unix(1002, 610000000);
    uint64_t t4 = np_ntp_from_unix(1000, 210000000);
    int64_t offset, delay;
    np_ntp_offset(t1, t2, t3, t4, &offset, &delay);
    CHECK(offset >= 2500000000 - 2 && offset <= 2500000000 + 2);
    CHECK(delay >= 200000000 - 2 && delay <= 200000000 + 2);
    /* Negative offset, across the era boundary. */
    t1 = np_ntp_from_unix(2085978495, 900000000);
    t2 = np_ntp_from_unix(2085978495, 0);
    t3 = t2;
    t4 = np_ntp_from_unix(2085978496, 100000000);
    np_ntp_offset(t1, t2, t3, t4, &offset, &delay);
    CHECK(offset >= -1000000000 - 2 && offset <= -1000000000 + 2);
    CHECK(delay >= 200000000 - 2 && delay <= 200000000 + 2);

    struct np_ntp_reply reply;
    uint8_t response[NP_NTP_PACKET];
    memset(response, 0, sizeof(response));
    response[0] = 0 << 6 | 4 << 3 | 4;
    response[1] = 1;
    memcpy(response + 12, "GPS", 3);
    uint64_t sent = np_ntp_from_unix(1000, 0);
    for (unsigned i = 0; i < 8; ++i)
    {
        response[24 + i] = (uint8_t)(sent >> (56 - 8 * i));
        response[32 + i] = response[40 + i] = (uint8_t)(t2 >> (56 - 8 * i));
    }
    np_ntp_response_parse(response, sizeof(response), sent, &reply);
    CHECK(reply.status == NP_NTP_OK && reply.stratum == 1 && reply.version == 4 && !strcmp(reply.kiss, "GPS"));
    CHECK(reply.transmit == t2 && reply.receive == t2 && reply.originate == sent);
    np_ntp_response_parse(response, sizeof(response), sent + 1, &reply);
    CHECK(reply.status == NP_NTP_MISMATCH);
    np_ntp_response_parse(response, 47, sent, &reply);
    CHECK(reply.status == NP_NTP_MALFORMED);
    response[0] = 3 << 6 | 4 << 3 | 4;
    np_ntp_response_parse(response, sizeof(response), sent, &reply);
    CHECK(reply.status == NP_NTP_UNSYNCHRONIZED);
    response[0] = 4 << 3 | 4;
    response[1] = 0;
    memcpy(response + 12, "RATE", 4);
    np_ntp_response_parse(response, sizeof(response), sent, &reply);
    CHECK(reply.status == NP_NTP_KISS && !strcmp(reply.kiss, "RATE"));
    response[1] = 2;
    response[0] = 4 << 3 | 3; /* a client-mode packet is not a reply */
    np_ntp_response_parse(response, sizeof(response), sent, &reply);
    CHECK(reply.status == NP_NTP_MISMATCH);
    response[0] = 3 << 3 | 4; /* NTPv3 servers are accepted */
    np_ntp_response_parse(response, sizeof(response), sent, &reply);
    CHECK(reply.status == NP_NTP_OK && reply.version == 3);
    memset(response + 40, 0, 8);
    np_ntp_response_parse(response, sizeof(response), sent, &reply);
    CHECK(reply.status == NP_NTP_UNSYNCHRONIZED);
}

/* ---- HTTP ------------------------------------------------------------------ */

struct body
{
    uint8_t bytes[256];
    size_t size;
};

static void collect(void* context, const uint8_t* bytes, size_t size)
{
    struct body* b = context;
    if (size > sizeof(b->bytes) - b->size)
    {
        size = sizeof(b->bytes) - b->size;
    }
    memcpy(b->bytes + b->size, bytes, size);
    b->size += size;
}

/* Feeds `text` in pieces of `step` bytes (0: all at once). */
static enum np_http_status feed(const char* text, size_t step, struct np_http_parser* p, struct body* b, int close)
{
    size_t size = strlen(text), at = 0;
    enum np_http_status status = NP_HTTP_MORE;
    memset(b, 0, sizeof(*b));
    np_http_parser_init(p, collect, b);
    while (at < size && status == NP_HTTP_MORE)
    {
        size_t take = step && step < size - at ? step : size - at;
        status = np_http_feed(p, (const uint8_t*)text + at, take);
        at += take;
    }
    if (status == NP_HTTP_MORE && close)
    {
        status = np_http_finish(p);
    }
    return status;
}

static void test_http(void)
{
    struct np_url url;
    char request[512];
    CHECK(np_url_parse("http://files.example.test/payload.bin", &url) == 0);
    CHECK(!strcmp(url.host, "files.example.test") && url.port == 80 && !strcmp(url.path, "/payload.bin"));
    CHECK(np_http_request_build(&url, request, sizeof(request)) > 0);
    CHECK(!strcmp(
        request,
        "GET /payload.bin HTTP/1.1\r\nHost: files.example.test\r\n"
        "User-Agent: ObfuscationOS-fetch/1\r\nAccept: */*\r\nConnection: close\r\n\r\n"
    ));
    CHECK(np_url_parse("http://[2001:db8:1::100]:8080", &url) == 0 && url.host_is_ipv6 && url.port == 8080);
    CHECK(!strcmp(url.host, "2001:db8:1::100") && !strcmp(url.path, "/"));
    CHECK(
        np_http_request_build(&url, request, sizeof(request)) > 0 && strstr(request, "Host: [2001:db8:1::100]:8080\r\n")
    );
    CHECK(np_url_parse("http://192.0.2.100?x=1#frag", &url) == 0 && !strcmp(url.path, "/?x=1"));
    CHECK(np_url_parse("https://example.test/", &url) < 0);
    CHECK(np_url_parse("http://exa mple.test/", &url) < 0);
    CHECK(np_url_parse("http://example.test:0/", &url) < 0);
    CHECK(np_url_parse("http://example.test:65536/", &url) < 0);
    CHECK(np_url_parse("http://[::1/", &url) < 0);
    CHECK(np_url_parse("http:///path", &url) < 0);
    CHECK(np_http_request_build(&url, request, 10) < 0);

    struct np_http_parser p;
    struct body b;
    static const char simple[] = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-Other:  value \r\n\r\nhelloTRAILING";
    for (size_t step = 0; step < 8; ++step)
    {
        CHECK(feed(simple, step, &p, &b, 0) == NP_HTTP_DONE);
        CHECK(p.status == 200 && !strcmp(p.reason, "OK") && b.size == 5 && !memcmp(b.bytes, "hello", 5));
    }
    static const char chunked[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 99\r\n\r\n"
                                  "4;ext=1\r\nWiki\r\n5\r\npedia\r\nE\r\n in\r\n\r\nchunks.\r\n0\r\nTrailer: x\r\n\r\n";
    for (size_t step = 0; step < 8; ++step)
    {
        CHECK(feed(chunked, step, &p, &b, 0) == NP_HTTP_DONE);
        CHECK(b.size == 23 && !memcmp(b.bytes, "Wikipedia in\r\n\r\nchunks.", 23));
    }
    CHECK(feed("HTTP/1.0 200 OK\r\n\r\nuntil close", 3, &p, &b, 1) == NP_HTTP_DONE && b.size == 11);
    CHECK(
        feed("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n", 1, &p, &b, 0)
            == NP_HTTP_DONE
        && p.status == 404
    );
    CHECK(feed("HTTP/1.1 204 No Content\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_DONE && p.status == 204);
    CHECK(feed("HTTP/1.1 200 OK\nContent-Length: 2\n\nok", 0, &p, &b, 0) == NP_HTTP_DONE && b.size == 2);
    CHECK(feed("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort", 0, &p, &b, 1) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 200 OK\r\nBad Header: x\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nZ\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nabX\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(
        feed("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nfffffffffffffffff\r\n", 0, &p, &b, 0)
        == NP_HTTP_ERROR
    );
    CHECK(feed("HTTP/2 200 OK\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    CHECK(feed("HTTP/1.1 20 OK\r\n\r\n", 0, &p, &b, 0) == NP_HTTP_ERROR);
    static char huge[NP_HTTP_HEADER_BYTES_MAX + 64];
    strcpy(huge, "HTTP/1.1 200 OK\r\n");
    while (strlen(huge) < NP_HTTP_HEADER_BYTES_MAX)
    {
        strcat(huge, "X-Fill: 0123456789abcdef0123456789\r\n");
    }
    CHECK(feed(huge, 0, &p, &b, 0) == NP_HTTP_ERROR);
}

/* ---- SHA-256 --------------------------------------------------------------- */

static const char* sha_hex(const void* bytes, size_t size, size_t repeat)
{
    static char out[65];
    struct np_sha256 h;
    uint8_t digest[32];
    np_sha256_init(&h);
    for (size_t i = 0; i < repeat; ++i)
    {
        np_sha256_update(&h, bytes, size);
    }
    np_sha256_final(&h, digest);
    hex_of(digest, 32, out);
    return out;
}

static void test_sha256(void)
{
    CHECK(!strcmp(sha_hex("", 0, 1), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(!strcmp(sha_hex("abc", 3, 1), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(!strcmp(
        sha_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, 1),
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
    ));
    CHECK(!strcmp(sha_hex("a", 1, 1000000), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

int main(void)
{
    test_text();
    test_names();
    test_dns();
    test_dhcp_codec();
    test_dhcp_client();
    test_dhcp_confirm();
    test_ntp();
    test_http();
    test_sha256();
    printf("netproto: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
