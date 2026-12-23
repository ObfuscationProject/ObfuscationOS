/* fetch: HTTP/1.1 GET over TCP with payload verification.
 *
 *   fetch [-4|-6] [-o FILE] [-s SHA256] [-t SECONDS] URL
 *
 * The host is resolved like resolve(1); each address is tried in order. The
 * body (Content-Length, chunked or close-delimited) is hashed with SHA-256
 * and, with -s, compared with the expected digest. Kernel TCP calls do not
 * sleep, so the socket is nonblocking and every wait is a poll(2). */
#include "net.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <string.h>

static const char program[] = "fetch";

struct sink
{
    struct np_sha256 hash;
    int fd, failed;
};

static void body(void* context, const uint8_t* bytes, size_t size)
{
    struct sink* sink = context;
    np_sha256_update(&sink->hash, bytes, size);
    while (sink->fd >= 0 && size && !sink->failed)
    {
        ssize_t written = write(sink->fd, bytes, size);
        if (written < 0 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            sink->failed = 1;
            break;
        }
        bytes += written;
        size -= (size_t)written;
    }
}

static void error_line(const char* what, int error)
{
    struct net_line line;
    net_line_begin(&line, program);
    np_text_str(&line.text, what);
    np_text_str(&line.text, ": ");
    np_text_str(&line.text, net_errno_name(error));
    net_line_end(&line, 2);
}

