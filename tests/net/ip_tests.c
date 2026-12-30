/* Exercise ip against a kernel view and the last lease publication. */
#include "../../apps/net/net.c"
#include "../../apps/net/netcfg.h"

#include <assert.h>

static char output[2048];
static int legacy, replaced;

static int link_state(const char* name, struct netcfg_view* v)
{
    assert(!strcmp(name, "eth0"));
    *v = (struct netcfg_view){.index = 1, .up = 1, .have_address = 1, .prefix = 24, .address = {192, 0, 2, 51}};
    if (replaced)
    {
        v->address[3] = 10;
    }
    return 0;
}

static int lease(char* text, size_t* size)
{
    strcpy(text, "method dhcp\naddress 192.0.2.51/24\nroute 198.51.100.0/24 via 192.0.2.1\n");
    *size = strlen(text);
    return 0;
}

static int dump(enum net6_dump kind, unsigned index, struct net6_snapshot* out)
{
    assert(index == 1);
    out->count = legacy ? 0 : 1;
    if (legacy)
    {
        return -1;
    }
    if (kind == NET6_ADDR)
    {
        out->records[0] =
            (struct net6_record){.address = {32, 1, 13, 184, [15] = 1}, .prefix = 64, .flags = 33, .lifetime = 10};
    }
    else if (kind == NET6_ROUTE)
    {
        out->records[0] =
            (struct net6_record){.via = {254, 128, [15] = 1}, .metric = 512, .protocol = 9, .lifetime = 20};
    }
    else
    {
        out->records[0] =
            (struct net6_record){.address = {254, 128, [15] = 53}, .via = {254, 128, [15] = 1}, .lifetime = 30};
    }
    return 0;
}

static int connect6(const struct net_resolution* target, uint16_t port, uint64_t deadline, size_t* selected)
{
    assert(target->count == 1 && target->addresses[0].family == 6 && target->addresses[0].bytes[15] == 100);
    assert(port == 80 && deadline == 3000);
    *selected = 0;
    return 9;
}

static void record(const struct net_line* line)
{
    assert(strlen(output) + line->text.size + 1 < sizeof(output));
    strcat(output, line->bytes);
    strcat(output, "\n");
}

#define net_line_end(line, fd) record(line)
#define netcfg_apply(command, step) ((void)(command), -1)
#define netcfg_parse(count, args, cmd, error) (*(error) = "bad command", -1)
#define netcfg_read link_state
#define netcfg_default_route() 1
#define net_read_file(path, bytes, capacity, size) lease(bytes, size)
#define net_source_address(dest, src) (*(src) = *(dest), 0)
#define net_dump6 dump
#define net_now_ms() ((uint64_t)0)
#define net_connect connect6
#define close(fd) assert((fd) == 9)
#define main ip_main
#include "../../apps/net/ip.c"
#undef main

int main(void)
{
    char* addresses[] = {"ip", "addr"};
    char* routes[] = {"ip", "route"};
    char* probe[] = {"ip", "-6", "probe", "2001:db8::64", "80"};
    assert(!ip_main(2, addresses));
    assert(
        strstr(output, "inet 192.0.2.51/24")
        && strstr(output, "inet6 2001:db8::1/64 scope global temporary deprecated expires 10s")
    );
    output[0] = 0;
    assert(!ip_main(2, routes));
    assert(strstr(output, "198.51.100.0/24 via 192.0.2.1") && !strstr(output, "default dev eth0 proto dhcp"));
    assert(strstr(output, "default via fe80::1 dev eth0 proto ra metric 512 expires 20s"));
    assert(strstr(output, "rdnss fe80::35 from fe80::1 expires 30s"));
    output[0] = 0;
    legacy = replaced = 1;
    assert(!ip_main(2, routes) && !strstr(output, "198.51.100.") && !strstr(output, "rdnss"));
    assert(!ip_main(2, addresses) && strstr(output, "inet6 fe80::1/64 scope link"));
    assert(!ip_main(5, probe) && strstr(output, "TCP connected to 2001:db8::64"));
    return 0;
}
