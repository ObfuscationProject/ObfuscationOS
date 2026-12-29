/* sessiond's client for the greeter and the desktop (client.h). */
#define _GNU_SOURCE
#include "client.h"

#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

_Static_assert(GUI_LOCALE_EN == 0 && GUI_LOCALE_ZH == 1, "OKSESS1 language");
_Static_assert(GUI_NAMES_PLAIN == 0 && GUI_NAMES_FUN == 1, "OKSESS1 name style");
_Static_assert(
    GUI_WALLPAPER_MOUNTAINS == 0 && GUI_WALLPAPER_PAPER == 1 && GUI_WALLPAPER_PLAIN == 2,
    "OKSESS1 wallpaper"
);

int sc_name_valid(const char* name)
{
    size_t length = strlen(name);
    if (!length || length >= SC_NAME || !((name[0] >= 'a' && name[0] <= 'z') || name[0] == '_'))
    {
        return 0;
    }
    return strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_-") == length;
}

size_t sc_encode(
    enum sc_request request,
    const char* value,
    unsigned id,
    const void* secret,
    size_t secret_length,
    char* out,
    size_t capacity
)
{
    if (request == SC_APPEARANCE)
    {
        if (!id || !ss_look_valid(value))
        {
            return 0;
        }
        int size = snprintf(out, capacity, "OKSESS1 APPEARANCE id=%u look=%s\n", id, value);
        return size > 0 && (size_t)size < capacity ? (size_t)size : 0;
    }
    static const char* const verbs[] = {
        "STATE",
        "USERS",
        "ENROLL_LOGIN",
        "AUTHENTICATE",
        "LOCK",
        "UNLOCK",
        "LOGOUT",
        "SHUTDOWN",
        "REBOOT",
        "WATCH",
        "APPEARANCE",
        "FAULT"
    };
    const int named = request == SC_ENROLL_LOGIN || request == SC_AUTHENTICATE;
    const int numbered = request == SC_LOCK || request == SC_UNLOCK || request == SC_LOGOUT;
    const int secretive = named || request == SC_UNLOCK;
    if ((named && !sc_name_valid(value)) || (numbered && !id) || (secretive && !secret_length))
    {
        return 0;
    }
    size_t used = (size_t)snprintf(out, capacity, "OKSESS1 %s", verbs[request]);
    if (request == SC_FAULT && used < capacity)
    {
        if (!value || !*value || strlen(value) >= SC_NAME
            || value[strspn(value, "abcdefghijklmnopqrstuvwxyz0123456789-")] || !id || id > 127)
        {
            return 0;
        }
        used += (size_t)snprintf(out + used, capacity - used, " app=%s signal=%u", value, id);
    }
    if (named && used < capacity)
    {
        used += (size_t)snprintf(out + used, capacity - used, " user=%s", value);
    }
    if (numbered && used < capacity)
    {
        used += (size_t)snprintf(out + used, capacity - used, " id=%u", id);
    }
    /* The language of the first start becomes the system's. */
    const char* locale = request != SC_ENROLL_LOGIN            ? ""
                         : gui_names_locale() == GUI_LOCALE_ZH ? " locale=zh"
                                                               : " locale=en";
    if (used + (secretive ? 8 + 2 * secret_length : 0) + strlen(locale) + 2 > capacity)
    {
        return 0;
    }
    if (secretive)
    {
        memcpy(out + used, " secret=", 8);
        gui_hex(out + used + 8, secret, secret_length);
        used += 8 + 2 * secret_length;
    }
    memcpy(out + used, locale, strlen(locale));
    used += strlen(locale);
    out[used++] = '\n';
    out[used] = 0;
    return used;
}

/* `key=` and a canonical decimal, up to a space or the end. */
static int number(const char* line, const char* key, unsigned* value)
{
    const char* at = strstr(line, key);
    if (!at || at[-1] != ' ')
    {
        return 0;
    }
    at += strlen(key);
    unsigned long long total = 0;
    size_t digits = strspn(at, "0123456789");
    if (!digits || digits > 10 || (digits > 1 && *at == '0') || (at[digits] && at[digits] != ' '))
    {
        return 0;
    }
    for (size_t index = 0; index < digits; ++index)
    {
        total = total * 10 + (unsigned)(at[index] - '0');
    }
    if (total > 0xffffffffu)
    {
        return 0;
    }
    *value = (unsigned)total;
    return 1;
}

static int word(const char* line, const char* key, char* out)
{
    const char* at = strstr(line, key);
    if (!at || at[-1] != ' ')
    {
        return 0;
    }
    at += strlen(key);
    size_t length = strcspn(at, " ");
    if (!length || length >= SC_NAME)
    {
        return 0;
    }
    memcpy(out, at, length);
    out[length] = 0;
    return 1;
}

