#pragma once
#include "zone.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static inline struct ts_zone ts_zone_read(char rule[TS_ZONE_SIZE])
{
    unsigned char bytes[TS_ZONE_SIZE + 1];
    size_t n = 0;
    int fd = open(TS_ZONE_PATH, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0)
    {
        while (n < sizeof(bytes))
        {
            ssize_t got = read(fd, bytes + n, sizeof(bytes) - n);
            if (got < 0 && errno == EINTR)
            {
                continue;
            }
            if (got <= 0)
            {
                if (got < 0)
                {
                    n = 0;
                }
                break;
            }
            n += got;
        }
        close(fd);
    }
    struct ts_zone choice = {0};
    if (!ts_zone_decode(bytes, n, &choice))
    {
        memcpy(rule, bytes + TS_RULE_START, n - TS_RULE_OVERHEAD);
        rule[n - TS_RULE_OVERHEAD] = 0;
        return choice;
    }
    strcpy(rule, ts_cities[choice.city].rule);
    return choice;
}
