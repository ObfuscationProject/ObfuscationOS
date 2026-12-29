/* Kernel IPv4 interface configuration for netd and ip: the Linux interface
 * ioctls on an AF_INET datagram socket (SIOCGIFFLAGS/SIOCSIFFLAGS,
 * SIOCGIFADDR/SIOCSIFADDR, SIOCGIFNETMASK/SIOCSIFNETMASK, SIOCGIFHWADDR,
 * SIOCGIFMTU, SIOCGIFINDEX, SIOCADDRT/SIOCDELRT), which the kernel serves
 * from module ABI 84 for euid 0 (reads for everyone), and the parser of the
 * `ip addr|route|link` change commands. The parser is pure and has hosted
 * tests (tests/net/netcfg_tests.c). */
#ifndef OS_NET_NETCFG_H
#define OS_NET_NETCFG_H

#include <stddef.h>
#include <stdint.h>

#define NETCFG_NAME_MAX 16u

/* The kernel's view of one interface. */
struct netcfg_view
{
    char name[NETCFG_NAME_MAX];
    int index, up, running, have_address, have_mac; /* running: up with a carrier */
    unsigned prefix, mtu;
    uint8_t address[4], broadcast[4], mac[6];
};

/* Reads the interface. Returns 0, or -1 with errno (ENODEV: no such
 * interface; EADDRNOTAVAIL is not an error: have_address stays 0). */
int netcfg_read(const char* name, struct netcfg_view* view);
/* EAGAIN while the kernel is still probing the unassigned candidate. */
int netcfg_probe_lease(const char* name, const uint8_t address[4]);
/* Assigns the address and prefix (SIOCSIFADDR then SIOCSIFNETMASK). The
 * kernel flushes the IPv4 routes when either changes, as Linux does, so the
 * caller adds the default route afterwards. Returns 0 or -1 with errno; on
 * failure `step` names the request that failed. */
int netcfg_set_address(const char* name, const uint8_t address[4], unsigned prefix, const char** step);
/* Removes the address (SIOCSIFADDR 0.0.0.0) and with it the IPv4 routes. */
int netcfg_clear_address(const char* name);
int netcfg_set_up(const char* name, int up);
/* SIOCADDRT/SIOCDELRT. `gateway` NULL for an on-link route through `name`;
 * `metric` 0 for the default. EEXIST, ESRCH and ENETUNREACH as Linux. */
int netcfg_route(
    int add,
    const uint8_t destination[4],
    unsigned prefix,
    const uint8_t* gateway,
    unsigned metric,
    const char* name
);
/* The default IPv4 route exists (a connected UDP socket to a documentation
 * address resolves; nothing is sent). The kernel has no route listing call. */
int netcfg_default_route(void);

/* ---- ip change commands -------------------------------------------------- */

enum netcfg_verb
{
    NETCFG_ADDR_ADD,
    NETCFG_ADDR_DEL,
    NETCFG_ADDR_FLUSH,
    NETCFG_ROUTE_ADD,
    NETCFG_ROUTE_DEL,
    NETCFG_LINK_SET,
};

struct netcfg_command
{
    enum netcfg_verb verb;
    char device[NETCFG_NAME_MAX];
    uint8_t address[4]; /* addr add/del, route destination */
    unsigned prefix;
    int have_gateway, have_metric, have_device, up;
    uint8_t gateway[4];
    unsigned metric;
};

/* Parses `ip OBJECT VERB ARGS...` (argv[0] is the object):
 *   addr {add|del} A.B.C.D/N [dev NAME]      addr flush dev NAME
 *   route {add|del} {default|A.B.C.D/N} [via G] [dev NAME] [metric M]
 *   link set [dev] NAME {up|down}
 * Returns 0, or -1 with `error` naming the problem. The device defaults to
 * eth0; a route without a gateway names its device as Linux requires. */
int netcfg_parse(int argc, char* const* argv, struct netcfg_command* out, const char** error);
/* Applies a parsed command. Returns 0 or -1 with errno; `step` names the
 * request that failed. */
int netcfg_apply(const struct netcfg_command* command, const char** step);

#endif
