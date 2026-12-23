/* HTTP/1.1 client request and response framing (RFC 9112). */
#include <netproto/netproto.h>
#include <string.h>

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
}

static int equal_fold(const char* a, size_t size, const char* b)
{
    if (strlen(b) != size)
    {
        return 0;
    }
    for (size_t i = 0; i < size; ++i)
    {
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i]))
        {
            return 0;
        }
    }
    return 1;
}

int np_url_parse(const char* text, struct np_url* url)
{
    static const char scheme[] = "http://";
    memset(url, 0, sizeof(*url));
    if (strncmp(text, scheme, sizeof(scheme) - 1))
    {
        return -1;
    }
    const char *host = text + sizeof(scheme) - 1, *end = host;
    url->port = 80;
    if (*host == '[')
    {
        const char* close = strchr(host, ']');
        uint8_t address[16];
        if (!close || np_ipv6_parse(host + 1, (size_t)(close - host - 1), address) < 0)
        {
            return -1;
        }
        memcpy(url->host, host + 1, (size_t)(close - host - 1));
        url->host_is_ipv6 = 1;
        end = close + 1;
    }
    else
    {
        while (*end && *end != ':' && *end != '/' && *end != '?' && *end != '#')
        {
            ++end;
        }
        size_t size = (size_t)(end - host);
        uint8_t address[4];
        char name[NP_NAME_MAX + 1];
        if (!size || size > NP_URL_HOST_MAX)
        {
            return -1;
        }
        if (np_ipv4_parse(host, size, address) < 0 && np_name_normalize(host, size, name) < 0)
        {
            return -1;
        }
        memcpy(url->host, host, size);
    }
    if (*end == ':')
    {
        const char* digits = ++end;
        while (*end >= '0' && *end <= '9')
        {
            ++end;
        }
        uint64_t port;
        if (np_u64_parse(digits, (size_t)(end - digits), 65535, &port) < 0 || !port)
        {
            return -1;
        }
        url->port = (uint16_t)port;
    }
    if (*end == '#')
    {
        end += strlen(end);
    }
    if (!*end)
    {
        url->path[0] = '/';
        return 0;
    }
    if (*end != '/' && *end != '?')
    {
        return -1;
    }
    size_t size = strcspn(end, "#");
    if (size + (*end == '?') > NP_URL_PATH_MAX)
    {
        return -1;
    }
    size_t at = 0;
    if (*end == '?')
    {
        url->path[at++] = '/';
    }
    for (size_t i = 0; i < size; ++i)
    {
        unsigned char c = (unsigned char)end[i];
        if (c <= 0x20 || c >= 0x7f)
        {
            return -1; /* request-target is visible ASCII */
        }
        url->path[at++] = (char)c;
    }
    return 0;
}

int np_http_request_build(const struct np_url* url, char* out, size_t capacity)
{
    struct np_text text;
    np_text_init(&text, out, capacity);
    np_text_str(&text, "GET ");
    np_text_str(&text, url->path);
    np_text_str(&text, " HTTP/1.1\r\nHost: ");
    if (url->host_is_ipv6)
    {
        np_text_char(&text, '[');
    }
    np_text_str(&text, url->host);
    if (url->host_is_ipv6)
    {
        np_text_char(&text, ']');
    }
    if (url->port != 80)
    {
        np_text_char(&text, ':');
        np_text_u64(&text, url->port);
    }
    np_text_str(&text, "\r\nUser-Agent: ObfuscationOS-fetch/1\r\nAccept: */*\r\nConnection: close\r\n\r\n");
    return text.overflow ? -1 : (int)text.size;
}

void np_http_parser_init(struct np_http_parser* p, np_http_body_fn body, void* context)
{
    memset(p, 0, sizeof(*p));
    p->body = body;
    p->context = context;
}

static enum np_http_status fail(struct np_http_parser* p, const char* error)
{
    p->phase = NP_HTTP_FAILED;
    p->error = error;
    return NP_HTTP_ERROR;
}

static void trim(const char** start, size_t* size)
{
    while (*size && (**start == ' ' || **start == '\t'))
    {
        ++*start;
        --*size;
    }
    while (*size && ((*start)[*size - 1] == ' ' || (*start)[*size - 1] == '\t'))
    {
        --*size;
    }
}

