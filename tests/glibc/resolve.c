#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static int lookup(const char* name, const char* address)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo* result;
    int rc = getaddrinfo(name, NULL, &hints, &result);
    if (rc)
    {
        fprintf(stderr, "GLIBC_FAIL getaddrinfo(%s)=%d %s\n", name, rc, gai_strerror(rc));
        return 1;
    }
    struct sockaddr_in* found = (struct sockaddr_in*)result->ai_addr;
    int correct = found->sin_family == AF_INET && found->sin_addr.s_addr == inet_addr(address);
    freeaddrinfo(result);
    return !correct;
}

// Only answer the exact IN A question. The server never forwards packets.
static int respond(int fd)
{
    static const unsigned char question[] = "\x09glibc-dns\x04test\0\0\1\0\1";
    static const unsigned char answer[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 0, 2, 42};
    unsigned char packet[512];
    struct sockaddr_in from;
    socklen_t len = sizeof from;
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    if (poll(&pfd, 1, 4000) != 1)
    {
        return 2;
    }
    ssize_t n = recvfrom(fd, packet, sizeof packet, 0, (struct sockaddr*)&from, &len);
    size_t end = 12 + sizeof question - 1;
    if (n < (ssize_t)end || packet[4] || packet[5] != 1 || memcmp(packet + 12, question, sizeof question - 1))
    {
        return 3;
    }
    packet[2] = 0x81;
    packet[3] = 0x80;
    packet[7] = 1;
    memset(packet + 8, 0, 4);
    memcpy(packet + end, answer, sizeof answer);
    end += sizeof answer;
    return sendto(fd, packet, end, 0, (struct sockaddr*)&from, len) == (ssize_t)end ? 0 : 4;
}

static int dns(void)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr*)&addr, sizeof addr))
    {
        perror("GLIBC_FAIL dns loopback bind");
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0)
    {
        perror("GLIBC_FAIL fork");
        return 1;
    }
    if (!pid)
    {
        _exit(respond(fd));
    }
    close(fd);
    int rc = lookup("glibc-dns.test.", "192.0.2.42");
    int status = -1;
    if (waitpid(pid, &status, 0) != pid || status)
    {
        fprintf(stderr, "GLIBC_FAIL dns peer status=%d\n", status);
        return 1;
    }
    return rc;
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return 2;
    }
    if (!strcmp(argv[1], "files"))
    {
        if (lookup("glibc-files.test", "192.0.2.41"))
        {
            return 1;
        }
    }
    else if (strcmp(argv[1], "dns") || dns())
    {
        return 1;
    }
    printf("GLIBC_PASS %s\n", argv[1]);
    return 0;
}
