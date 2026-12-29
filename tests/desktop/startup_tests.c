/* Startup I/O over regular files and a model window connection. */
#define _GNU_SOURCE
#include "../../lib/gui/native/pictures.c"
#include "desktop.h"

#include <sys/ioctl.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned destroyed, loads;
static size_t bytes_read;

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    assert(fd == 10 && op == OK_WINDOW_IOC_DESTROY_BUFFER);
    ++destroyed;
    return 0;
}

ssize_t __real_read(int, void*, size_t);

ssize_t __wrap_read(int fd, void* data, size_t capacity)
{
    ssize_t n = __real_read(fd, data, capacity);
    if (n > 0)
    {
        bytes_read += (size_t)n;
    }
    return n;
}

int __real_gui_read_regular(const char*, size_t, char**, size_t*);

int __wrap_gui_read_regular(const char* path, size_t max, char** data, size_t* size)
{
    ++loads;
    if (!strcmp(path, GUI_SETTINGS))
    {
        return ENOENT;
    }
    return __real_gui_read_regular(path, max, data, size);
}

static void wallpaper(void)
{
    gui_window window = {.fd = 10, .whole = 1};
    uint32_t pixels[2] = {1, 2};
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 2, 1, 2);
    gui_canvas_clip(&canvas, 0, 0, 1, 1);
    window.paints_background = 1;
    paint(&window, &canvas);
    assert(pixels[0] == 1 && pixels[1] == 2);
    window.paints_background = 0;
    paint(&window, &canvas);
    assert(pixels[0] == GUI_CANVAS_BG && pixels[1] == 2);
    window.pictures[0].number = 1;
    window.client.busy[0] = 1;
    assert(!native_trim(&window, 0) && !destroyed);
    window.client.busy[0] = 0;
    window.client.retry_slot = 0;
    window.client.retry_ms = 1;
    assert(!native_trim(&window, 0) && !destroyed);
    window.client.retry_ms = 0;
    window.reserved = 1;
    assert(!native_trim(&window, 0) && !destroyed);
    window.reserved = 0;
    assert(!native_trim(&window, 0) && destroyed == 1 && !window.pictures[0].number);
}

static void panel(void* context, const gui_settings_view* view)
{
    char pin[32];
    assert(gui_settings_lookup(view, "pin1", pin, sizeof(pin)) && !strcmp(pin, "paint"));
    assert(gui_settings_lookup(view, "desktops", pin, sizeof(pin)) && !strcmp(pin, "3"));
    ++*(int*)context;
}

int main(void)
{
    wallpaper();
    assert(!unsetenv("OKGUI_SETTINGS") && !unsetenv("HOME"));
    char value[16];
    assert(!gui_settings_get("missing-test-key", value, sizeof(value)) && loads == 1);
    loads = 0;
    assert(!setenv("OKGUI_SETTINGS", "settings", 1) && !setenv("OKGUI_NAMES", "registry", 1));
    FILE* f = fopen("settings", "w");
    assert(
        f && fputs("locale = zh\nwallpaper = sea\nwallpaper = paper\npin1=paint\ndesktops=3\n", f) >= 0 && !fclose(f)
    );
    f = fopen("registry", "w");
    assert(f && fputs("item\tapp\ta\tb\tc\td\n", f) >= 0 && !fclose(f));
    char name[32] = "";
    assert(!gui_appearance_load(name, sizeof(name)));
    assert(!strcmp(name, "paper") && gui_names_locale() == GUI_LOCALE_ZH && loads == 1);

    loads = 0;
    int visits = 0;
    assert(!gui_appearance_visit(name, sizeof(name), panel, &visits));
    assert(visits == 1 && loads == 1 && !strcmp(name, "paper"));

    f = fopen("state", "w");
    assert(f && fputs("interface eth0\nmethod dhcp\naddress 192.0.2.1\ngateway 192.0.2.2\n", f) >= 0);
    assert(!ftruncate(fileno(f), 4096) && !fclose(f));
    dk_net net;
    bytes_read = 0;
    assert(!dk_net_read("state", &net) && net.state == DK_NET_UP && !strcmp(net.gateway, "192.0.2.2"));
    assert(bytes_read == 256);
    f = fopen("state", "w");
    assert(f && fprintf(f, "%0250d\naddress 192.0.2.3", 0) > 0 && !fclose(f));
    assert(!dk_net_read("state", &net) && !strcmp(net.address, "192.0.2.3"));

    f = fopen("state", "w");
    assert(
        f
        && fprintf(
               f,
               "interface eth0\nmethod dhcp\naddress 192.0.2.1\ngateway 192.0.2.2\n%04100d\n"
               "address6 2001:db8::1/64\ngateway6 fe80::1\napplied no\n",
               0
           ) > 0
        && !fclose(f)
    );
    assert(
        !dk_net_read("state", &net) && net.state == DK_NET_UP && !net.address[0]
        && !strcmp(net.address6, "2001:db8::1/64") && !strcmp(net.gateway6, "fe80::1")
    );

    for (int i = 0; i < 19; ++i)
    {
        snprintf(name, sizeof(name), "app%d.desktop", i);
        f = fopen(name, "w");
        assert(f && fprintf(f, "ID=app%d\nEXEC=/bin/app%d\nNAME_KEY=help\nORDER=11\n", i, i) > 0 && !fclose(f));
    }
    dk_entry* entries;
    int skipped;
    assert(dk_entries_read(".", &entries, &skipped, NULL) == 19 && !skipped);
    free(entries);
    return 0;
}
