#pragma once
#include "../time/zone_read.h"

#include <sys/stat.h>
#include <time.h>

#include <stdlib.h>

struct gui_clock
{
    struct stat stamp;
    struct ts_zone choice;
    char rule[TS_ZONE_SIZE];
    time_t minute;
    struct tm local;
    int valid, automatic;
};

/* Run on the UI thread, outside launch and worker callbacks. A watch
 * notification clears valid. Without a watch, check once per displayed
 * minute. The system rules have minute-aligned offsets and transitions. */
static inline int gui_local_time(struct gui_clock* clock, time_t now, struct tm* out)
{
    int seconds = (int)((now % 60 + 60) % 60);
    time_t minute = now / 60 - (now % 60 < 0);
    if (!clock->valid || minute != clock->minute)
    {
        struct stat st = {0};
        if (lstat(TS_ZONE_PATH, &st) || !clock->valid || st.st_dev != clock->stamp.st_dev
            || st.st_ino != clock->stamp.st_ino || st.st_size != clock->stamp.st_size
            || st.st_mtim.tv_sec != clock->stamp.st_mtim.tv_sec || st.st_mtim.tv_nsec != clock->stamp.st_mtim.tv_nsec)
        {
            clock->choice = ts_zone_read(clock->rule);
            clock->stamp = st;
        }
        clock->minute = minute;
        clock->valid = 1;
        clock->automatic = 0;
    }
    if (getenv("TZ"))
    {
        clock->automatic = 0;
        tzset();
        return localtime_r(&now, out) != NULL;
    }
    /* musl caches the literal /etc/localtime path. Select the checked
     * footer just for this conversion. Never export it to a child. */
    if (!clock->automatic)
    {
        if (setenv("TZ", clock->rule, 1))
        {
            return 0;
        }
        tzset();
        int ok = localtime_r(&now, &clock->local) != NULL;
        if (unsetenv("TZ") || !ok)
        {
            return 0;
        }
        clock->automatic = 1;
    }
    *out = clock->local;
    out->tm_sec = seconds;
    return 1;
}
