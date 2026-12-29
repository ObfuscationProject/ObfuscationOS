#include "protocol.h"

#include <string.h>

static const char prefix[] = "OKADMIN1 ";

static const struct form
{
    const char* word;
    enum ad_kind kind;
} forms[] = {
    {"PASSWD current=", AD_PASSWD},
    {"RESET name=", AD_RESET},
    {"AUTH secret=", AD_AUTH},
    {"CONTROL secret=", AD_CONTROL},
    {"RUN tty=", AD_RUN},
    {"OK", AD_OK},
    {"ERROR code=", AD_ERROR},
    {"EXIT status=", AD_EXIT},
    {"DISKS", AD_DISKS},
};

/* A canonical decimal up to limit; its length, or 0. */
static size_t number(const char* text, size_t size, uint32_t limit, uint32_t* value)
{
    size_t n = 0;
    uint32_t v = 0;
    while (n < size && text[n] >= '0' && text[n] <= '9')
    {
        const uint32_t digit = (uint32_t)(text[n] - '0');
        if ((n && !v) || v > (limit - digit) / 10)
        {
            return 0;
        }
        v = v * 10 + digit;
        ++n;
    }
    *value = v;
    return n;
}

static int hexadecimal(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int secret(const char* text, size_t size, unsigned char* bytes, size_t* length)
{
    if (!size || size % 2 || size / 2 > AD_SECRET)
    {
        return -1;
    }
    for (size_t i = 0; i < size; i += 2)
    {
        const int high = hexadecimal(text[i]), low = hexadecimal(text[i + 1]);
        if (high < 0 || low < 0)
        {
            return -1;
        }
        bytes[i / 2] = (unsigned char)(high << 4 | low);
    }
    *length = size / 2;
    return 0;
}

static int control(const char* text, size_t size, struct ad_message* m)
{
    size_t n = 0;
    while (n < size && text[n] != ' ')
    {
        ++n;
    }
    if (n == size || n + 1 == size || size - n - 1 >= sizeof(m->control)
        || (!(n == 1 && *text == '-') && secret(text, n, m->secret, &m->secret_size)))
    {
        return -1;
    }
    for (size_t i = n + 1; i < size; i++)
    {
        if (text[i] < ' ' || text[i] > '~')
        {
            return -1;
        }
        m->control[i - n - 1] = text[i];
    }
    return 0;
}

static int change(const char* text, size_t size, struct ad_message* m, enum ad_kind kind)
{
    static const char next[] = " new=";
    size_t n = 0;
    while (n < size && text[n] != ' ')
    {
        ++n;
    }
    if (!n || size - n < sizeof(next) || memcmp(text + n, next, sizeof(next) - 1))
    {
        return -1;
    }
    if (kind == AD_PASSWD)
    {
        if (secret(text, n, m->current, &m->current_size))
        {
            return -1;
        }
    }
    else
    {
        if (n >= AD_NAME)
        {
            return -1;
        }
        for (size_t i = 0; i < n; ++i)
        {
            if (text[i] < '!' || text[i] > '~')
            {
                return -1;
            }
        }
        memcpy(m->name, text, n);
    }
    n += sizeof(next) - 1;
    return secret(text + n, size - n, m->secret, &m->secret_size);
}

static int code(const char* text, size_t size, struct ad_message* m)
{
    if (!size || size >= AD_CODE)
    {
        return -1;
    }
    for (size_t i = 0; i < size; ++i)
    {
        if ((text[i] < 'a' || text[i] > 'z') && text[i] != '-')
        {
            return -1;
        }
    }
    memcpy(m->code, text, size);
    return 0;
}

static int run(const char* text, size_t size, struct ad_message* m)
{
    static const char key[] = " bytes=";
    const size_t k = sizeof(key) - 1, n = number(text, size, 9999, &m->value);
    if (!n || size - n <= k || memcmp(text + n, key, k))
    {
        return -1;
    }
    const size_t left = size - n - k;
    return number(text + n + k, left, AD_BYTES, &m->bytes) == left && m->bytes ? 0 : -1;
}

int ad_parse(const char* line, size_t size, struct ad_message* m)
{
    memset(m, 0, sizeof(*m));
    const size_t start = sizeof(prefix) - 1;
    if (size <= start + 1 || size > AD_LINE || line[size - 1] != '\n' || memcmp(line, prefix, start))
    {
        return -1;
    }
    const char* text = line + start;
    const size_t length = size - start - 1;
    for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); ++f)
    {
        const size_t word = strlen(forms[f].word);
        if (length < word || memcmp(text, forms[f].word, word))
        {
            continue;
        }
        const char* rest = text + word;
        const size_t left = length - word;
        const enum ad_kind kind = forms[f].kind;
        const int bad = kind == AD_CONTROL                      ? control(rest, left, m)
                        : kind == AD_AUTH                       ? secret(rest, left, m->secret, &m->secret_size)
                        : kind == AD_PASSWD || kind == AD_RESET ? change(rest, left, m, kind)
                        : kind == AD_RUN                        ? run(rest, left, m)
                        : kind == AD_ERROR                      ? code(rest, left, m)
                        : kind == AD_EXIT                       ? !left || number(rest, left, 255, &m->value) != left
                                                                : left != 0;
        if (bad)
        {
            break;
        }
        m->kind = kind;
        return 0;
    }
    memset(m, 0, sizeof(*m)); /* a refused line may have carried a secret */
    return -1;
}

