/* Network protocol codecs for the WT2.3 network services (netd, sntp, ip,
 * resolve, fetch). Pure functions over caller buffers: no system calls, no
 * allocation, no floating point and no stdio, so the same objects build for the
 * ten static-musl guest profiles and for the hosted unit tests
 * (tests/net/netproto_tests.c). Multi-byte wire fields are always assembled
 * byte by byte, so host byte order never matters. */
#ifndef NETPROTO_NETPROTO_H
#define NETPROTO_NETPROTO_H

#include <stddef.h>
#include <stdint.h>

/* ---- Text: addresses, numbers and a bounded string builder ---------------- */

struct np_text
{
    char* bytes;
    size_t capacity, size;
    int overflow;
};

void np_text_init(struct np_text* text, char* bytes, size_t capacity);
void np_text_str(struct np_text* text, const char* value);
void np_text_mem(struct np_text* text, const char* value, size_t size);
void np_text_char(struct np_text* text, char value);
void np_text_u64(struct np_text* text, uint64_t value);
void np_text_i64(struct np_text* text, int64_t value);
void np_text_hex(struct np_text* text, const uint8_t* bytes, size_t size);
/* Fixed-point decimal: value / 10^decimals with an explicit sign. */
void np_text_fixed(struct np_text* text, int64_t value, unsigned decimals);
void np_text_ipv4(struct np_text* text, const uint8_t address[4]);
void np_text_ipv6(struct np_text* text, const uint8_t address[16]);
void np_text_mac(struct np_text* text, const uint8_t mac[6]);

/* Strict dotted quad: four decimal octets 0-255 without leading zeros. */
int np_ipv4_parse(const char* bytes, size_t size, uint8_t address[4]);
/* RFC 4291 text form with at most one "::"; embedded IPv4 tails are accepted. */
int np_ipv6_parse(const char* bytes, size_t size, uint8_t address[16]);
/* "a.b.c.d/len" (len 0-32). */
int np_ipv4_prefix_parse(const char* bytes, size_t size, uint8_t address[4], unsigned* prefix);
int np_mac_parse(const char* bytes, size_t size, uint8_t mac[6]);
int np_u64_parse(const char* bytes, size_t size, uint64_t limit, uint64_t* value);
int np_hex_parse(const char* bytes, size_t size, uint8_t* out, size_t out_size);
uint32_t np_ipv4_mask(unsigned prefix);
/* Contiguous netmask to prefix length; -1 for a non-contiguous mask. */
int np_ipv4_mask_prefix(const uint8_t mask[4]);

/* ---- Host names, /etc/hosts and resolv.conf ------------------------------- */

#define NP_NAME_MAX 253u
/* Lower-case, drop one trailing dot, check RFC 1123 labels (1-63 letters,
 * digits and hyphens, no hyphen at a label edge). Returns the length or -1. */
int np_name_normalize(const char* bytes, size_t size, char name[NP_NAME_MAX + 1]);

struct np_address
{
    uint8_t family; /* 4 or 6 */
    uint8_t bytes[16];
};

#define NP_ADDRESSES_MAX 8u
/* Every address of `name` in an /etc/hosts text, in file order, filtered by
 * family (0 for both). Malformed lines are skipped as libc resolvers do.
 * Returns the number of addresses found (at most `capacity`). */
size_t np_hosts_lookup(
    const char* text,
    size_t size,
    const char* name,
    unsigned family,
    struct np_address* out,
    size_t capacity
);

#define NP_NAMESERVERS_MAX 3u

struct np_resolv_conf
{
    struct np_address nameservers[NP_NAMESERVERS_MAX];
    size_t count;
    unsigned timeout_s; /* options timeout:N, default 2, 1-30 */
    unsigned attempts;  /* options attempts:N, default 2, 1-5 */
};

void np_resolv_parse(const char* text, size_t size, struct np_resolv_conf* conf);

/* ---- DNS (RFC 1035, RFC 3596) --------------------------------------------- */

enum
{
    NP_DNS_A = 1,
    NP_DNS_CNAME = 5,
    NP_DNS_AAAA = 28,
    NP_DNS_CLASS_IN = 1
};