static enum np_http_status status_line(struct np_http_parser* p)
{
    const char* line = p->line;
    if (p->line_size < 12 || memcmp(line, "HTTP/1.", 7) || (line[7] != '0' && line[7] != '1') || line[8] != ' ')
    {
        return fail(p, "malformed status line");
    }
    unsigned status = 0;
    for (unsigned i = 9; i < 12; ++i)
    {
        if (line[i] < '0' || line[i] > '9')
        {
            return fail(p, "malformed status code");
        }
        status = status * 10 + (unsigned)(line[i] - '0');
    }
    if (status < 100 || (p->line_size > 12 && line[12] != ' '))
    {
        return fail(p, "malformed status code");
    }
    p->status = status;
    size_t reason = p->line_size > 13 ? p->line_size - 13 : 0;
    if (reason >= sizeof(p->reason))
    {
        reason = sizeof(p->reason) - 1;
    }
    memcpy(p->reason, line + 13 - (p->line_size <= 12), reason);
    p->reason[reason] = 0;
    p->phase = NP_HTTP_HEADERS;
    return NP_HTTP_MORE;
}

static enum np_http_status header_line(struct np_http_parser* p)
{
    if (!p->line_size)
    {
        /* End of the header section (RFC 9112 section 6.3). */
        if (p->status / 100 == 1)
        {
            /* Interim response: the final one follows. */
            p->phase = NP_HTTP_STATUS;
            p->chunked = p->has_length = 0;
            return NP_HTTP_MORE;
        }
        if (p->status == 204 || p->status == 304)
        {
            p->phase = NP_HTTP_COMPLETE;
            return NP_HTTP_DONE;
        }
        if (p->chunked)
        {
            p->phase = NP_HTTP_CHUNK_SIZE;
            return NP_HTTP_MORE;
        }
        if (p->has_length)
        {
            p->remaining = p->content_length;
            p->phase = p->remaining ? NP_HTTP_BODY : NP_HTTP_COMPLETE;
            return p->remaining ? NP_HTTP_MORE : NP_HTTP_DONE;
        }
        p->close_delimited = 1;
        p->phase = NP_HTTP_BODY;
        return NP_HTTP_MORE;
    }
    const char* colon = memchr(p->line, ':', p->line_size);
    if (!colon || colon == p->line || p->line[0] == ' ' || p->line[0] == '\t')
    {
        return fail(p, "malformed header field");
    }
    size_t name_size = (size_t)(colon - p->line);
    for (size_t i = 0; i < name_size; ++i)
    {
        if (p->line[i] == ' ' || p->line[i] == '\t')
        {
            return fail(p, "whitespace in a header name");
        }
    }
    const char* value = colon + 1;
    size_t value_size = p->line_size - name_size - 1;
    trim(&value, &value_size);
    if (equal_fold(p->line, name_size, "content-length"))
    {
        uint64_t length;
        if (np_u64_parse(value, value_size, UINT64_MAX / 2, &length) < 0)
        {
            return fail(p, "invalid Content-Length");
        }
        if (p->has_length && length != p->content_length)
        {
            return fail(p, "conflicting Content-Length");
        }
        p->content_length = length;
        p->has_length = 1;
    }
    else if (equal_fold(p->line, name_size, "transfer-encoding"))
    {
        /* Only "chunked" as the final (and here only) coding is supported. */
        if (!equal_fold(value, value_size, "chunked"))
        {
            return fail(p, "unsupported Transfer-Encoding");
        }
        p->chunked = 1;
    }
    if (p->chunked)
    {
        p->has_length = 0; /* Transfer-Encoding overrides Content-Length */
    }
    return NP_HTTP_MORE;
}

static enum np_http_status chunk_size_line(struct np_http_parser* p)
{
    uint64_t size = 0;
    size_t i = 0;
    for (; i < p->line_size; ++i)
    {
        char c = p->line[i];
        int digit = c >= '0' && c <= '9'     ? c - '0'
                    : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                    : (c >= 'A' && c <= 'F') ? c - 'A' + 10
                                             : -1;
        if (digit < 0)
        {
            break;
        }
        if (size >> 59)
        {
            return fail(p, "chunk size overflow");
        }
        size = size << 4 | (uint64_t)digit;
    }
    if (!i || (i < p->line_size && p->line[i] != ';' && p->line[i] != ' ' && p->line[i] != '\t'))
    {
        return fail(p, "malformed chunk size");
    }
    if (!size)
    {
        p->phase = NP_HTTP_TRAILERS;
        return NP_HTTP_MORE;
    }
    p->remaining = size;
    p->phase = NP_HTTP_CHUNK_DATA;
    return NP_HTTP_MORE;
}

