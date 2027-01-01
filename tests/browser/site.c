// Loopback-only fixture for the NetSurf desktop check.
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context random_state;
static mbedtls_x509_crt certificate;
static mbedtls_pk_context key;
static mbedtls_ssl_config config;

static void check(int error)
{
    if (error)
    {
        fprintf(stderr, "browser test server error %d\n", error);
        exit(1);
    }
}

static int listener(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address =
        {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    if (fd < 0 || bind(fd, (struct sockaddr*)&address, sizeof(address)) || listen(fd, 8))
    {
        perror("listen");
        exit(1);
    }
    return fd;
}

static int receive(void* context, unsigned char* bytes, size_t size)
{
    return read(*(int*)context, bytes, size);
}

static int transmit(void* context, const unsigned char* bytes, size_t size)
{
    return write(*(int*)context, bytes, size);
}

static void serve(int fd, mbedtls_ssl_context* tls)
{
    char request[4096] = {0};
    size_t used = 0;
    while (!strstr(request, "\r\n\r\n"))
    {
        int n = tls ? mbedtls_ssl_read(tls, (unsigned char*)request + used, sizeof(request) - 1 - used)
                    : read(fd, request + used, sizeof(request) - 1 - used);
        if (n <= 0)
        {
            return;
        }
        used += n;
    }
    char path[128];
    if (sscanf(request, "GET %127s", path) != 1)
    {
        return;
    }
    printf("GET %s%s\n", path, strstr(request, "page=seen") ? " cookie" : "");
    const char* mime = "text/html; charset=utf-8";
    char body[8192];
    int length;
    if (!strcmp(path, "/style.css"))
    {
        mime = "text/css";
        length = snprintf(
            body,
            sizeof(body),
            "body{margin:32px;background:#f2f7fc;color:#163550;font:18px sans-serif}"
            "h1{color:#135082;font-size:32px}a{color:#116852}input{font-size:20px}"
            "p{margin:16px 0}.end{margin-top:600px}"
        );
    }
    else if (
        !strcmp(path, "/image.png") || !strcmp(path, "/base.jpg") || !strcmp(path, "/progressive.jpg")
        || !strcmp(path, "/damaged.jpg")
    )
    {
        char file[40];
        int png = !strcmp(path, "/image.png");
        mime = png ? "image/png" : "image/jpeg";
        snprintf(file, sizeof(file), "/etc%s", png ? "/site.png" : path);
        FILE* image = fopen(file, "rb");
        if (!image)
        {
            return;
        }
        length = fread(body, 1, sizeof(body), image);
        fclose(image);
    }
    else
    {
        length = snprintf(
            body,
            sizeof(body),
            "<!doctype html><html><head><title>Local test</title>"
            "<link rel=stylesheet href=/style.css></head><body>"
            "<img src=/image.png alt=Logo> <img src=/base.jpg alt=Baseline> "
            "<img src=/progressive.jpg alt=Progressive> <img src=/damaged.jpg width=80 height=40 alt=Broken><h1>%s</h1>"
            "<p>你好，世界！ HTML &amp; CSS browser test.</p>"
            "<form><input name=q size=26><input type=submit value=Send></form>"
            "<p><a href=https://localhost:8443/secure>Open secure page</a></p>"
            "<p><a href=https://127.0.0.1:8443/wrong>Try a mismatched certificate</a></p>"
            "<p><input type=password size=18></p>"
            "<p class=end>End of the scroll test</p></body></html>",
            tls ? "HTTPS with a trusted test CA" : "HTTP on ObfuscationOS"
        );
    }
    char response[9000];
    int header = snprintf(
        response,
        sizeof(response),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
        "Cache-Control: max-age=7200\r\nSet-Cookie: page=seen; Max-Age=3600; Path=/\r\nConnection: close\r\n\r\n",
        mime,
        length
    );
    memcpy(response + header, body, length);
    size_t left = header + length;
    unsigned char* at = (unsigned char*)response;
    while (left)
    {
        int n = tls ? mbedtls_ssl_write(tls, at, left) : write(fd, at, left);
        if (n <= 0)
        {
            return;
        }
        left -= n;
        at += n;
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    setbuf(stdout, NULL);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&random_state);
    check(mbedtls_ctr_drbg_seed(&random_state, mbedtls_entropy_func, &entropy, NULL, 0));
    mbedtls_x509_crt_init(&certificate);
    check(mbedtls_x509_crt_parse_file(&certificate, "/etc/site.pem"));
    mbedtls_pk_init(&key);
    check(mbedtls_pk_parse_keyfile(&key, "/etc/site.key", NULL, mbedtls_ctr_drbg_random, &random_state));
    mbedtls_ssl_config_init(&config);
    check(mbedtls_ssl_config_defaults(
        &config,
        MBEDTLS_SSL_IS_SERVER,
        MBEDTLS_SSL_TRANSPORT_STREAM,
        MBEDTLS_SSL_PRESET_DEFAULT
    ));
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &random_state);
    check(mbedtls_ssl_conf_own_cert(&config, &certificate, &key));
    struct pollfd sockets[] = {{.fd = listener(8080), .events = POLLIN}, {.fd = listener(8443), .events = POLLIN}};
    puts("Test site ready");
    while (poll(sockets, 2, -1) > 0)
    {
        for (int i = 0; i < 2; i++)
        {
            if (!(sockets[i].revents & POLLIN))
            {
                continue;
            }
            int fd = accept(sockets[i].fd, NULL, NULL);
            if (fd < 0)
            {
                continue;
            }
            if (i)
            {
                mbedtls_ssl_context tls;
                mbedtls_ssl_init(&tls);
                check(mbedtls_ssl_setup(&tls, &config));
                mbedtls_ssl_set_bio(&tls, &fd, transmit, receive, NULL);
                int result = mbedtls_ssl_handshake(&tls);
                if (!result)
                {
                    serve(fd, &tls);
                    mbedtls_ssl_close_notify(&tls);
                }
                else
                {
                    printf("Handshake stopped %d\n", result);
                }
                mbedtls_ssl_free(&tls);
            }
            else
            {
                serve(fd, NULL);
            }
            close(fd);
        }
    }
    return 0;
}
