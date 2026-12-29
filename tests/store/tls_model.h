/* Hosted transport model. No peer, cryptography or guest syscall is exercised. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#ifndef MBEDTLS_ENTROPY_HARDWARE_ALT
#error store entropy configuration was not selected
#endif

typedef struct
{
    int fd;
} mbedtls_net_context;

typedef int mbedtls_ctr_drbg_context;
typedef int mbedtls_entropy_context;
typedef int mbedtls_x509_crt;
typedef int mbedtls_ssl_context;

typedef struct
{
    int auth, roots;
} mbedtls_ssl_config;

#define PSA_SUCCESS 0
#define MBEDTLS_SSL_VERIFY_REQUIRED 2
#define MBEDTLS_ERR_SSL_WANT_READ -1
#define MBEDTLS_ERR_SSL_WANT_WRITE -2
#define MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY -3
#define psa_crypto_init() 0
#define mbedtls_entropy_init(x) ((void)(x))
#define mbedtls_ctr_drbg_init(x) ((void)(x))
#define mbedtls_x509_crt_init(x) ((void)(x))
#define mbedtls_ssl_config_init(x) memset(x, 0, sizeof(*(x)))
#define mbedtls_ssl_init(x) (*(x) = 0)
#define mbedtls_net_init(x) ((x)->fd = -1)
#define mbedtls_ssl_config_defaults(...) 0
#define mbedtls_ssl_conf_authmode(config, value) ((config)->auth = (value))
#define mbedtls_ssl_conf_ca_chain(config, roots_ptr, crl) ((config)->roots = *(roots_ptr))
#define mbedtls_ssl_conf_rng(...) ((void)0)
#define mbedtls_ssl_setup(ssl, config) ((config)->auth != MBEDTLS_SSL_VERIFY_REQUIRED || !(config)->roots)
#define mbedtls_ssl_set_hostname(ssl, host) (*(ssl) = !strcmp(host, "store.example"), !*(ssl))
#define mbedtls_ssl_set_bio(...) ((void)0)
#define mbedtls_ssl_handshake(ssl) (!*(ssl) || getenv("HANDSHAKE_FAIL"))
#define mbedtls_ssl_get_verify_result(ssl) (getenv("UNTRUSTED") != NULL)
#define mbedtls_net_free(x) ((void)0)
#define mbedtls_ssl_free(x) ((void)0)
#define mbedtls_ssl_config_free(x) ((void)0)
#define mbedtls_x509_crt_free(x) ((void)0)
#define mbedtls_ctr_drbg_free(x) ((void)0)
#define mbedtls_entropy_free(x) ((void)0)

int mbedtls_hardware_poll(void*, unsigned char*, size_t, size_t*);

static int seed(void)
{
    unsigned char buffer[32];
    size_t written;
    return mbedtls_hardware_poll(NULL, buffer, sizeof(buffer), &written) || written != sizeof(buffer);
}

#define mbedtls_ctr_drbg_seed(...) seed()

static int mbedtls_x509_crt_parse_file(int* roots, const char* path)
{
    *roots = !strcmp(path, "/var/pkg/store/mbedtls/cur/files/share/cacert.pem");
    return getenv("BAD_CA") != NULL;
}

#define net_resolve_until(host, family, server, deadline, out) ((out)->count = 1, 0)
#define net_sockaddr(address, port, out) ((out)->ss_family = AF_INET, 0)
#define socket(...) 42
#define net_set_nonblocking(fd) 0
#define connect(...) 0

static int mbedtls_ssl_write(int* ssl, const unsigned char* bytes, size_t size)
{
    (void)ssl;
    static size_t sent;
    const char* expected = getenv("REQUEST");
    size_t part = size < 7 ? size : 7;
    assert(expected && sent + part <= strlen(expected) && !memcmp(expected + sent, bytes, part));
    sent += part;
    if (size == part)
    {
        assert(sent == strlen(expected));
    }
    return (int)part;
}

static int mbedtls_ssl_read(int* ssl, unsigned char* bytes, size_t capacity)
{
    (void)ssl;
    static size_t consumed;
    const char* text = getenv("REPLY");
    assert(text && capacity);
    if (!text[consumed])
    {
        return getenv("NOTIFY") ? MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY : 0;
    }
    bytes[0] = (unsigned char)text[consumed++];
    return 1;
}
