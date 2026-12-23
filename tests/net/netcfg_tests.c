/* Hosted tests of the `ip` change command parser (apps/net/netcfg_parse.c).
 * Pure parsing: no interface request is made. */
#include "netcfg.h"

#include <stdio.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            ++failures;                                                                                                \
            fprintf(stderr, "netcfg: line %d: %s\n", __LINE__, #condition);                                            \
        }                                                                                                              \
    } while (0)

static int parse(struct netcfg_command* out, const char** error, const char* line)
{
    static char storage[256];
    char* argv[16];
    int argc = 0;
    snprintf(storage, sizeof(storage), "%s", line);
    for (char* word = strtok(storage, " "); word && argc < 16; word = strtok(NULL, " "))
    {
        argv[argc++] = word;
    }
    return netcfg_parse(argc, argv, out, error);
}

static int ipv4(const uint8_t a[4], unsigned b0, unsigned b1, unsigned b2, unsigned b3)
{
    return a[0] == b0 && a[1] == b1 && a[2] == b2 && a[3] == b3;
}

static void addresses(void)
{
    struct netcfg_command c;
    const char* error = NULL;
    CHECK(parse(&c, &error, "addr add 192.0.2.50/24 dev eth0") == 0);
    CHECK(c.verb == NETCFG_ADDR_ADD && ipv4(c.address, 192, 0, 2, 50) && c.prefix == 24 && !strcmp(c.device, "eth0"));
    CHECK(parse(&c, &error, "address del 192.0.2.50/24") == 0 && c.verb == NETCFG_ADDR_DEL && !c.have_device);
    CHECK(!strcmp(c.device, "eth0")); /* the default device */
    CHECK(parse(&c, &error, "a add 10.0.0.1/8 dev eth1") == 0 && !strcmp(c.device, "eth1") && c.have_device);
    CHECK(parse(&c, &error, "addr flush dev eth0") == 0 && c.verb == NETCFG_ADDR_FLUSH);
    /* Refusals: a prefix is required and must be 1-32, flush names its device. */
    CHECK(parse(&c, &error, "addr add 192.0.2.50 dev eth0") < 0 && !strcmp(error, "address needs A.B.C.D/N"));
    CHECK(parse(&c, &error, "addr add 192.0.2.50/0") < 0 && !strcmp(error, "address prefix must be 1-32"));
    CHECK(parse(&c, &error, "addr add 192.0.2.50/33") < 0);
    CHECK(parse(&c, &error, "addr add 192.0.2.256/24") < 0);
    CHECK(parse(&c, &error, "addr flush") < 0 && !strcmp(error, "addr flush needs dev NAME"));
    CHECK(parse(&c, &error, "addr add 192.0.2.50/24 via 192.0.2.1") < 0 && !strcmp(error, "unknown option"));
    CHECK(parse(&c, &error, "addr add 192.0.2.50/24 dev") < 0 && !strcmp(error, "option without a value"));
    CHECK(
        parse(&c, &error, "addr add 192.0.2.50/24 dev abcdefghijklmnop") < 0 && !strcmp(error, "invalid device name")
    );
    CHECK(parse(&c, &error, "addr change 192.0.2.50/24") < 0 && !strcmp(error, "unknown verb"));
    CHECK(parse(&c, &error, "addr") < 0 && !strcmp(error, "incomplete command"));
}

static void routes(void)
{
    struct netcfg_command c;
    const char* error = NULL;
    CHECK(parse(&c, &error, "route add default via 192.0.2.1") == 0);
    CHECK(
        c.verb == NETCFG_ROUTE_ADD && c.prefix == 0 && c.have_gateway && ipv4(c.gateway, 192, 0, 2, 1) && !c.have_device
    );
    CHECK(parse(&c, &error, "r del default") == 0 && c.verb == NETCFG_ROUTE_DEL && !c.have_gateway);
    CHECK(parse(&c, &error, "route add 198.51.100.0/24 via 192.0.2.9 metric 7") == 0);
    CHECK(ipv4(c.address, 198, 51, 100, 0) && c.prefix == 24 && c.have_metric && c.metric == 7);
    /* An on-link route names its device (eth0 unless given), as Linux requires. */
    CHECK(parse(&c, &error, "route add 198.51.100.0/24") == 0 && c.have_device && !strcmp(c.device, "eth0"));
    CHECK(parse(&c, &error, "route add 198.51.100.0/24 dev eth0") == 0 && c.have_device && !c.have_gateway);
    CHECK(parse(&c, &error, "route del 198.51.100.0/24") == 0 && !c.have_device); /* delete matches any device */
    CHECK(parse(&c, &error, "route add 203.0.113.7 via 192.0.2.9") == 0 && c.prefix == 32);
    CHECK(
        parse(&c, &error, "route add 198.51.100.1/24 via 192.0.2.9") < 0
        && !strcmp(error, "route destination has host bits set")
    );
    CHECK(parse(&c, &error, "route add default via 192.0.2") < 0 && !strcmp(error, "invalid gateway"));
    CHECK(parse(&c, &error, "route add default via 192.0.2.1 metric 70000") < 0 && !strcmp(error, "invalid metric"));
    CHECK(parse(&c, &error, "route add nowhere") < 0 && !strcmp(error, "route needs default or A.B.C.D/N"));
    CHECK(parse(&c, &error, "route flush") < 0 && !strcmp(error, "unknown verb"));
}

static void links(void)
{
    struct netcfg_command c;
    const char* error = NULL;
    CHECK(parse(&c, &error, "link set eth0 up") == 0 && c.verb == NETCFG_LINK_SET && c.up && !strcmp(c.device, "eth0"));
    CHECK(parse(&c, &error, "l set dev eth0 down") == 0 && !c.up);
    CHECK(parse(&c, &error, "link set eth0") < 0 && !strcmp(error, "link set needs up or down"));
    CHECK(parse(&c, &error, "link set eth0 sideways") < 0);
    CHECK(parse(&c, &error, "link set eth0 up now") < 0 && !strcmp(error, "unexpected argument"));
    CHECK(parse(&c, &error, "link add eth1") < 0 && !strcmp(error, "link supports only set"));
    CHECK(parse(&c, &error, "neigh add 192.0.2.1") < 0 && !strcmp(error, "unknown object"));
}

int main(void)
{
    addresses();
    routes();
    links();
    printf("netcfg: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
