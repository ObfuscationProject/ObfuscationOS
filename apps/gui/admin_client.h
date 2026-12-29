#pragma once
#include "../admind/protocol.h"
#include "gui.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>

_Static_assert(GUI_SECRET_MAX == AD_SECRET, "password capacity");

static inline int gui_admin_auth(int* socket_fd, int* auth_failed, gui_secret* password)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = AD_PATH};
    struct ucred peer;
    socklen_t length = sizeof(peer);
    int fd = *socket_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    int result = -1;
    if (fd >= 0 && password->length && !password->overflow && password->length <= AD_SECRET
        && !connect(fd, (struct sockaddr*)&address, sizeof(address))
        && !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) && length == sizeof(peer) && !peer.uid)
    {
        struct ad_message m = {.kind = AD_AUTH, .secret_size = password->length};
        memcpy(m.secret, password->bytes, password->length);
        char line[AD_LINE];
        size_t n = ad_encode(&m, line);
        gui_wipe(&m, sizeof(m));
        if (n)
        {
            /* A busy service can reply and close before our first write. */
            *auth_failed = send(fd, line, n, MSG_NOSIGNAL) != (ssize_t)n;
            result = 0;
        }
        gui_wipe(line, sizeof(line));
    }
    gui_secret_clear(password);
    return result;
}

/* Keep the slave open through EXIT, as admin does. No terminal input
 * comes from the keyboard. Only a request to stop goes to the master. */
static inline int gui_admin_terminal(int* master, int* slave, unsigned* number)
{
    int fd = *master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || grantpt(fd) || unlockpt(fd) || ioctl(fd, TIOCGPTN, number))
    {
        return -1;
    }
    char path[32];
    snprintf(path, sizeof(path), "/dev/pts/%u", *number);
    *slave = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    struct termios settings;
    if (*slave < 0 || tcgetattr(*slave, &settings))
    {
        return -1;
    }
    cfmakeraw(&settings);
    return tcsetattr(*slave, TCSANOW, &settings);
}
