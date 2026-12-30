/* No sender name or command on the wire. An action reopens this launcher. */
#ifndef OK_GUI_NOTIFY_H
#define OK_GUI_NOTIFY_H
#include "gui.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int gui_notify_address(struct sockaddr_un* address)
{
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    *address = (struct sockaddr_un){.sun_family = AF_UNIX};
    if (!runtime || *runtime != '/')
    {
        return -1;
    }
    int n = snprintf(address->sun_path, sizeof(address->sun_path), "%s/notify.sock", runtime);
    return n > 0 && (size_t)n < sizeof(address->sun_path) ? 0 : -1;
}

static inline int gui_notify_send(const char* bytes, size_t size)
{
    struct sockaddr_un address;
    if (gui_notify_address(&address))
    {
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    int failed = connect(fd, (struct sockaddr*)&address, sizeof(address))
                 || send(fd, bytes, size, MSG_NOSIGNAL) != (ssize_t)size;
    close(fd);
    return failed ? -1 : 0;
}

static inline int gui_notify(const char* message, int reopen)
{
    char line[176];
    if (!message || !*message || strlen(message) >= 160 || strpbrk(message, "\r\n"))
    {
        return -1;
    }
    int n = snprintf(line, sizeof(line), "OKNOTE1 %c %s\n", reopen ? 'O' : '-', message);
    return n > 0 && (size_t)n < sizeof(line) ? gui_notify_send(line, (size_t)n) : -1;
}

static inline int gui_notify_chord(unsigned code, unsigned mods)
{
    return code == 49 && (mods & ~GUI_MOD_CAPS) == (GUI_MOD_CTRL | GUI_MOD_ALT);
}

static inline int gui_notify_key(const gui_key* key)
{
    static const char request[] = "OKNOTE1 PANEL\n";
    if (!gui_notify_chord(key->code, key->mods))
    {
        return 0;
    }
    if (key->pressed == 1)
    {
        gui_notify_send(request, sizeof(request) - 1);
    }
    return 1;
}
#endif
