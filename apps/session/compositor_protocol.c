#include "compositor_protocol.h"

#include <string.h>

static size_t add(char* out, size_t size, const char* text)
{
    size_t n = strlen(text);
    memcpy(out + size, text, n);
    return size + n;
}

static size_t add_number(char* out, size_t size, uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count)
    {
        out[size++] = digits[--count];
    }
    return size;
}

size_t cp_encode(enum cp_request request, uint32_t id, uint32_t uid, char* out)
{
    static const char* const words[] = {"GREETER", "START", "LOCK", "UNLOCK", "END", "STATUS"};
    size_t size = add(out, 0, "OKCOMP1 ");
    size = add(out, size, words[request]);
    if (request != CP_GREETER && request != CP_STATUS)
    {
        size = add_number(out, add(out, size, " id="), id);
    }
    if (request == CP_GREETER || request == CP_START)
    {
        size = add_number(out, add(out, size, " uid="), uid);
    }
    out[size++] = '\n';
    out[size] = 0;
    return size;
}

struct cursor
{
    const char* text;
    size_t size, at;
};

static int take(struct cursor* in, const char* text)
{
    size_t n = strlen(text);
    if (n > in->size - in->at || memcmp(in->text + in->at, text, n))
    {
        return 0;
    }
    in->at += n;
    return 1;
}

static int number(struct cursor* in, uint32_t* value)
{
    uint64_t result = 0;
    size_t start = in->at;
    while (in->at < in->size && in->text[in->at] >= '0' && in->text[in->at] <= '9' && in->at - start < 11)
    {
        result = result * 10 + (uint64_t)(in->text[in->at++] - '0');
    }
    size_t digits = in->at - start;
    if (!digits || digits > 10 || (digits > 1 && in->text[start] == '0') || result > UINT32_MAX)
    {
        return 0;
    }
    *value = (uint32_t)result;
    return 1;
}

static int flag(struct cursor* in, int* value)
{
    uint32_t n;
    if (!number(in, &n) || n > 1)
    {
        return 0;
    }
    *value = (int)n;
    return 1;
}

/* The rest of the line as one word. */
static int word(struct cursor* in, char* out, size_t capacity)
{
    size_t n = in->size - in->at;
    if (!n || n >= capacity)
    {
        return 0;
    }
    for (size_t i = 0; i < n; ++i)
    {
        if (in->text[in->at + i] <= 32 || in->text[in->at + i] > 126)
        {
            return 0;
        }
    }
    memcpy(out, in->text + in->at, n);
    out[n] = 0;
    in->at = in->size;
    return 1;
}

int cp_parse(const char* line, size_t size, struct cp_message* m)
{
    memset(m, 0, sizeof(*m));
    if (!size || size > CP_LINE || line[size - 1] != '\n')
    {
        return -1;
    }
    struct cursor in = {line, size - 1, 0};
    enum cp_kind kind = CP_INVALID;
    if (!take(&in, "OKCOMP1 "))
    {
        return -1;
    }
    if (take(&in, "OK"))
    {
        /* Only a path directly in the compositor's directory becomes a session's WAYLAND_DISPLAY. */
        if (in.at == in.size
            || (take(&in, " display=") && word(&in, m->display, sizeof(m->display))
                && !strncmp(m->display, CP_DIRECTORY "/", sizeof(CP_DIRECTORY)) && m->display[sizeof(CP_DIRECTORY)]
                && m->display[sizeof(CP_DIRECTORY)] != '.' && !strchr(m->display + sizeof(CP_DIRECTORY), '/')))
        {
            kind = CP_OK;
        }
    }
    else if (take(&in, "ERROR code="))
    {
        if (word(&in, m->code, sizeof(m->code)))
        {
            kind = CP_ERROR;
        }
    }
    else if (take(&in, "STATUS active="))
    {
        if (number(&in, &m->active) && take(&in, " locked=") && flag(&in, &m->locked) && take(&in, " greeter=")
            && flag(&in, &m->greeter) && take(&in, " sessions=") && number(&in, &m->sessions) && take(&in, " ready=")
            && flag(&in, &m->ready) && (!m->ready || m->active))
        {
            kind = CP_STATUS_REPLY;
        }
    }
    else if (take(&in, "EVENT ready id="))
    {
        if (number(&in, &m->id) && m->id)
        {
            kind = CP_READY;
        }
    }
    else if (take(&in, "EVENT idle seconds="))
    {
        if (number(&in, &m->seconds))
        {
            kind = CP_IDLE;
        }
    }
    if (in.at != in.size)
    {
        kind = CP_INVALID;
    }
    if (kind == CP_INVALID)
    {
        memset(m, 0, sizeof(*m));
    }
    m->kind = kind;
    return kind == CP_INVALID ? -1 : 0;
}