/* Accumulates one CRLF-terminated line (a bare LF is accepted). */
static int take_line(struct np_http_parser* p, const uint8_t* bytes, size_t size, size_t* at, int* complete)
{
    *complete = 0;
    while (*at < size)
    {
        char c = (char)bytes[(*at)++];
        if (p->phase == NP_HTTP_STATUS || p->phase == NP_HTTP_HEADERS || p->phase == NP_HTTP_TRAILERS)
        {
            if (++p->header_bytes > NP_HTTP_HEADER_BYTES_MAX)
            {
                return -1;
            }
        }
        if (c == '\n')
        {
            if (p->line_size && p->line[p->line_size - 1] == '\r')
            {
                --p->line_size;
            }
            p->line[p->line_size] = 0;
            *complete = 1;
            return 0;
        }
        if (p->line_size == NP_HTTP_LINE_MAX)
        {
            return -1;
        }
        p->line[p->line_size++] = c;
    }
    return 0;
}

enum np_http_status np_http_feed(struct np_http_parser* p, const uint8_t* bytes, size_t size)
{
    size_t at = 0;
    while (at < size)
    {
        switch (p->phase)
        {
            case NP_HTTP_COMPLETE:
                return NP_HTTP_DONE;
            case NP_HTTP_FAILED:
                return NP_HTTP_ERROR;
            case NP_HTTP_BODY:
            case NP_HTTP_CHUNK_DATA:
            {
                size_t take = size - at;
                if (!p->close_delimited && take > p->remaining)
                {
                    take = (size_t)p->remaining;
                }
                if (take && p->body)
                {
                    p->body(p->context, bytes + at, take);
                }
                at += take;
                p->body_bytes += take;
                if (p->close_delimited)
                {
                    break;
                }
                p->remaining -= take;
                if (!p->remaining)
                {
                    if (p->phase == NP_HTTP_BODY)
                    {
                        p->phase = NP_HTTP_COMPLETE;
                        return NP_HTTP_DONE;
                    }
                    p->phase = NP_HTTP_CHUNK_END;
                }
                break;
            }
            default:
            {
                int complete;
                if (take_line(p, bytes, size, &at, &complete) < 0)
                {
                    return fail(p, "header section too large");
                }
                if (!complete)
                {
                    break;
                }
                enum np_http_status status = NP_HTTP_MORE;
                switch (p->phase)
                {
                    case NP_HTTP_STATUS:
                        status = status_line(p);
                        break;
                    case NP_HTTP_HEADERS:
                        status = header_line(p);
                        break;
                    case NP_HTTP_CHUNK_SIZE:
                        status = chunk_size_line(p);
                        break;
                    case NP_HTTP_CHUNK_END:
                        if (p->line_size)
                        {
                            return fail(p, "chunk data not followed by CRLF");
                        }
                        p->phase = NP_HTTP_CHUNK_SIZE;
                        break;
                    case NP_HTTP_TRAILERS:
                        if (!p->line_size)
                        {
                            p->phase = NP_HTTP_COMPLETE;
                            status = NP_HTTP_DONE;
                        }
                        break;
                    default:
                        break;
                }
                p->line_size = 0;
                if (status != NP_HTTP_MORE)
                {
                    return status;
                }
            }
        }
    }
    return p->phase == NP_HTTP_COMPLETE ? NP_HTTP_DONE : p->phase == NP_HTTP_FAILED ? NP_HTTP_ERROR : NP_HTTP_MORE;
}

enum np_http_status np_http_finish(struct np_http_parser* p)
{
    if (p->phase == NP_HTTP_COMPLETE)
    {
        return NP_HTTP_DONE;
    }
    if (p->phase == NP_HTTP_BODY && p->close_delimited)
    {
        p->phase = NP_HTTP_COMPLETE;
        return NP_HTTP_DONE;
    }
    if (p->phase == NP_HTTP_FAILED)
    {
        return NP_HTTP_ERROR;
    }
    return fail(p, "connection closed before the message ended");
}
