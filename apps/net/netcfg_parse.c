/* The `ip` change command parser (netcfg.h): pure, no system calls, so the
 * hosted tests compile it with the host C library (tests/net/netcfg_tests.c). */
#include "netcfg.h"

#include <netproto/netproto.h>
#include <string.h>

static int word(const char* value, const char* full, size_t minimum)
{
    size_t size = strlen(value);
    return size >= minimum && size <= strlen(full) && !strncmp(value, full, size);
}

static int set_device(struct netcfg_command* out, const char* name, const char** error)
{
    size_t size = strlen(name);
    if (!size || size >= NETCFG_NAME_MAX)
    {
        *error = "invalid device name";
        return -1;
    }
    memcpy(out->device, name, size + 1);
    out->have_device = 1;
    return 0;
}

int netcfg_parse(int argc, char* const* argv, struct netcfg_command* out, const char** error)
{
    memset(out, 0, sizeof(*out));
    memcpy(out->device, "eth0", 5);
    *error = "incomplete command";
    if (argc < 2)
    {
        return -1;
    }
    const char *object = argv[0], *verb = argv[1];
    int at = 2;
    if (word(object, "link", 1))
    {
        if (strcmp(verb, "set"))
        {
            *error = "link supports only set";
            return -1;
        }
        out->verb = NETCFG_LINK_SET;
        if (at < argc && !strcmp(argv[at], "dev"))
        {
            ++at;
        }
        if (at >= argc || set_device(out, argv[at++], error) < 0)
        {
            return -1;
        }
        if (at >= argc)
        {
            *error = "link set needs up or down";
            return -1;
        }
        if (!strcmp(argv[at], "up"))
        {
            out->up = 1;
        }
        else if (!strcmp(argv[at], "down"))
        {
            out->up = 0;
        }
        else
        {
            *error = "link set needs up or down";
            return -1;
        }
        if (++at != argc)
        {
            *error = "unexpected argument";
            return -1;
        }
        return 0;
    }
    int is_addr = word(object, "address", 1), is_route = word(object, "route", 1);
    if (!is_addr && !is_route)
    {
        *error = "unknown object";
        return -1;
    }
    int add = !strcmp(verb, "add"), del = !strcmp(verb, "del") || !strcmp(verb, "delete");
    if (is_addr && !strcmp(verb, "flush"))
    {
        out->verb = NETCFG_ADDR_FLUSH;
        if (at + 2 != argc || strcmp(argv[at], "dev"))
        {
            *error = "addr flush needs dev NAME";
            return -1;
        }
        return set_device(out, argv[at + 1], error);
    }
    if (!add && !del)
    {
        *error = "unknown verb";
        return -1;
    }
    if (at >= argc)
    {
        return -1;
    }
    if (is_route && !strcmp(argv[at], "default"))
    {
        out->prefix = 0;
        ++at;
    }
    else if (np_ipv4_prefix_parse(argv[at], strlen(argv[at]), out->address, &out->prefix) == 0)
    {
        ++at;
    }
    else if (is_route && np_ipv4_parse(argv[at], strlen(argv[at]), out->address) == 0)
    {
        out->prefix = 32;
        ++at;
    }
    else
    {
        *error = is_addr ? "address needs A.B.C.D/N" : "route needs default or A.B.C.D/N";
        return -1;
    }
    out->verb = is_addr ? (add ? NETCFG_ADDR_ADD : NETCFG_ADDR_DEL) : (add ? NETCFG_ROUTE_ADD : NETCFG_ROUTE_DEL);
    while (at < argc)
    {
        const char* key = argv[at++];
        if (at >= argc)
        {
            *error = "option without a value";
            return -1;
        }
        const char* value = argv[at++];
        uint64_t number;
        if (!strcmp(key, "dev"))
        {
            if (set_device(out, value, error) < 0)
            {
                return -1;
            }
        }
        else if (is_route && !strcmp(key, "via"))
        {
            if (np_ipv4_parse(value, strlen(value), out->gateway) < 0)
            {
                *error = "invalid gateway";
                return -1;
            }
            out->have_gateway = 1;
        }
        else if (is_route && (!strcmp(key, "metric") || !strcmp(key, "preference")))
        {
            if (np_u64_parse(value, strlen(value), 65534, &number) < 0)
            {
                *error = "invalid metric";
                return -1;
            }
            out->metric = (unsigned)number;
            out->have_metric = 1;
        }
        else
        {
            *error = "unknown option";
            return -1;
        }
    }
    if (is_addr && (out->prefix == 0 || out->prefix > 32))
    {
        *error = "address prefix must be 1-32";
        return -1;
    }
    if (is_route)
    {
        /* Host bits below the prefix are refused, as Linux does. */
        uint32_t value = (uint32_t)out->address[0] << 24 | (uint32_t)out->address[1] << 16
                         | (uint32_t)out->address[2] << 8 | out->address[3];
        if (value & ~np_ipv4_mask(out->prefix))
        {
            *error = "route destination has host bits set";
            return -1;
        }
        if (add && !out->have_gateway && !out->have_device)
        {
            out->have_device = 1; /* on-link through eth0 */
        }
    }
    return 0;
}