enum np_dns_status
{
    NP_DNS_OK = 0,    /* answers found */
    NP_DNS_NODATA,    /* name exists, no record of the type */
    NP_DNS_NXDOMAIN,  /* RCODE 3 */
    NP_DNS_SERVFAIL,  /* another nonzero RCODE */
    NP_DNS_TRUNCATED, /* TC set: the answer needs another transport */
    NP_DNS_MISMATCH,  /* not a reply to this query: ignore and keep waiting */
    NP_DNS_MALFORMED, /* reply to this query that cannot be parsed */
};

#define NP_DNS_MESSAGE_MAX 512u

/* Wire-format name (length-prefixed labels, root terminator). Returns the
 * encoded size or -1. */
int np_dns_name_encode(const char* name, uint8_t* out, size_t capacity);
/* Standard query, RD set, one question. Returns the message size or -1. */
int np_dns_query_build(uint16_t id, const char* name, uint16_t type, uint8_t* out, size_t capacity);

struct np_dns_answer
{
    enum np_dns_status status;
    uint8_t rcode;
    size_t count;
    struct np_address addresses[NP_ADDRESSES_MAX];
    uint32_t ttl;                    /* smallest TTL along the used chain */
    char canonical[NP_NAME_MAX + 1]; /* last CNAME target, or the query name */
};

/* Parses a reply to (id, name, type): checks QR, opcode, ID and the echoed
 * question, follows CNAME records from the query name (at most 8 links) and
 * collects records of the type. Compression pointers are bounded. */
void np_dns_response_parse(
    const uint8_t* message,
    size_t size,
    uint16_t id,
    const char* name,
    uint16_t type,
    struct np_dns_answer* answer
);

/* ---- DHCPv4 (RFC 2131, RFC 2132) ------------------------------------------ */

enum
{
    NP_DHCP_DISCOVER = 1,
    NP_DHCP_OFFER = 2,
    NP_DHCP_REQUEST = 3,
    NP_DHCP_DECLINE = 4,
    NP_DHCP_ACK = 5,
    NP_DHCP_NAK = 6,
    NP_DHCP_RELEASE = 7,
    NP_DHCP_INFORM = 8,
};

enum
{
    NP_DHCP_SERVER_PORT = 67,
    NP_DHCP_CLIENT_PORT = 68
};

#define NP_DHCP_MESSAGE_MIN 300u
#define NP_DHCP_MESSAGE_MAX 576u
#define NP_DHCP_LIST_MAX 4u
#define NP_DHCP_DOMAIN_MAX 64u

#define NP_DHCP_ROUTES_MAX 15u

struct np_dhcp_route
{
    uint8_t prefix, destination[4], gateway[4];
};

struct np_dhcp_message
{
    uint8_t op, type;
    uint32_t xid;
    uint16_t secs, flags;
    uint8_t ciaddr[4], yiaddr[4], siaddr[4], giaddr[4];
    uint8_t chaddr[6];
    /* Options; presence flags for the scalar ones. */
    int has_server_id, has_mask, has_lease, has_t1, has_t2, has_requested;
    uint8_t server_id[4], mask[4], requested[4];
    uint32_t lease_s, t1_s, t2_s;
    uint8_t routers[NP_DHCP_LIST_MAX][4], dns[NP_DHCP_LIST_MAX][4], ntp[NP_DHCP_LIST_MAX][4];
    size_t router_count, dns_count, ntp_count;
    struct np_dhcp_route routes[NP_DHCP_ROUTES_MAX];
    size_t route_count;
    char domain[NP_DHCP_DOMAIN_MAX + 1];
    uint8_t parameters[32];
    size_t parameter_count;
};

/* Client message: op BOOTREQUEST; `type` selects the options written. The
 * client identifier is (1, chaddr); REQUEST carries `requested`/`server_id`
 * when the message has them. Padded to 300 bytes. Returns the size or -1. */
int np_dhcp_build(const struct np_dhcp_message* message, uint8_t* out, size_t capacity);
/* Server message builder (op BOOTREPLY) for the hosted peer tests. */
int np_dhcp_build_reply(const struct np_dhcp_message* message, uint8_t* out, size_t capacity);
/* Either direction. Honors option overload (52) into `file` and `sname` and
 * concatenates repeated list options (RFC 3396). Returns 0 or -1. */
