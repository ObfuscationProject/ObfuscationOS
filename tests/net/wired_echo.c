/* One incoming connection to the address leased by the fixture peer. */
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

static int ready(int fd, short events)
{
    struct pollfd p = {fd, events, 0};
    return poll(&p, 1, 30000) == 1 && (p.revents & events);
}

static int nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

int main(void)
{
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(9090), .sin_addr = {htonl(0xc0000232)}};
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || !nonblocking(listener) || bind(listener, (struct sockaddr*)&local, sizeof(local))
        || listen(listener, 1))
    {
        return 1;
    }
    static const char listening[] = "WIRED_ECHO ready\n";
    if (write(1, listening, sizeof(listening) - 1) < 0 || !ready(listener, POLLIN))
    {
        return 2;
    }
    int fd = accept(listener, NULL, NULL);
    if (fd < 0 || !nonblocking(fd))
    {
        return 3;
    }
    unsigned char bytes[128];
    size_t used = 0;
    while (used < sizeof(bytes))
    {
        if (!ready(fd, POLLIN))
        {
            return 4;
        }
        ssize_t n = read(fd, bytes + used, sizeof(bytes) - used);
        if (n <= 0)
        {
            return 5;
        }
        used += (size_t)n;
    }
    for (size_t i = 0; i < sizeof(bytes); ++i)
    {
        if (bytes[i] != i)
        {
            return 6;
        }
    }
    used = 0;
    while (used < sizeof(bytes))
    {
        if (!ready(fd, POLLOUT))
        {
            return 7;
        }
        ssize_t n = write(fd, bytes + used, sizeof(bytes) - used);
        if (n <= 0)
        {
            return 8;
        }
        used += (size_t)n;
    }
    if (!ready(fd, POLLIN) || read(fd, bytes, 1) != 0)
    {
        return 9;
    }
    close(fd);
    close(listener);
    static const char done[] = "WIRED_ECHO pass\n";
    return write(1, done, sizeof(done) - 1) < 0;
}
