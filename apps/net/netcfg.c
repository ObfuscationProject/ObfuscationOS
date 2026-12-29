#include "netcfg.h"

#include <errno.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <netproto/netproto.h>
#include <string.h>

/* ---- Kernel requests ---------------------------------------------------------- */

static int control_socket(void)
{
    return socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
}

static void name_request(struct ifreq* request, const char* name)
{
    memset(request, 0, sizeof(*request));
    size_t size = strlen(name);
    memcpy(request->ifr_name, name, size < IFNAMSIZ - 1 ? size : IFNAMSIZ - 1);
}

static void put_ipv4(struct sockaddr* slot, const uint8_t address[4])
{
    struct sockaddr_in in;
    memset(&in, 0, sizeof(in));
    in.sin_family = AF_INET;
    memcpy(&in.sin_addr, address, 4);
    memcpy(slot, &in, sizeof(in));
}

static void get_ipv4(const struct sockaddr* slot, uint8_t address[4])
{
    struct sockaddr_in in;
    memcpy(&in, slot, sizeof(in));
    memcpy(address, &in.sin_addr, 4);
}

static void mask_of(unsigned prefix, uint8_t mask[4])
{
    uint32_t value = np_ipv4_mask(prefix);
    for (unsigned i = 0; i < 4; ++i)
    {
        mask[i] = (uint8_t)(value >> (24 - 8 * i));
    }
}

/* One request on a fresh control socket; errno survives the close. */
static int request_on(int command, void* argument)
{
    int fd = control_socket();
    if (fd < 0)
    {
        return -1;
    }
    int result = ioctl(fd, command, argument);
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

int netcfg_read(const char* name, struct netcfg_view* view)
{
    memset(view, 0, sizeof(*view));
    size_t size = strlen(name);
    memcpy(view->name, name, size < NETCFG_NAME_MAX - 1 ? size : NETCFG_NAME_MAX - 1);
    int fd = control_socket();
    if (fd < 0)
    {
        return -1;
    }
    struct ifreq request;
    int result = -1;
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFFLAGS, &request) < 0)
    {
        goto done;
    }
    view->up = (request.ifr_flags & IFF_UP) != 0;
    view->running = (request.ifr_flags & IFF_RUNNING) != 0;
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFINDEX, &request) < 0)
    {
        goto done;
    }
    view->index = request.ifr_ifindex;
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFMTU, &request) < 0)
    {
        goto done;
    }
    view->mtu = (unsigned)request.ifr_mtu;
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFHWADDR, &request) == 0 && request.ifr_hwaddr.sa_family == ARPHRD_ETHER)
    {
        memcpy(view->mac, request.ifr_hwaddr.sa_data, 6);
        view->have_mac = 1;
    }
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFADDR, &request) < 0)
    {
        if (errno == EADDRNOTAVAIL)
        {
            result = 0;
        }
        goto done;
    }
    get_ipv4(&request.ifr_addr, view->address);
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFNETMASK, &request) < 0)
    {
        goto done;
    }
    uint8_t mask[4];
    get_ipv4(&request.ifr_netmask, mask);
    int prefix = np_ipv4_mask_prefix(mask);
    if (prefix < 0)
    {
        errno = EINVAL;
        goto done;
    }
    view->prefix = (unsigned)prefix;
    name_request(&request, name);
    if (ioctl(fd, SIOCGIFBRDADDR, &request) < 0)
    {
        goto done;
    }
    get_ipv4(&request.ifr_broadaddr, view->broadcast);
    view->have_address = 1;
    result = 0;
done:;
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

int netcfg_probe_lease(const char* name, const uint8_t address[4])
{
    struct ifreq request;
    name_request(&request, name);
    put_ipv4(&request.ifr_addr, address);
    return request_on(0x89f0, &request);
}

int netcfg_set_address(const char* name, const uint8_t address[4], unsigned prefix, const char** step)
{
    struct ifreq request;
    uint8_t mask[4];
    name_request(&request, name);
    put_ipv4(&request.ifr_addr, address);
    *step = "SIOCSIFADDR";
    if (request_on(SIOCSIFADDR, &request) < 0)
    {
        return -1;
    }
    name_request(&request, name);
    mask_of(prefix, mask);
    put_ipv4(&request.ifr_netmask, mask);
    *step = "SIOCSIFNETMASK";
    return request_on(SIOCSIFNETMASK, &request);
}