void sc_parse(const char* line, struct sc_reply* reply)
{
    memset(reply, 0, sizeof(*reply));
    if (!strcmp(line, "END"))
    {
        reply->kind = SC_END;
        return;
    }
    if (!strncmp(line, "USER ", 5))
    {
        if (number(line, "uid=", &reply->uid) && word(line, "name=", reply->text) && sc_name_valid(reply->text))
        {
            reply->kind = SC_USER;
        }
        return;
    }
    if (strncmp(line, "OKSESS1 ", 8) && strncmp(line, "EVENT ", 6))
    {
        return;
    }
    const char* body = !strncmp(line, "OKSESS1 ", 8) ? line + 8 : line;
    if (!strcmp(body, "OK"))
    {
        reply->kind = SC_OK;
    }
    else if (!strncmp(body, "ERROR ", 6))
    {
        if (word(line, "code=", reply->text))
        {
            reply->kind = SC_ERROR;
        }
    }
    else if (!strncmp(body, "CREATED", 7))
    {
        if (!strncmp(body, "CREATED id=", 11) && !strchr(body + 11, ' ') && number(line, "id=", &reply->id)
            && reply->id)
        {
            reply->kind = SC_CREATED;
        }
    }
    else if (!strncmp(body, "STATE ", 6))
    {
        char accounts[SC_NAME];
        if (word(line, "accounts=", accounts) && number(line, "active=", &reply->active)
            && (!strcmp(accounts, "ready") || !strcmp(accounts, "unconfigured")))
        {
            reply->kind = SC_STATE_LINE;
            reply->unconfigured = !strcmp(accounts, "unconfigured");
        }
    }
    else if (!strncmp(body, "EVENT ", 6))
    {
        size_t length = strcspn(body + 6, " ");
        if (length && length < SC_NAME)
        {
            memcpy(reply->text, body + 6, length);
            reply->text[length] = 0;
            if (number(line, "id=", &reply->id) || !strcmp(reply->text, "shutdown"))
            {
                reply->kind = SC_EVENT;
                if (reply->id && !strncmp(body, "EVENT locked id=", 16))
                {
                    const char* look = strchr(body + 16, ' ');
                    if (look && !strncmp(look, " look=", 6) && ss_look_valid(look + 6))
                    {
                        memcpy(reply->look, look + 6, sizeof(reply->look));
                    }
                }
            }
        }
    }
    else
    {
        reply->kind = SC_OTHER;
    }
}

int sc_start(
    struct sc_call* call,
    const char* path,
    enum sc_request request,
    const char* value,
    unsigned id,
    const void* secret,
    size_t secret_length
)
{
    char line[SC_LINE];
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    sc_stop(call);
    size_t size = sc_encode(request, value, id, secret, secret_length, line, sizeof(line));
    if (!size || strlen(path) >= sizeof(address.sun_path))
    {
        gui_wipe(line, sizeof(line));
        return EINVAL;
    }
    memcpy(address.sun_path, path, strlen(path) + 1);
    int error = 0;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0 || connect(fd, (const struct sockaddr*)&address, sizeof(address)) != 0)
    {
        error = errno;
    }
    else
    {
        /* A request fits the socket's buffer: a short write is an error. */
        ssize_t sent = send(fd, line, size, MSG_NOSIGNAL);
        error = sent == (ssize_t)size ? 0 : sent < 0 ? errno : EIO;
    }
    gui_wipe(line, sizeof(line));
    if (error)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        return error;
    }
    call->fd = fd;
    call->request = request;
    call->used = 0;
    return 0;
}

int sc_read(struct sc_call* call, struct sc_reply* reply)
{
    for (;;)
    {
        char* end = memchr(call->line, '\n', call->used);
        if (end)
        {
            *end = 0;
            if (memchr(call->line, 0, (size_t)(end - call->line)))
            {
                *reply = (struct sc_reply){.kind = SC_BAD};
            }
            else
            {
                sc_parse(call->line, reply);
            }
            call->used -= (size_t)(end + 1 - call->line);
            memmove(call->line, end + 1, call->used);
            return 1;
        }
        ssize_t got = call->fd < 0 || call->used == sizeof(call->line)
                          ? 0
                          : recv(call->fd, call->line + call->used, sizeof(call->line) - call->used, 0);
        if (got > 0)
        {
            call->used += (size_t)got;
            continue;
        }
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return 0;
        }
        memset(reply, 0, sizeof(*reply));
        reply->kind = SC_CLOSED;
        sc_stop(call);
        return 1;
    }
}

int sc_final(const struct sc_call* call, const struct sc_reply* reply)
{
    if (reply->kind == SC_CLOSED || reply->kind == SC_ERROR || reply->kind == SC_BAD)
    {
        return 1;
    }
    if (call->request == SC_USERS)
    {
        return reply->kind == SC_END;
    }
    return call->request != SC_WATCH && reply->kind != SC_OTHER;
}

void sc_stop(struct sc_call* call)
{
    if (call->fd >= 0)
    {
        close(call->fd);
    }
    call->fd = -1;
    call->used = 0;
}
