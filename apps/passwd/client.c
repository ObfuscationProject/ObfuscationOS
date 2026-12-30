#define _GNU_SOURCE
#include "client.h"

#include "../admind/protocol.h"
#include "../login/password.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <string.h>

_Static_assert(GUI_SECRET_MAX == AD_SECRET && AD_SECRET == OK_PASSWORD_MAX, "password capacity");

const char* pw_message(enum pw_result result)
{
    switch (result)
    {
        case PW_WAITING:
            return gui_text("Changing password…", "正在更改口令…");
        case PW_CHANGED:
            return gui_text("Password changed.", "口令已更改。");
        case PW_POLICY:
            return gui_text("Use 1–128 printable ASCII characters.", "请使用 1–128 个可打印的 ASCII 字符。");
        case PW_MISMATCH:
            return gui_text("The new passwords differ.", "两次输入的新口令不一样。");
        case PW_DENIED:
            return gui_text("Wrong current password.", "当前口令不对。");
        case PW_UNKNOWN:
            return gui_text("No such account.", "没有此账户。");
        case PW_ACCOUNTS:
            return gui_text("Cannot save. Sign in again first.", "无法保存。请先重新登录。");
        case PW_INTERRUPTED:
            return gui_text(
                "An account's interrupted change waits for its login.",
                "有账户的口令更改中断，须由该账户登录完成。"
            );
        case PW_UNCERTAIN:
            return gui_text("Save unconfirmed. Try the new password at login.", "保存未确认。登录时请尝试新口令。");
        default:
            return gui_text("Cannot change password. Try again later.", "无法更改口令。请稍后再试。");
    }
}

static int submit(const struct ad_message* request)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = AD_PATH};
    struct ucred peer;
    socklen_t length = sizeof(peer);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }
    if (connect(fd, (struct sockaddr*)&address, sizeof(address)) == 0
        && getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0 && length == sizeof(peer) && !peer.uid)
    {
        char line[AD_LINE];
        size_t size = ad_encode(request, line);
        ssize_t sent = size ? send(fd, line, size, MSG_NOSIGNAL) : -1;
        gui_wipe(line, sizeof(line));
        if (sent == (ssize_t)size)
        {
            return fd;
        }
    }
    close(fd);
    return -1;
}

enum pw_result pw_control(struct pw_call* call, const char* command, const gui_secret* secret)
{
    *call = (struct pw_call){.fd = -1};
    struct ad_message request = {.kind = AD_CONTROL};
    if (!*command || strlen(command) >= sizeof(request.control))
    {
        return PW_FAILED;
    }
    if (geteuid())
    {
        if (secret->overflow || !secret->length || secret->length > AD_SECRET)
        {
            return PW_POLICY;
        }
        request.secret_size = secret->length;
        memcpy(request.secret, secret->bytes, secret->length);
    }
    strcpy(request.control, command);
    call->fd = submit(&request);
    gui_wipe(&request, sizeof(request));
    return call->fd < 0 ? PW_FAILED : PW_WAITING;
}

enum pw_result pw_start(struct pw_call* call, const char* name, const gui_secret fields[3])
{
    *call = (struct pw_call){.fd = -1};
    if ((!name && (!fields[0].length || fields[0].overflow || fields[0].length > AD_SECRET)) || fields[1].overflow
        || fields[2].overflow || !ok_password_typable((const unsigned char*)fields[1].bytes, fields[1].length))
    {
        return PW_POLICY;
    }
    if (!gui_secret_equal(&fields[1], &fields[2]))
    {
        return PW_MISMATCH;
    }
    struct ad_message request = {.kind = name ? AD_RESET : AD_PASSWD};
    if (name)
    {
        if (!*name || strlen(name) >= sizeof(request.name))
        {
            return PW_UNKNOWN;
        }
        memcpy(request.name, name, strlen(name));
    }
    else
    {
        request.current_size = fields[0].length;
        memcpy(request.current, fields[0].bytes, request.current_size);
    }
    request.secret_size = fields[1].length;
    memcpy(request.secret, fields[1].bytes, request.secret_size);
    call->fd = submit(&request);
    gui_wipe(&request, sizeof(request));
    return call->fd < 0 ? PW_FAILED : PW_WAITING;
}

enum pw_result pw_read(struct pw_call* call)
{
    ssize_t n = recv(call->fd, call->reply + call->used, sizeof(call->reply) - call->used, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return PW_WAITING;
    }
    if (n <= 0)
    {
        return PW_UNCERTAIN;
    }
    call->used += (size_t)n;
    if (!memchr(call->reply, '\n', call->used))
    {
        return call->used < sizeof(call->reply) ? PW_WAITING : PW_UNCERTAIN;
    }
    struct ad_message m;
    if (ad_parse(call->reply, call->used, &m) < 0)
    {
        return PW_UNCERTAIN;
    }
    if (m.kind == AD_OK)
    {
        return PW_CHANGED;
    }
    if (m.kind != AD_ERROR || !strcmp(m.code, "uncertain"))
    {
        return PW_UNCERTAIN;
    }
    return !strcmp(m.code, "required")      ? PW_REQUIRED
           : !strcmp(m.code, "denied")      ? PW_DENIED
           : !strcmp(m.code, "accounts")    ? PW_ACCOUNTS
           : !strcmp(m.code, "interrupted") ? PW_INTERRUPTED
           : !strcmp(m.code, "unknown")     ? PW_UNKNOWN
           : !strcmp(m.code, "policy")      ? PW_POLICY
                                            : PW_FAILED;
}