int netcfg_clear_address(const char* name)
{
    static const uint8_t none[4];
    struct ifreq request;
    name_request(&request, name);
    put_ipv4(&request.ifr_addr, none);
    return request_on(SIOCSIFADDR, &request);
}

int netcfg_set_up(const char* name, int up)
{
    struct ifreq request;
    name_request(&request, name);
    if (request_on(SIOCGIFFLAGS, &request) < 0)
    {
        return -1;
    }
    if (up)
    {
        request.ifr_flags = (short)(request.ifr_flags | IFF_UP);
    }
    else
    {
        request.ifr_flags = (short)(request.ifr_flags & ~IFF_UP);
    }
    return request_on(SIOCSIFFLAGS, &request);
}

int netcfg_route(
    int add,
    const uint8_t destination[4],
    unsigned prefix,
    const uint8_t* gateway,
    unsigned metric,
    const char* name
)
{
    struct rtentry route;
    char device[NETCFG_NAME_MAX];
    uint8_t mask[4];
    memset(&route, 0, sizeof(route));
    put_ipv4(&route.rt_dst, destination);
    mask_of(prefix, mask);
    put_ipv4(&route.rt_genmask, mask);
    route.rt_flags = RTF_UP;
    if (prefix == 32)
    {
        route.rt_flags |= RTF_HOST;
    }
    if (gateway)
    {
        put_ipv4(&route.rt_gateway, gateway);
        route.rt_flags |= RTF_GATEWAY;
    }
    /* Linux stores rt_metric - 1 as the priority. */
    if (metric)
    {
        route.rt_metric = (short)(metric + 1);
    }
    if (name)
    {
        memset(device, 0, sizeof(device));
        size_t size = strlen(name);
        memcpy(device, name, size < sizeof(device) - 1 ? size : sizeof(device) - 1);
        route.rt_dev = device;
    }
    return request_on(add ? SIOCADDRT : SIOCDELRT, &route);
}

int netcfg_default_route(void)
{
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(9);
    static const uint8_t test_net_2[4] = {198, 51, 100, 1}; /* RFC 5737 */
    memcpy(&peer.sin_addr, test_net_2, 4);
    int fd = control_socket();
    if (fd < 0)
    {
        return 0;
    }
    int routed = connect(fd, (struct sockaddr*)&peer, sizeof(peer)) == 0;
    close(fd);
    return routed;
}

int netcfg_apply(const struct netcfg_command* command, const char** step)
{
    struct netcfg_view view;
    switch (command->verb)
    {
        case NETCFG_LINK_SET:
            *step = "SIOCSIFFLAGS";
            return netcfg_set_up(command->device, command->up);
        case NETCFG_ADDR_ADD:
            /* One address per interface: add replaces it. */
            return netcfg_set_address(command->device, command->address, command->prefix, step);
        case NETCFG_ADDR_DEL:
            *step = "SIOCGIFADDR";
            if (netcfg_read(command->device, &view) < 0)
            {
                return -1;
            }
            if (!view.have_address || memcmp(view.address, command->address, 4) || view.prefix != command->prefix)
            {
                errno = EADDRNOTAVAIL;
                return -1;
            }
            /* fall through */
        case NETCFG_ADDR_FLUSH:
            *step = "SIOCSIFADDR";
            return netcfg_clear_address(command->device);
        case NETCFG_ROUTE_ADD:
        case NETCFG_ROUTE_DEL:
            *step = command->verb == NETCFG_ROUTE_ADD ? "SIOCADDRT" : "SIOCDELRT";
            return netcfg_route(
                command->verb == NETCFG_ROUTE_ADD,
                command->address,
                command->prefix,
                command->have_gateway ? command->gateway : NULL,
                command->have_metric ? command->metric : 0,
                command->have_device ? command->device : NULL
            );
    }
    errno = EINVAL;
    return -1;
}
