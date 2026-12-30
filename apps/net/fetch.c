/* fetch: HTTP/1.1 GET over TCP with payload verification.
 *
 *   fetch [-4|-6] [-o FILE] [-s SHA256] [-t SECONDS] URL
 *
 * The host is resolved like resolve(1); each address is tried in order. The
 * body (Content-Length, chunked or close-delimited) is hashed with SHA-256
 * and, with -s, compared with the expected digest. Kernel TCP calls do not
 * sleep, so the socket is nonblocking and every wait is a poll(2). */
#include "net.h"

#include <string.h>

int main(int argc, char** argv)
{
    unsigned family = 0;
    const char *output = NULL, *expected = NULL, *text = NULL;
    uint64_t timeout_s = 60;
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "-4"))
        {
            family = 4;
        }
        else if (!strcmp(argv[i], "-6"))
        {
            family = 6;
        }
        else if (!strcmp(argv[i], "-o") && i + 1 < argc)
        {
            output = argv[++i];
        }
        else if (!strcmp(argv[i], "-s") && i + 1 < argc)
        {
            expected = argv[++i];
        }
        else if (
            !strcmp(argv[i], "-t") && i + 1 < argc
            && np_u64_parse(argv[i + 1], strlen(argv[i + 1]), 3600, &timeout_s) == 0 && timeout_s
        )
        {
            ++i;
        }
        else if (argv[i][0] != '-' && !text)
        {
            text = argv[i];
        }
        else
        {
            text = NULL, i = argc;
        }
    }
    uint8_t digest_expected[32];
    if (!text || (expected && np_hex_parse(expected, strlen(expected), digest_expected, 32) < 0))
    {
        net_print(2, NULL, "usage: fetch [-4|-6] [-o FILE] [-s SHA256] [-t SECONDS] http://HOST[:PORT]/PATH");
        return 2;
    }
    return net_download(text, family, timeout_s, timeout_s, output, expected ? digest_expected : NULL, UINT64_MAX, 0);
}
