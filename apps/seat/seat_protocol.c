#include "seat_protocol.h"

#include <errno.h>

#include <string.h>

int sp_unsigned(const char* bytes, size_t size, uint64_t limit, uint64_t* value)
{
    uint64_t result = 0;
    if (!size || size > 20 || (size > 1 && bytes[0] == '0'))
    {
        return -1;
    }
    for (size_t i = 0; i < size; ++i)
    {
        if (bytes[i] < '0' || bytes[i] > '9')
        {
            return -1;
        }
        unsigned digit = (unsigned)(bytes[i] - '0');
        if (result > (UINT64_MAX - digit) / 10)
        {
            return -1;
        }
        result = result * 10 + digit;
    }
    if (result > limit)
    {
        return -1;
    }
    *value = result;
    return 0;
}

int sp_line(const char* bytes, size_t size)
{
    for (size_t i = 0; i < size && i < SP_LINE; ++i)
    {
        unsigned char c = (unsigned char)bytes[i];
        if (c == '\n')
        {
            return (int)(i + 1);
        }
        if (c < 32 || c > 126)
        {
            return -1;
        }
    }
    return size >= SP_LINE ? -1 : 0;
}

/* "key=value" with a canonical decimal value; advances *at past one space. */
static int field(const char* line, size_t end, size_t* at, const char* key, uint64_t limit, uint64_t* value)
{
    size_t length = strlen(key), start = *at;
    if (end - start < length + 2 || memcmp(line + start, key, length) || line[start + length] != '=')
    {
        return -1;
    }
    start += length + 1;
    size_t stop = start;
    while (stop < end && line[stop] != ' ')
    {
        ++stop;
    }
    if (sp_unsigned(line + start, stop - start, limit, value) < 0)
    {
        return -1;
    }
    *at = stop < end ? stop + 1 : stop;
    if (stop < end && *at == end)
    {
        return -1; /* trailing space */
    }
    return 0;
}

static const struct
{
    const char* word;
    enum sp_kind kind;
} words[] = {
    {"OPEN", SP_OPEN},
    {"ACQUIRED", SP_ACQUIRED},
    {"ACQUIRE-FAILED", SP_ACQUIRE_FAILED},
    {"REVOKED", SP_REVOKED},
    {"DISABLED", SP_DISABLED},
    {"STATUS", SP_STATUS},
    {"KEYBOARD", SP_KEYBOARD},
    {"MOUSE", SP_MOUSE},
    {"DEFAULTS", SP_DEFAULTS},
    {"SWITCH", SP_SWITCH},
    {"REVOKE", SP_REVOKE},
    {"OPENED", SP_OPENED},
    {"ENABLE", SP_ENABLE},
    {"DISABLE", SP_DISABLE},
    {"OK", SP_OK},
    {"ERROR", SP_ERROR},
};