/* Nonblocking connect: 0 with a connected socket, -1 with errno. */
static int connect_to(const struct np_address* address, uint16_t port, uint64_t deadline)
{
    struct sockaddr_storage peer;
    socklen_t size = net_sockaddr(address, port, &peer);
    int fd = socket(address->family == 6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    if (net_set_nonblocking(fd) < 0)
    {
        goto failed;
    }
    if (connect(fd, (struct sockaddr*)&peer, size) == 0)
    {
        return fd;
    }
    if (errno != EINPROGRESS && errno != EAGAIN && errno != EALREADY)
    {
        goto failed;
    }
    for (;;)
    {
        short revents = 0;
        int ready = net_wait(fd, POLLOUT, deadline, &revents);
        if (ready < 0)
        {
            goto failed;
        }
        if (!ready)
        {
            errno = ETIMEDOUT;
            goto failed;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
        {
            goto failed;
        }
        if (error)
        {
            errno = error;
            goto failed;
        }
        if (revents & POLLOUT)
        {
            return fd;
        }
    }
failed:;
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
}

static int send_all(int fd, const char* bytes, size_t size, uint64_t deadline)
{
    while (size)
    {
        ssize_t sent = send(fd, bytes, size, MSG_NOSIGNAL);
        if (sent > 0)
        {
            bytes += sent;
            size -= (size_t)sent;
            continue;
        }
        if (sent < 0 && errno != EAGAIN && errno != EINTR)
        {
            return -1;
        }
        int ready = net_wait(fd, POLLOUT, deadline, NULL);
        if (ready <= 0)
        {
            if (!ready)
            {
                errno = ETIMEDOUT;
            }
            return -1;
        }
    }
    return 0;
}

int main(int argc, char** argv)
{
    unsigned family = 0;
    const char *output = NULL, *expected = NULL, *text = NULL;
    uint64_t timeout_s = 60;
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "-4"))
        {
            family = 4;
        }
        else if (!strcmp(argv[i], "-6"))
        {
            family = 6;
        }
        else if (!strcmp(argv[i], "-o") && i + 1 < argc)
        {
            output = argv[++i];
        }
        else if (!strcmp(argv[i], "-s") && i + 1 < argc)
        {
            expected = argv[++i];
        }
        else if (
            !strcmp(argv[i], "-t") && i + 1 < argc
            && np_u64_parse(argv[i + 1], strlen(argv[i + 1]), 3600, &timeout_s) == 0 && timeout_s
        )
        {
            ++i;
        }
        else if (argv[i][0] != '-' && !text)
        {
            text = argv[i];
        }
        else
        {
            text = NULL, i = argc;
        }
    }
    uint8_t digest_expected[32];
    if (!text || (expected && np_hex_parse(expected, strlen(expected), digest_expected, 32) < 0))
    {
        net_print(2, NULL, "usage: fetch [-4|-6] [-o FILE] [-s SHA256] [-t SECONDS] http://HOST[:PORT]/PATH");
        return 2;
    }
    struct np_url url;
    if (np_url_parse(text, &url) < 0)
    {
        net_print(2, program, "invalid URL (only http://HOST[:PORT]/PATH)");
        return 2;
    }
    struct net_resolution r;
    struct net_line line;
    if (net_resolve(url.host, family, NULL, &r) < 0 || !r.count)
    {
        net_line_begin(&line, program);
        np_text_str(&line.text, url.host);
        np_text_str(&line.text, ": cannot resolve (");
        np_text_str(&line.text, r.error ? net_errno_name(r.error) : net_dns_status_name(r.status));
        np_text_char(&line.text, ')');
        net_line_end(&line, 2);
        return 1;
    }
    uint64_t started = net_now_ms(), deadline = started + timeout_s * 1000;
    int fd = -1, error = 0;
    size_t chosen = 0;
    for (; chosen < r.count; ++chosen)
    {
        fd = connect_to(&r.addresses[chosen], url.port, deadline);
        if (fd >= 0)
        {
            break;
        }
        error = errno;
        net_line_begin(&line, program);
        np_text_str(&line.text, "connect ");
        net_address_text(&line.text, &r.addresses[chosen]);
        np_text_str(&line.text, ": ");
        np_text_str(&line.text, net_errno_name(error));
        net_line_end(&line, 2);
    }
    if (fd < 0)
    {
        return 1;
    }
    net_line_begin(&line, program);
    np_text_str(&line.text, "connected to ");
    net_address_text(&line.text, &r.addresses[chosen]);
    np_text_str(&line.text, " port ");
    np_text_u64(&line.text, url.port);
    np_text_str(&line.text, r.source == NET_SOURCE_DNS ? " (dns)" : r.source == NET_SOURCE_HOSTS ? " (hosts)" : "");
    net_line_end(&line, 1);

    char request[NP_URL_PATH_MAX + NP_URL_HOST_MAX + 256];
    int request_size = np_http_request_build(&url, request, sizeof(request));
    if (request_size < 0 || send_all(fd, request, (size_t)request_size, deadline) < 0)
    {
        error_line("send", request_size < 0 ? EINVAL : errno);
        close(fd);
        return 1;
    }
    struct sink sink = {.fd = -1};
    np_sha256_init(&sink.hash);
    if (output)
    {
        sink.fd = open(output, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (sink.fd < 0)
        {
            error_line(output, errno);
            close(fd);
            return 1;
        }
    }
    struct np_http_parser parser;
    np_http_parser_init(&parser, body, &sink);
    enum np_http_status status = NP_HTTP_MORE;
    uint8_t buffer[4096];
    while (status == NP_HTTP_MORE)
    {
        ssize_t got = recv(fd, buffer, sizeof(buffer), 0);
        if (got > 0)
        {
            status = np_http_feed(&parser, buffer, (size_t)got);
            continue;
        }
        if (got == 0)
        {
            status = np_http_finish(&parser);
            break;
        }
        if (errno != EAGAIN && errno != EINTR)
        {
            error = errno;
            break;
        }
        int ready = net_wait(fd, POLLIN, deadline, NULL);
        if (ready <= 0)
        {
            error = ready ? errno : ETIMEDOUT;
            break;
        }
    }
    close(fd);
    if (sink.fd >= 0 && close(sink.fd) < 0)
    {
        sink.failed = 1;
    }
    uint64_t elapsed = net_now_ms() - started;
    if (status != NP_HTTP_DONE)
    {
        net_line_begin(&line, program);
        np_text_str(&line.text, "transfer failed after ");
        np_text_u64(&line.text, parser.body_bytes);
        np_text_str(&line.text, " bytes: ");
        np_text_str(&line.text, status == NP_HTTP_ERROR ? parser.error : net_errno_name(error));
        net_line_end(&line, 2);
        return 1;
    }
    uint8_t digest[32];
    np_sha256_final(&sink.hash, digest);
    net_line_begin(&line, program);
    np_text_str(&line.text, "HTTP ");
    np_text_u64(&line.text, parser.status);
    np_text_char(&line.text, ' ');
    np_text_str(&line.text, parser.reason);
    np_text_str(&line.text, ", ");
    np_text_u64(&line.text, parser.body_bytes);
    np_text_str(&line.text, parser.chunked ? " bytes (chunked) in " : " bytes in ");
    np_text_u64(&line.text, elapsed);
    np_text_str(&line.text, " ms");
    net_line_end(&line, 1);
    net_line_begin(&line, program);
    np_text_str(&line.text, "sha256 ");
    np_text_hex(&line.text, digest, 32);
    int verified = expected && !memcmp(digest, digest_expected, 32);
    np_text_str(&line.text, !expected ? "" : verified ? " verified" : " MISMATCH");
    net_line_end(&line, 1);
    if (sink.failed)
    {
        error_line(output, EIO);
        return 1;
    }
    if (parser.status / 100 != 2)
    {
        return 1;
    }
    return expected && !verified ? 1 : 0;
}
