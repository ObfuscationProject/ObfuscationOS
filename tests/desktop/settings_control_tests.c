/* Drive the Settings client with a simulated seat and sync record. */
#define _GNU_SOURCE
#include "../../apps/time/zone_read.h"
#include "prefs.h"

#include <poll.h>
#include <sys/socket.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static char disks[1024] = "vda 512 4096 0 0\nusb0 512 4096 1 2\n";
static char resolver[80] = "nameserver 2001:db8:1111:2222:3333:4444:5555:6666\n";

static FILE* sync_file(const char* path, const char* mode)
{
    static char value[] = "interrupted";
    if (!strcmp(path, "/run/disks"))
    {
        return fmemopen(disks, strlen(disks), mode);
    }
    static char state[] = "interface eth0\naddress6 2001:db8::1/64\napplied no\n";
    if (!strcmp(path, "/run/netd/state"))
    {
        return fmemopen(state, strlen(state), mode);
    }
    if (!strcmp(path, "/run/netd/resolv.conf"))
    {
        return fmemopen(resolver, strlen(resolver), mode);
    }
    assert(!strcmp(path, "/run/timed.sync"));
    return fmemopen(value, strlen(value), mode);
}

static int seat;
#define socket(domain, type, protocol) seat
#define connect(fd, addr, length) 0
#define getsockopt(fd, level, option, value, length) (memset(value, 0, *(length)), 0)
#define send(fd, data, size, flags) ((ssize_t)(size))
static int override;
#define ts_zone_read(rule) ((void)(rule), override ? (struct ts_zone){-1, -210} : (struct ts_zone){2, 0})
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
    assert(response("OKSEAT1 O") == PW_UNCERTAIN && response("bad\n") == PW_UNCERTAIN);
    seat = -1;
    assert(system_control(NULL, "OKSEAT1 MOUSE first=0 second=0", NULL) == PW_FAILED);
    int slow[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, slow));
    seat = slow[0];
    assert(system_control(NULL, "OKSEAT1 MOUSE first=0 second=0", NULL) == PW_UNCERTAIN);
    close(slow[1]);
    int lost = response("") == PW_UNCERTAIN;
    prefs_info info = {0};
    assert(!setenv("TZ", "JST-9", 1));
    tzset();
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    inventory(&info, 1);
    assert(info.count == 2 && !strcmp(info.lines[0], "Disk   vda") && !strcmp(info.lines[1], "System disk   usb0"));
    for (int zh = 0; zh < 2; zh++)
    {
        gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        prefs_info list = {0};
        disks[0] = 0;
        inventory(&list, 1);
        assert(!list.count);
        memset(disks, 'x', 255);
        strcpy(disks + 255, "bogus 512 4096 0 0\nbad wrong values 3 1\nvda 512 4096 1 0\n");
        inventory(&list, 1);
        assert(list.count == 1 && !strcmp(list.lines[0], zh ? "系统磁盘   vda" : "System disk   vda"));
    }
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    inspect_system(PREFS_NETWORK, &info);
    assert(strstr(info.summary, "Connected") && strstr(info.summary, "2001:db8::1/64") && !*info.address);
    assert(strstr(info.summary, "DNS 2001:db8:1111:2222:3333:4444:5555:6666") && !*info.dns);
    strcpy(resolver, "nameserver 192.0.2.53\n");
    inspect_system(PREFS_NETWORK, &info);
    assert(!strcmp(info.dns, "192.0.2.53"));
    strcpy(resolver, "nameserver 2001:db8::53\n");
    inspect_system(PREFS_NETWORK, &info);
    assert(strstr(info.summary, "DNS 2001:db8::53") && !*info.dns);
    inspect_system(PREFS_TIME, &info);
    assert(info.first == 2 && !*info.zone && strstr(info.summary, "+0900"));
    override = 1;
    settings_clock.valid = 0;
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