int np_dhcp_parse(const uint8_t* bytes, size_t size, struct np_dhcp_message* message);

enum np_dhcp_state
{
    NP_DHCP_INIT,
    NP_DHCP_SELECTING,
    NP_DHCP_REQUESTING,
    NP_DHCP_BOUND,
    NP_DHCP_RENEWING,
    NP_DHCP_REBINDING,
    NP_DHCP_REBOOTING, /* confirming a held lease (RFC 2131 section 3.2) */
    NP_DHCP_FAILED,
};

struct np_dhcp_lease
{
    uint8_t address[4], mask[4], server[4];
    unsigned prefix;
    uint8_t routers[NP_DHCP_LIST_MAX][4], dns[NP_DHCP_LIST_MAX][4], ntp[NP_DHCP_LIST_MAX][4];
    size_t router_count, dns_count, ntp_count;
    struct np_dhcp_route routes[NP_DHCP_ROUTES_MAX];
    size_t route_count;
    char domain[NP_DHCP_DOMAIN_MAX + 1];
    uint32_t lease_s, t1_s, t2_s;
    uint64_t acquired_ms; /* monotonic time of the ACK's request */
};

struct np_dhcp_client
{
    enum np_dhcp_state state;
    uint8_t mac[6];
    uint32_t xid, random;
    uint64_t started_ms, sent_ms, next_ms, request_ms;
    unsigned attempt;
    /* Retransmission: base doubling up to 64 s with +-1 s jitter (RFC 2131
     * section 4.1); `base_ms` 4000 by default. SELECTING and REQUESTING
     * give up after `max_attempts` transmissions (0: never), and so does an
     * acquisition whose REQUEST was refused or ignored that many times. */
    uint64_t base_ms;
    unsigned max_attempts, refused;
    struct np_dhcp_lease offer, lease;
};

enum np_dhcp_event
{
    NP_DHCP_EVENT_NONE,    /* nothing changed */
    NP_DHCP_EVENT_SEND,    /* transmit `out` to `destination` (port 67) */
    NP_DHCP_EVENT_BOUND,   /* a new or renewed lease is in `lease` */
    NP_DHCP_EVENT_EXPIRED, /* the lease ended: deconfigure; the client restarts */
    NP_DHCP_EVENT_NAK,     /* the server refused: deconfigure; the client restarts */
    NP_DHCP_EVENT_FAILED,  /* no server answered within max_attempts */
};

struct np_dhcp_output
{
    uint8_t bytes[NP_DHCP_MESSAGE_MAX];
    size_t size;
    uint8_t destination[4]; /* 255.255.255.255 or the server */
};

void np_dhcp_client_init(struct np_dhcp_client* client, const uint8_t mac[6], uint32_t seed, uint64_t now_ms);
/* Advance timers. Returns SEND with `out` filled when a message is due,
 * EXPIRED at the end of a lease, FAILED when the attempts are exhausted. */
enum np_dhcp_event np_dhcp_client_poll(struct np_dhcp_client* client, uint64_t now_ms, struct np_dhcp_output* out);
/* Asks whether the held lease still holds, after the link was away: BOUND,
 * NAK or FAILED follows. Returns -1 without a lease. */
int np_dhcp_client_confirm(struct np_dhcp_client* client, uint64_t now_ms);
/* Feed one received datagram. May return SEND (REQUEST after an OFFER),
 * BOUND, NAK or FAILED (refused too often); foreign or malformed datagrams
 * return NONE. */
enum np_dhcp_event np_dhcp_client_receive(
    struct np_dhcp_client* client,
    uint64_t now_ms,
    const uint8_t* bytes,
    size_t size,
    struct np_dhcp_output* out
);
/* Milliseconds until the next poll is useful. */
/* A conflict after ACK restarts discovery no earlier than ten seconds later. */
int np_dhcp_decline(struct np_dhcp_client* client, uint64_t now, struct np_dhcp_output* out);
uint64_t np_dhcp_client_wait_ms(const struct np_dhcp_client* client, uint64_t now_ms);
const char* np_dhcp_state_name(enum np_dhcp_state state);

/* ---- SNTPv4 (RFC 4330) ----------------------------------------------------- */

#define NP_NTP_PORT 123u
#define NP_NTP_PACKET 48u
#define NP_NTP_UNIX_OFFSET 2208988800u

