#ifndef OK_TIME_ZONE_H
#define OK_TIME_ZONE_H
#include <fcntl.h>
#include <unistd.h>

#include <stdint.h>
#include <string.h>

#define TS_ZONE_PATH "/run/timed.zone"

enum
{
    TS_ZONE_SIZE = 56
};

/* One TZif local time type with no transitions. The abbreviation is ±HHMM. */
static inline int ts_zone_encode(int minutes, unsigned char zone[TS_ZONE_SIZE])
{
    if (minutes < -720 || minutes > 840)
    {
        return -1;
    }
    memset(zone, 0, TS_ZONE_SIZE);
    memcpy(zone, "TZif", 4);
    zone[39] = 1;
    zone[43] = 6;
    uint32_t offset = (uint32_t)(minutes * 60);
    for (unsigned i = 0; i < 4; ++i)
    {
        zone[44 + i] = (unsigned char)(offset >> (24 - 8 * i));
    }
    zone[50] = minutes < 0 ? '-' : '+';
    if (minutes < 0)
    {
        minutes = -minutes;
    }
    zone[51] = (unsigned char)('0' + minutes / 600);
    zone[52] = (unsigned char)('0' + minutes / 60 % 10);
    zone[53] = (unsigned char)('0' + minutes % 60 / 10);
    zone[54] = (unsigned char)('0' + minutes % 10);
    return 0;
}

/* A running desktop must pick up replacements even if libc cached the zone. */
static inline int ts_zone_read(int* minutes)
{
    unsigned char zone[TS_ZONE_SIZE];
    int fd = open(TS_ZONE_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t n = read(fd, zone, sizeof(zone));
    close(fd);
    if (n != sizeof(zone) || memcmp(zone, "TZif", 4))
    {
        return -1;
    }
    uint32_t offset = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        offset = (offset << 8) | zone[44 + i];
    }
    int32_t seconds = (int32_t)offset;
    if (seconds < -43200 || seconds > 50400 || seconds % 60)
    {
        return -1;
    }
    *minutes = seconds / 60;
    return 0;
}
#endif
