/* Bounded HTTP transfers for fetch and pkg. */
#include "net.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char program[] = "fetch";

struct sink
{
    struct np_sha256 hash;
    int fd, failed;
    uint64_t left;
};

static void body(void* context, const uint8_t* bytes, size_t size)
{
    struct sink* sink = context;
    if (size > sink->left)
    {
        sink->failed = 1;
        return;
    }
    sink->left -= size;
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

static uint64_t progress(uint64_t now, uint64_t idle_ms, uint64_t end)
{
    return now >= end || end - now <= idle_ms ? end : now + idle_ms;
}

static int send_all(int fd, const char* bytes, size_t size, uint64_t idle_ms, uint64_t end, uint64_t* deadline)
{
    while (size)
    {
        ssize_t sent = send(fd, bytes, size, MSG_NOSIGNAL);
        if (sent > 0)
        {
            bytes += sent;
            size -= (size_t)sent;
            uint64_t now = net_now_ms();
            if (now >= *deadline)
            {
                errno = ETIMEDOUT;
                return -1;
            }
            *deadline = progress(now, idle_ms, end);
            continue;
        }
        if (sent < 0 && errno != EAGAIN && errno != EINTR)
        {
            return -1;
        }
        int ready = net_wait(fd, POLLOUT, *deadline, NULL);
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

int net_download(
    const char* text,
    unsigned family,
    uint64_t idle_s,
    uint64_t total_s,
    const char* output,
    const uint8_t* expected,
    uint64_t limit,
    int exact
)
{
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
    uint64_t started = net_now_ms(), idle_ms = idle_s * 1000;
    uint64_t end = total_s > (UINT64_MAX - started) / 1000 ? UINT64_MAX : started + total_s * 1000;
    uint64_t deadline = progress(started, idle_ms, end);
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
    if (request_size < 0 || send_all(fd, request, (size_t)request_size, idle_ms, end, &deadline) < 0)
    {
        error_line("send", request_size < 0 ? EINVAL : errno);
        close(fd);
        return 1;
    }
    struct sink sink = {.fd = -1, .left = limit};
    np_sha256_init(&sink.hash);
    char directory[256], temporary[256];
    if (output)
    {
        const char* slash = strrchr(output, '/');
        size_t prefix = slash ? (size_t)(slash - output) + 1 : 0;
        struct stat st;
        mode_t mode = 0600;
        if (!lstat(output, &st))
        {
            if (!S_ISREG(st.st_mode))
            {
                error_line(output, EINVAL);
                close(fd);
                return 1;
            }
            mode = st.st_mode & 0777;
        }
        else if (errno != ENOENT)
        {
            error_line(output, errno);
            close(fd);
            return 1;
        }
        if (strlen(output) >= sizeof(temporary) || prefix + sizeof(".XXXXXX/b") > sizeof(temporary))
        {
            error_line(output, ENAMETOOLONG);
            close(fd);
            return 1;
        }
        /* Keep the partial file private even when the final mode is public. */
        memcpy(directory, output, prefix);
        strcpy(directory + prefix, ".XXXXXX");
        mode_t mask = umask(0);
        if (mkdtemp(directory))
        {
            strcpy(temporary, directory);
            strcat(temporary, "/b");
            sink.fd = open(temporary, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, mode);
            if (sink.fd < 0)
            {
                int saved = errno;
                rmdir(directory);
                errno = saved;
            }
        }
        int saved = errno;
        umask(mask);
        if (sink.fd < 0)
        {
            error_line(output, saved);
            close(fd);
            return 1;
        }
    }
    struct np_http_parser parser;
    np_http_parser_init(&parser, body, &sink);
    enum np_http_status status = NP_HTTP_MORE;
    uint8_t buffer[4096];
    while (status == NP_HTTP_MORE && !sink.failed)
    {
        if (net_now_ms() >= deadline)
        {
            error = ETIMEDOUT;
            break;
        }
        ssize_t got = recv(fd, buffer, sizeof(buffer), 0);
        if (got > 0)
        {
            uint64_t now = net_now_ms();
            if (now >= deadline)
            {
                error = ETIMEDOUT;
                break;
            }
            deadline = progress(now, idle_ms, end);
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
    uint8_t digest[32];
    np_sha256_final(&sink.hash, digest);
    int verified = expected && !memcmp(digest, expected, 32);
    int ok = status == NP_HTTP_DONE && parser.status == 200 && (!expected || verified) && (!exact || !sink.left)
             && !sink.failed;
    if (output)
    {
        if (ok && fsync(sink.fd))
        {
            sink.failed = 1;
        }
        if (close(sink.fd))
        {
            sink.failed = 1;
        }
        if (ok && !sink.failed && rename(temporary, output))
        {
            sink.failed = 1;
        }
        if (!ok || sink.failed)
        {
            unlink(temporary);
        }
        rmdir(directory);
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
    np_text_str(&line.text, !expected ? "" : verified ? " verified" : " MISMATCH");
    net_line_end(&line, 1);
    if (sink.failed)
    {
        error_line(output, EIO);
        return 1;
    }
    return ok ? 0 : 1;
}
