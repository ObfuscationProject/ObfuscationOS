#ifndef OK_GUI_REPORTS_H
#define OK_GUI_REPORTS_H

#include <errno.h>
#include <sys/stat.h>

/* The harness installs the marker before boot. Never trust a client's environment. */
static inline int gui_reports_enabled(void)
{
#ifdef OK_HOSTED_GUI_TEST
    return 1;
#else
    static int enabled = -1;
    if (enabled < 0)
    {
        int saved = errno;
        struct stat st;
        enabled = lstat("/etc/gui-reports", &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 0022)
                  && st.st_size == 0;
        errno = saved;
    }
    return enabled;
#endif
}

#endif