/* 32.32 fixed-point NTP timestamps. Conversion uses era 0 for seconds with
 * the top bit set and era 1 (2036-2104) otherwise (RFC 4330 section 3). */
uint64_t np_ntp_from_unix(int64_t seconds, uint32_t nanoseconds);
void np_ntp_to_unix(uint64_t timestamp, int64_t* seconds, uint32_t* nanoseconds);
void np_ntp_request_build(uint8_t out[NP_NTP_PACKET], uint64_t transmit);

enum np_ntp_status
{
    NP_NTP_OK = 0,
    NP_NTP_MISMATCH,
    NP_NTP_KISS,
    NP_NTP_UNSYNCHRONIZED,
    NP_NTP_MALFORMED
};

struct np_ntp_reply
{
    enum np_ntp_status status;
    uint8_t leap, version, mode, stratum;
    int8_t poll, precision;
    char kiss[5]; /* kiss code (stratum 0) or reference identifier text */
    uint64_t reference, originate, receive, transmit;
};

void np_ntp_response_parse(const uint8_t* bytes, size_t size, uint64_t sent_transmit, struct np_ntp_reply* reply);
/* Clock offset and round-trip delay in nanoseconds from T1..T4 (RFC 4330
 * section 5). Differences are taken modulo 2^64, so eras do not matter. */
void np_ntp_offset(uint64_t t1, uint64_t t2, uint64_t t3, uint64_t t4, int64_t* offset_ns, int64_t* delay_ns);

/* ---- HTTP/1.1 client (RFC 9110, RFC 9112) --------------------------------- */

#define NP_URL_HOST_MAX 253u
#define NP_URL_PATH_MAX 1024u

struct np_url
{
    char host[NP_URL_HOST_MAX + 1]; /* name or literal, IPv6 without brackets */
    int host_is_ipv6;
    uint16_t port;
    char path[NP_URL_PATH_MAX + 1];
};

/* http://host[:port][/path]; only the http scheme. */
int np_url_parse(const char* text, struct np_url* url);
/* GET with Host, User-Agent, Accept and Connection: close. */
int np_http_request_build(const struct np_url* url, char* out, size_t capacity);

enum np_http_status
{
    NP_HTTP_MORE = 0,
    NP_HTTP_DONE,
    NP_HTTP_ERROR
};

enum np_http_phase
{
    NP_HTTP_STATUS,
    NP_HTTP_HEADERS,
    NP_HTTP_BODY,
    NP_HTTP_CHUNK_SIZE,
    NP_HTTP_CHUNK_DATA,
    NP_HTTP_CHUNK_END,
    NP_HTTP_TRAILERS,
    NP_HTTP_COMPLETE,
    NP_HTTP_FAILED
};

#define NP_HTTP_LINE_MAX 1024u
#define NP_HTTP_HEADER_BYTES_MAX 16384u
typedef void (*np_http_body_fn)(void* context, const uint8_t* bytes, size_t size);

struct np_http_parser
{
    enum np_http_phase phase;
    unsigned status;
    int chunked, has_length, close_delimited;
    uint64_t content_length, remaining, body_bytes;
    size_t header_bytes;
    char line[NP_HTTP_LINE_MAX + 1];
    size_t line_size;
    char reason[64];
    const char* error;
    np_http_body_fn body;
    void* context;
};

void np_http_parser_init(struct np_http_parser* parser, np_http_body_fn body, void* context);
/* Feed received bytes; returns DONE once the message is complete (bytes after
 * it are ignored), ERROR with `error` set, or MORE. */
enum np_http_status np_http_feed(struct np_http_parser* parser, const uint8_t* bytes, size_t size);
/* The peer closed the connection: completes a close-delimited body. */
enum np_http_status np_http_finish(struct np_http_parser* parser);

/* ---- SHA-256 (FIPS 180-4) -------------------------------------------------- */

struct np_sha256
{
    uint32_t state[8];
    uint64_t length;
    uint8_t block[64];
    size_t used;
};

void np_sha256_init(struct np_sha256* hash);
void np_sha256_update(struct np_sha256* hash, const uint8_t* bytes, size_t size);
void np_sha256_final(struct np_sha256* hash, uint8_t digest[32]);

#endif
