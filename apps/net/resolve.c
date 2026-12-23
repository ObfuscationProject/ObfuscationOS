/* resolve: look names up the way the network programs do: an address
 * literal, then /etc/hosts, then DNS A/AAAA queries over UDP to the name
 * servers of /etc/resolv.conf (or netd's /run/netd/resolv.conf), with the
 * timeout and attempts options of resolv.conf(5).
 *
 *   resolve [-4|-6] [-s SERVER] NAME...
 */
#include "net.h"

#include <string.h>

static const char program[] = "resolve";

int main(int argc, char** argv)
{
    unsigned family = 0;
    struct np_address server;
    const struct np_address* override = NULL;
    int at = 1, status = 0;
    for (; at < argc && argv[at][0] == '-'; ++at)
    {
        if (!strcmp(argv[at], "-4"))
        {
            family = 4;
        }
        else if (!strcmp(argv[at], "-6"))
        {
            family = 6;
        }
        else if (!strcmp(argv[at], "-s") && at + 1 < argc && net_address_parse(argv[at + 1], &server) == 0)
        {
            override = &server;
            ++at;
        }
        else
        {
            net_print(2, NULL, "usage: resolve [-4|-6] [-s SERVER] NAME...");
            return 2;
        }
    }
    if (at >= argc)
    {
        net_print(2, NULL, "usage: resolve [-4|-6] [-s SERVER] NAME...");
        return 2;
    }
    for (; at < argc; ++at)
    {
        struct net_resolution r;
        struct net_line line;
        int result = net_resolve(argv[at], family, override, &r);
        if (result < 0 || !r.count)
        {
            net_line_begin(&line, program);
            np_text_str(&line.text, argv[at]);
            np_text_str(&line.text, ": not found (");
            if (result < 0)
            {
                np_text_str(&line.text, net_errno_name(r.error));
            }
            else
            {
                np_text_str(&line.text, net_dns_status_name(r.status));
            }
            if (r.source == NET_SOURCE_DNS && result == 0)
            {
                np_text_str(&line.text, " from ");
                net_address_text(&line.text, &r.server);
            }
            np_text_char(&line.text, ')');
            net_line_end(&line, 2);
            status = 1;
            continue;
        }
        if (r.source == NET_SOURCE_DNS && strcmp(r.canonical, argv[at]))
        {
            char normal[NP_NAME_MAX + 1];
            if (np_name_normalize(argv[at], strlen(argv[at]), normal) >= 0 && strcmp(normal, r.canonical))
            {
                net_line_begin(&line, NULL);
                np_text_str(&line.text, argv[at]);
                np_text_str(&line.text, " is an alias for ");
                np_text_str(&line.text, r.canonical);
                net_line_end(&line, 1);
            }
        }
        for (size_t i = 0; i < r.count; ++i)
        {
            net_line_begin(&line, NULL);
            np_text_str(&line.text, argv[at]);
            np_text_str(&line.text, r.addresses[i].family == 6 ? " has IPv6 address " : " has address ");
            net_address_text(&line.text, &r.addresses[i]);
            np_text_str(&line.text, " (");
            if (r.source == NET_SOURCE_DNS)
            {
                np_text_str(&line.text, "dns ");
                net_address_text(&line.text, &r.server);
                np_text_str(&line.text, " ttl ");
                np_text_u64(&line.text, r.ttl);
            }
            else
            {
                np_text_str(&line.text, r.source == NET_SOURCE_HOSTS ? "hosts" : "literal");
            }
            np_text_char(&line.text, ')');
            net_line_end(&line, 1);
        }
    }
    return status;
}
