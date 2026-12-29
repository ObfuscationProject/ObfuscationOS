/* Shared runtime of the static-musl network programs (netd, sntp, ip, resolve,
 * fetch): output without stdio formatting (no floating point reaches the
 * link, so MIPS64 needs no binary128 runtime), monotonic time, small files,
 * socket helpers and the stub resolver (hosts first, then DNS over UDP). */
#ifndef OS_NET_NET_H
#define OS_NET_NET_H

#include <sys/socket.h>

#include <netproto/netproto.h>
#include <stddef.h>
#include <stdint.h>

/* Publish output by rename only after all requested checks pass. */
int net_download(
    const char* url,
    unsigned family,
    uint64_t idle_s,
    uint64_t total_s,
    const char* output,
    const uint8_t* expected,
    uint64_t limit,
    int exact
);

#define NET_STATE_DIR "/run/netd"
#define NET_STATE_PATH "/run/netd/state"
#define NET_RESOLV_DYNAMIC "/run/netd/resolv.conf"
#define NET_RESOLV_STATIC "/etc/resolv.conf"
#define NET_HOSTS_PATH "/etc/hosts"
#define NET_POLICY_PATH "/etc/net.user"
#define NET_CONFIG_PATH "/etc/netd.conf"
#define NET_FILE_MAX 8192u

/* Output: one line per call, written with a single write(2). */
struct net_line
{
    char bytes[512];
    struct np_text text;
};

void net_line_begin(struct net_line* line, const char* program);
void net_line_end(struct net_line* line, int fd);
void net_print(int fd, const char* program, const char* message);
const char* net_errno_name(int error);

int net_clock_ms(uint64_t* milliseconds);
uint64_t net_now_ms(void);
/* Reads a whole regular file of at most `capacity` - 1 bytes; -1 sets errno. */
int net_read_file(const char* path, char* bytes, size_t capacity, size_t* size);
/* Writes `path` through a temporary file and rename(2). */
int net_write_file(const char* path, const char* bytes, size_t size);
/* Value of "key value" in a key/value text (netd.conf, netd state), or NULL. */
const char* net_config_value(const char* text, size_t size, const char* key, size_t index, char* out, size_t capacity);

socklen_t net_sockaddr(const struct np_address* address, uint16_t port, struct sockaddr_storage* out);
void net_address_text(struct np_text* text, const struct np_address* address);
int net_address_parse(const char* text, struct np_address* address);
/* Kernel source address for a destination: a connected UDP socket's name.
 * Sends nothing. Returns 0 or -1 with errno. */
int net_source_address(const struct np_address* destination, struct np_address* source);
int net_set_nonblocking(int fd);
/* Waits for `events` on fd until the absolute monotonic deadline: 1 ready,
 * 0 timeout, -1 error. */
int net_wait(int fd, short events, uint64_t deadline_ms, short* revents);
uint32_t net_random32(void);

/* One request/response exchange over a connected UDP socket with
 * per-attempt timeouts. `accept` returns 1 to take a reply, 0 to ignore it
 * (keep waiting), -1 to give up on this server. Returns the reply size, or
 * -1 with errno (ETIMEDOUT when no attempt was answered). */
typedef int (*net_accept_fn)(void* context, const uint8_t* reply, size_t size);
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
);

/* The Linux route socket returns a complete dump per receive. */
enum net6_dump
{
    NET6_ADDR_ALL, /* include tentative and duplicate addresses for netd */
    NET6_ADDR = 22,
    NET6_ROUTE = 26,
    NET6_RDNSS = 68
};

struct net6_record
{
    uint8_t address[16], via[16], prefix, flags, scope, protocol;
    uint32_t metric, lifetime;
};

struct net6_snapshot
{
    struct net6_record records[16];
    size_t count;
};

int net_dump6(enum net6_dump kind, unsigned index, struct net6_snapshot* out);

/* Stub resolver. */
enum net_source
{
    NET_SOURCE_NONE,
    NET_SOURCE_LITERAL,
    NET_SOURCE_HOSTS,
    NET_SOURCE_DNS
};

struct net_resolution
{
    enum net_source source;
    struct np_address addresses[NP_ADDRESSES_MAX];
    size_t count;
    uint32_t ttl;
    struct np_address server;  /* the DNS server that answered */
    enum np_dns_status status; /* the last DNS outcome */
    int error;                 /* errno of a transport failure */
    char canonical[NP_NAME_MAX + 1];
};

/* Race nonblocking attempts, advancing the other family after 250 ms. */
int net_connect(const struct net_resolution* result, uint16_t port, uint64_t deadline, size_t* chosen);

/* family 0 asks for both families, 4 or 6 for one family. `server`
 * overrides the configured name servers when non-NULL. */
int net_resolve(const char* name, unsigned family, const struct np_address* server, struct net_resolution* out);
/* The same, but no question is asked or waited for after the deadline. */
int net_resolve_until(
    const char* name,
    unsigned family,
    const struct np_address* server,
    uint64_t deadline_ms,
    struct net_resolution* out
);
const char* net_dns_status_name(enum np_dns_status status);

#endif
