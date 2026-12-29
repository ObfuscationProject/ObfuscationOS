/* One verified GET for a store artifact. */
#include "net.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CA_FILE "/var/pkg/store/mbedtls/cur/files/share/cacert.pem"
#define BODY_MAX (33u * 1024u * 1024u)

static int parse_url(const char* text, struct np_url* url)
{
    /* Reuse the HTTP authority and request-target checks. */
    char input[NP_URL_HOST_MAX + NP_URL_PATH_MAX + 32];
    if (strncmp(text, "https://", 8) || strlen(text) >= sizeof(input) || strchr(text, '#'))
    {
        return -1;
    }
    strcpy(input, "http://");
    strcpy(input + 7, text + 8);
    struct np_address literal;
    if (np_url_parse(input, url) || !net_address_parse(url->host, &literal))
    {
        return -1;
    }
    if (text[8 + strlen(url->host)] != ':')
    {
        url->port = 443;
    }
    return 0;
}

static int dial(const struct np_url* url, uint64_t deadline)
{
    struct net_resolution resolved;
    /* Half the time at most: an address without time to connect is of no use. */
    const uint64_t now = net_now_ms(), half = now + (deadline > now ? (deadline - now) / 2 : 0);
    if (net_resolve_until(url->host, 0, NULL, half, &resolved))
    {
        return -1;
    }
    for (size_t i = 0; i < resolved.count; ++i)
    {
        struct sockaddr_storage address;
        socklen_t size = net_sockaddr(&resolved.addresses[i], url->port, &address);
        int fd = socket(address.ss_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
        {
            continue;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (!net_set_nonblocking(fd)
            && (!connect(fd, (struct sockaddr*)&address, size)
                || (errno == EINPROGRESS && net_wait(fd, POLLOUT, deadline, NULL) == 1
                    && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) && !error)))
        {
            return fd;
        }
        close(fd);
    }
    return -1;
}

static int retry(int fd, int result, uint64_t deadline)
{
    if (result != MBEDTLS_ERR_SSL_WANT_READ && result != MBEDTLS_ERR_SSL_WANT_WRITE)
    {
        return 0;
    }
    return net_wait(fd, result == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT, deadline, NULL) == 1;
}

struct output
{
    FILE* file;
    size_t left;
    int failed;
};

static void write_body(void* context, const uint8_t* data, size_t length)
{
    struct output* out = context;
    if (out->failed || length > out->left || fwrite(data, 1, length, out->file) != length)
    {
        out->failed = 1;
        return;
    }
    out->left -= length;
}

static int receive(mbedtls_ssl_context* ssl, int fd, uint64_t deadline, const char* path)
{
    char temporary[256];
    if (strlen(path) + sizeof(".XXXXXX") > sizeof(temporary))
    {
        return -1;
    }
    strcpy(temporary, path);
    strcat(temporary, ".XXXXXX");
    int file = mkstemp(temporary);
    if (file < 0)
    {
        return -1;
    }
    struct output out = {.file = fdopen(file, "wb"), .left = BODY_MAX};
    if (!out.file)
    {
        close(file);
        unlink(temporary);
        return -1;
    }
    struct np_http_parser parser;
    np_http_parser_init(&parser, write_body, &out);
    enum np_http_status status = NP_HTTP_MORE;
    while (status == NP_HTTP_MORE && !out.failed && net_now_ms() < deadline)
    {
        unsigned char buffer[4096];
        int n = mbedtls_ssl_read(ssl, buffer, sizeof(buffer));
        if (n > 0)
        {
            status = np_http_feed(&parser, buffer, (size_t)n);
        }
        else if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
        {
            status = np_http_finish(&parser);
            break;
        }
        else if (!retry(fd, n, deadline))
        {
            /* A raw EOF cannot authenticate a close-delimited body. */
            break;
        }
    }
    int ok = status == NP_HTTP_DONE && parser.status == 200 && !out.failed && !fflush(out.file) && !fsync(file);
    if (fclose(out.file) || !ok || rename(temporary, path))
    {
        unlink(temporary);
        return -1;
    }
    return 0;
}

static int fetch(mbedtls_ssl_context* ssl, mbedtls_net_context* net, const struct np_url* url, const char* path)
{
    uint64_t deadline = net_now_ms() + 60000;
    if (mbedtls_ssl_set_hostname(ssl, url->host) || (net->fd = dial(url, deadline)) < 0)
    {
        return -1;
    }
    mbedtls_ssl_set_bio(ssl, net, mbedtls_net_send, mbedtls_net_recv, NULL);
    int result;
    do
    {
        result = mbedtls_ssl_handshake(ssl);
    } while (retry(net->fd, result, deadline));
    if (result || mbedtls_ssl_get_verify_result(ssl))
    {
        fputs("https-fetch: TLS handshake or certificate verification failed\n", stderr);
        return -1;
    }
    char request[NP_URL_PATH_MAX + NP_URL_HOST_MAX + 128];
    int size = snprintf(
        request,
        sizeof(request),
        "GET %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n\r\n",
        url->path,
        url->host,
        (unsigned)url->port
    );
    if (size <= 0 || (size_t)size >= sizeof(request))
    {
        return -1;
    }
    for (int sent = 0; sent < size;)
    {
        result = mbedtls_ssl_write(ssl, (unsigned char*)request + sent, (size_t)(size - sent));
        if (result > 0)
        {
            sent += result;
        }
        else if (!retry(net->fd, result, deadline))
        {
            return -1;
        }
    }
    return receive(ssl, net->fd, deadline, path);
}

int main(int argc, char** argv)
{
    struct np_url url;
    int check = argc == 2 && !strcmp(argv[1], "--check");
    if (!check && (argc != 3 || parse_url(argv[1], &url)))
    {
        fputs("usage: https-fetch https://NAME[:PORT]/PATH FILE | --check\n", stderr);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context rng;
    mbedtls_x509_crt roots;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    mbedtls_net_context net;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&rng);
    mbedtls_x509_crt_init(&roots);
    mbedtls_ssl_config_init(&config);
    mbedtls_ssl_init(&ssl);
    mbedtls_net_init(&net);
    int status = 1;
    if (psa_crypto_init() != PSA_SUCCESS || mbedtls_ctr_drbg_seed(&rng, mbedtls_entropy_func, &entropy, NULL, 0)
        || mbedtls_x509_crt_parse_file(&roots, CA_FILE)
        || mbedtls_ssl_config_defaults(
            &config,
            MBEDTLS_SSL_IS_CLIENT,
            MBEDTLS_SSL_TRANSPORT_STREAM,
            MBEDTLS_SSL_PRESET_DEFAULT
        ))
    {
        fputs("https-fetch: TLS, entropy or CA bundle unavailable\n", stderr);
        goto done;
    }
    mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&config, &roots, NULL);
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &rng);
    if (mbedtls_ssl_setup(&ssl, &config) || (!check && fetch(&ssl, &net, &url, argv[2])))
    {
        fputs("https-fetch: transfer failed\n", stderr);
        goto done;
    }
    puts(check ? "TLS and CA bundle ready" : "HTTPS download complete");
    status = 0;
done:
    mbedtls_net_free(&net);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_x509_crt_free(&roots);
    mbedtls_ctr_drbg_free(&rng);
    mbedtls_entropy_free(&entropy);
    return status;
}
