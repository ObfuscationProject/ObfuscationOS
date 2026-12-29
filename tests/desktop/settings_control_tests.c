/* Drive the Settings client with a simulated seat and sync record. */
#define _GNU_SOURCE
#include "../../apps/time/zone.h"
#include "prefs.h"

#include <poll.h>
#include <sys/socket.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static FILE* sync_file(const char* path, const char* mode)
{
    static char value[] = "interrupted";
    assert(!strcmp(path, "/run/timed.sync"));
    return fmemopen(value, strlen(value), mode);
}

static int seat;
#define socket(domain, type, protocol) seat
#define connect(fd, addr, length) 0
#define getsockopt(fd, level, option, value, length) (memset(value, 0, *(length)), 0)
#define send(fd, data, size, flags) ((ssize_t)(size))
static int override;
#define ts_zone_read(minutes) (override ? (*(minutes) = -210, 0) : -1)
#define fopen sync_file
#include "system.h"
#undef fopen
#undef ts_zone_read
#undef send
#undef getsockopt
#undef connect
#undef socket

#define main settings_main
#include "../../apps/gui/settings/wlsettings.c"
#undef main

uint64_t gui_now_ms(void)
{
    return 0;
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    abort();
}

void gui_window_set_timer(gui_window* window, int interval_ms)
{
    abort();
}

enum pw_result pw_control(struct pw_call* call, const char* command, const gui_secret* secret)
{
    abort();
}

static enum pw_result response(const char* reply)
{
    int endpoints[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, endpoints));
    seat = endpoints[0];
    assert(write(endpoints[1], reply, strlen(reply)) == (ssize_t)strlen(reply));
    close(endpoints[1]);
    return system_control(NULL, "OKSEAT1 MOUSE first=0 second=0", NULL);
}

int main(void)
{
    assert(response("OKSEAT1 OK\n") == PW_CHANGED);
    assert(response("OKSEAT1 ERROR code=failed\n") == PW_FAILED);
    int lost = response("") == PW_UNCERTAIN;
    prefs_info info = {0};
    assert(!setenv("TZ", "JST-9", 1));
    tzset();
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    inspect_system(PREFS_TIME, &info);
    assert(!strcmp(info.zone, "540"));
    override = 1;
    int en = strstr(info.summary, "Sync interrupted") != NULL;
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    inspect_system(PREFS_TIME, &info);
    assert(!strcmp(info.zone, "-210"));
    int zh = strstr(info.summary, "同步中断") != NULL;
    if (!lost || !en || !zh)
    {
        fprintf(stderr, "Settings control checks: seat-lost=%d interrupted-en=%d interrupted-zh=%d\n", lost, en, zh);
        return 1;
    }
    return 0;
}