int sp_parse(const char* line, size_t size, struct sp_message* message)
{
    static const char prefix[] = "OKSEAT1 ";
    memset(message, 0, sizeof(*message));
    if (size < sizeof(prefix) || size > SP_LINE || line[size - 1] != '\n' || memcmp(line, prefix, sizeof(prefix) - 1)
        || sp_line(line, size) != (int)size)
    {
        return -1;
    }
    const size_t end = size - 1;
    size_t at = sizeof(prefix) - 1, stop = at;
    while (stop < end && line[stop] != ' ')
    {
        ++stop;
    }
    enum sp_kind kind = SP_INVALID;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
    {
        if (strlen(words[i].word) == stop - at && !memcmp(line + at, words[i].word, stop - at))
        {
            kind = words[i].kind;
        }
    }
    if (kind == SP_INVALID)
    {
        return -1;
    }
    at = stop < end ? stop + 1 : stop;
    if (stop < end && at == end)
    {
        return -1;
    }
    switch (kind)
    {
        case SP_KEYBOARD:
        case SP_MOUSE:
        case SP_DEFAULTS:
            if (field(line, end, &at, "first", 1, &message->first)
                || field(line, end, &at, "second", kind == SP_DEFAULTS ? 1 : 2, &message->second))
            {
                return -1;
            }
            break;
        case SP_OPEN:
        case SP_STATUS:
        case SP_REVOKE:
        case SP_OK:
            break;
        case SP_ACQUIRED:
            if (field(line, end, &at, "grant", UINT64_MAX, &message->grant)
                || field(line, end, &at, "generation", UINT64_MAX, &message->generation) || !message->generation)
            {
                return -1;
            }
            break;
        case SP_ACQUIRE_FAILED:
            if (field(line, end, &at, "grant", UINT64_MAX, &message->grant)
                || field(line, end, &at, "errno", 4095, &message->error) || !message->error)
            {
                return -1;
            }
            break;
        case SP_REVOKED:
        case SP_DISABLED:
        case SP_ENABLE:
        case SP_DISABLE:
            if (field(line, end, &at, "grant", UINT64_MAX, &message->grant) || !message->grant)
            {
                return -1;
            }
            break;
        case SP_SWITCH:
        case SP_OPENED:
            if (field(line, end, &at, "id", UINT32_MAX, &message->id) || !message->id)
            {
                return -1;
            }
            break;
        case SP_ERROR:
        {
            static const char key[] = "code=";
            if (end - at < sizeof(key) || memcmp(line + at, key, sizeof(key) - 1))
            {
                return -1;
            }
            size_t length = end - at - (sizeof(key) - 1);
            if (!length || length >= sizeof(message->code))
            {
                return -1;
            }
            for (size_t i = 0; i < length; ++i)
            {
                char c = line[at + sizeof(key) - 1 + i];
                if (!((c >= 'a' && c <= 'z') || c == '-'))
                {
                    return -1;
                }
            }
            memcpy(message->code, line + at + sizeof(key) - 1, length);
            at = end;
            break;
        }
        default:
            return -1;
    }
    if (at != end)
    {
        return -1;
    }
    message->kind = kind;
    return 0;
}

static int append(char* out, size_t capacity, size_t* size, const char* text)
{
    size_t length = strlen(text);
    if (length >= capacity - *size)
    {
        return -1;
    }
    memcpy(out + *size, text, length);
    *size += length;
    out[*size] = 0;
    return 0;
}

static int number(char* out, size_t capacity, size_t* size, const char* key, uint64_t value)
{
    char digits[21];
    size_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    char text[24];
    for (size_t i = 0; i < count; ++i)
    {
        text[i] = digits[count - 1 - i];
    }
    text[count] = 0;
    return append(out, capacity, size, key) || append(out, capacity, size, text);
}

size_t sp_encode(const struct sp_message* message, char* out, size_t capacity)
{
    size_t size = 0;
    const char* word = 0;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
    {
        if (words[i].kind == message->kind)
        {
            word = words[i].word;
        }
    }
    if (!word || !capacity || append(out, capacity, &size, "OKSEAT1 ") || append(out, capacity, &size, word))
    {
        return 0;
    }
    int failed = 0;
    switch (message->kind)
    {
        case SP_KEYBOARD:
        case SP_MOUSE:
        case SP_DEFAULTS:
            failed = number(out, capacity, &size, " first=", message->first)
                     || number(out, capacity, &size, " second=", message->second);
            break;
        case SP_ACQUIRED:
            failed = number(out, capacity, &size, " grant=", message->grant)
                     || number(out, capacity, &size, " generation=", message->generation);
            break;
        case SP_ACQUIRE_FAILED:
            failed = number(out, capacity, &size, " grant=", message->grant)
                     || number(out, capacity, &size, " errno=", message->error);
            break;
        case SP_REVOKED:
        case SP_DISABLED:
        case SP_ENABLE:
        case SP_DISABLE:
            failed = number(out, capacity, &size, " grant=", message->grant);
            break;
        case SP_SWITCH:
        case SP_OPENED:
            failed = number(out, capacity, &size, " id=", message->id);
            break;
        case SP_ERROR:
            failed = append(out, capacity, &size, " code=") || append(out, capacity, &size, message->code);
            break;
        default:
            break;
    }
    if (failed || append(out, capacity, &size, "\n") || size > SP_LINE)
    {
        return 0;
    }
    /* The encoder must only produce what the parser accepts. */
    struct sp_message check;
    if (sp_parse(out, size, &check) < 0)
    {
        return 0;
    }
    return size;
}

const char* sp_errno_code(int error)
{
    switch (error)
    {
        case EPERM:
        case EACCES:
            return "permission";
        case ENOENT:
            return "no-client";
        case ETIMEDOUT:
            return "timeout";
        case EALREADY:
            return "already-active";
        case EBUSY:
            return "busy";
        case EINVAL:
            return "invalid";
        default:
            return "failed";
    }
}