static size_t put(char* out, size_t at, const char* text)
{
    const size_t n = strlen(text);
    memcpy(out + at, text, n);
    return at + n;
}

static size_t put_number(char* out, size_t at, uint32_t value)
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
        out[at++] = digits[--count];
    }
    return at;
}

static size_t put_secret(char* out, size_t at, const unsigned char* bytes, size_t length)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < length; ++i)
    {
        out[at++] = digits[bytes[i] >> 4];
        out[at++] = digits[bytes[i] & 15];
    }
    return at;
}

size_t ad_encode(const struct ad_message* m, char* out)
{
    size_t at = put(out, 0, prefix), word = at;
    for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); ++f)
    {
        if (forms[f].kind == m->kind)
        {
            at = put(out, at, forms[f].word);
        }
    }
    if (at == word || (m->kind == AD_ERROR && m->code[AD_CODE - 1]))
    {
        return 0;
    }
    if (m->kind == AD_CONTROL)
    {
        if (m->secret_size > AD_SECRET || !m->control[0] || m->control[sizeof(m->control) - 1])
        {
            return 0;
        }
        at = m->secret_size ? put_secret(out, at, m->secret, m->secret_size) : put(out, at, "-");
        at = put(out, at, " ");
        at = put(out, at, m->control);
    }
    else if (m->kind == AD_AUTH || m->kind == AD_PASSWD || m->kind == AD_RESET)
    {
        if (!m->secret_size || m->secret_size > AD_SECRET)
        {
            return 0;
        }
        if (m->kind == AD_PASSWD)
        {
            if (!m->current_size || m->current_size > AD_SECRET)
            {
                return 0;
            }
            at = put_secret(out, at, m->current, m->current_size);
        }
        if (m->kind == AD_RESET)
        {
            if (!m->name[0] || m->name[AD_NAME - 1])
            {
                return 0;
            }
            for (const char* p = m->name; *p; ++p)
            {
                if (*p < '!' || *p > '~')
                {
                    return 0;
                }
            }
            at = put(out, at, m->name);
        }
        if (m->kind != AD_AUTH)
        {
            at = put(out, at, " new=");
        }
        at = put_secret(out, at, m->secret, m->secret_size);
    }
    else if (m->kind == AD_RUN)
    {
        at = put_number(out, at, m->value);
        at = put(out, at, " bytes=");
        at = put_number(out, at, m->bytes);
    }
    else if (m->kind == AD_ERROR)
    {
        at = put(out, at, m->code);
    }
    else if (m->kind == AD_EXIT)
    {
        at = put_number(out, at, m->value);
    }
    out[at++] = '\n';
    return at;
}

int ad_strings(char* bytes, size_t size, char* strings[AD_STRINGS + 1])
{
    int count = 0;
    if (!size || bytes[size - 1])
    {
        return -1;
    }
    for (size_t at = 0; at < size; at += strlen(bytes + at) + 1)
    {
        if (count == AD_STRINGS)
        {
            return -1;
        }
        strings[count++] = bytes + at;
    }
    strings[count] = 0;
    if (count < AD_COMMAND || strings[AD_DIRECTORY][0] != '/' || (count > AD_COMMAND && !strings[AD_COMMAND][0]))
    {
        return -1;
    }
    for (const char* c = strings[AD_TERM]; *c; ++c)
    {
        const int word = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9');
        if ((!word && *c != '-' && *c != '+' && *c != '.' && *c != '_') || c - strings[AD_TERM] == 31)
        {
            return -1;
        }
    }
    return count;
}
