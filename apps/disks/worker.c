#define _GNU_SOURCE
#include "../session/session.h"
#include "client.h"
#include "service.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string.h>

static int active(void* context, unsigned uid)
{
    char text[1024], query[] = "OKSESS1 LIST\n";
    int fd = disk_connect(SS_PATH);
    if (fd < 0)
    {
        return 0;
    }
    uint64_t deadline = disk_now() + 5000;
    int ok = disk_transfer(fd, query, sizeof(query) - 1, 1, deadline);
    size_t n = 0;
    while (ok && n + 1 < sizeof(text))
    {
        if (!disk_transfer(fd, text + n, 1, 0, deadline))
        {
            break;
        }
        if (!text[n++])
        {
            break;
        }
        if (n >= 5 && !memcmp(text + n - 5, "\nEND\n", 5))
        {
            text[n] = 0;
            close(fd);
            return disk_session(text, uid);
        }
    }
    close(fd);
    return 0;
}

static int answer(void* context, unsigned event, const struct disk_row* row)
{
    struct disk_reply reply = {.magic = DISK_MAGIC, .result = event};
    if (row)
    {
        reply.row = *row;
    }
    if (!disk_transfer(0, &reply, sizeof(reply), 1, disk_now() + 5000))
    {
        return 0;
    }
    char confirm;
    return event != DISK_CONFIRM || (disk_transfer(0, &confirm, 1, 0, disk_now() + 10000) && confirm == 'Y');
}

int main(void)
{
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (geteuid() || getsockopt(0, SOL_SOCKET, SO_PEERCRED, &peer, &size) || size != sizeof(peer))
    {
        return 1;
    }
    struct disk_request request;
    struct disk_service s = {.active = active, .send = answer};
    if (!answer(NULL, DISK_READY, NULL) || !disk_transfer(0, &request, sizeof(request), 0, disk_now() + 5000))
    {
        return 1;
    }
    int result = DISK_INVALID;
    if (disk_valid(&request))
    {
        int fd = open("/run/disks.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0 || flock(fd, (request.action ? LOCK_EX : LOCK_SH) | LOCK_NB))
        {
            result = disk_error(errno);
        }
        else if (!(result = disk_devices(&s)))
        {
            result = disk_serve(&s, peer.uid, &request);
        }
        if (fd >= 0)
        {
            close(fd);
        }
    }
    return !answer(NULL, result, NULL);
}
