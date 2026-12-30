/* Fixed, local, one-shot queries. Password checks use the asynchronous client. */
#ifndef OK_GUI_CONTROL_H
#define OK_GUI_CONTROL_H
#include "gui.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <string.h>

static inline int gui_control(const char* path, int pid, const char* request, char* reply, size_t capacity)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(address.sun_path))
    {
        return -1;
    }
    strcpy(address.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    struct ucred peer;
    socklen_t length = sizeof(peer);
    int result = -1;
    size_t size = strlen(request);
    if (!connect(fd, (struct sockaddr*)&address, sizeof(address))
        && !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) && length == sizeof(peer) && !peer.uid
        && (!pid || pid == peer.pid) && send(fd, request, size, MSG_NOSIGNAL) == (ssize_t)size)
    {
        /* Once sent, an absent reply leaves the outcome unknown. */
        result = 0;
        size_t used = 0;
        uint64_t until = gui_now_ms() + 200;
        while (used < capacity)
        {
            uint64_t now = gui_now_ms();
            struct pollfd wait = {.fd = fd, .events = POLLIN};
            if (now >= until || poll(&wait, 1, (int)(until - now)) <= 0)
            {
                break;
            }
            ssize_t n = recv(fd, reply + used, capacity - used, 0);
            if (n <= 0)
            {
                if (!n)
                {
                    result = (int)used;
                }
                break;
            }
            used += (size_t)n;
        }
    }
    close(fd);
    return result;
}
#endif
