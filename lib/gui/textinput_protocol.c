#define _GNU_SOURCE
#include "textinput_protocol.h"

#include <errno.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int valid(const char* text, size_t length)
{
    while (length)
    {
        uint32_t code;
        char bytes[4];
        size_t used = gui_utf8_next(text, length, &code);
        if (!code || (size_t)gui_utf8_encode(code, bytes) != used || memcmp(text, bytes, used))
        {
            return 0;
        }
        length -= used;
        text += used;
    }
    return 1;
}

static int boundary(const char* text, size_t length, size_t at)
{
    return at == length || (at < length && ((unsigned char)text[at] & 0xc0u) != 0x80u);
}

void ti_context(struct ti_request* request, const gui_text_state* state)
{
    request->terminal = !!state->terminal;
    request->length = request->caret = request->mark = 0;
    memset(request->text, 0, sizeof(request->text));
    if (!state->text || state->terminal || !boundary(state->text, state->length, state->caret)
        || !boundary(state->text, state->length, state->mark))
    {
        return;
    }
    size_t caret = state->caret, mark = state->mark, from = mark < caret ? mark : caret;
    size_t to = mark < state->caret ? state->caret : mark;
    if (to - from > 1024)
    {
        to = mark = caret = from;
    }
    from = from > 256 ? from - 256 : 0;
    to += state->length - to > 256 ? 256 : state->length - to;
    while (from < caret && !boundary(state->text, state->length, from))
    {
        ++from;
    }
    while (to > caret && !boundary(state->text, state->length, to))
    {
        --to;
    }
    if (valid(state->text + from, to - from))
    {
        memcpy(request->text, state->text + from, to - from);
        request->length = (uint32_t)(to - from);
        request->caret = (uint32_t)(caret - from);
        request->mark = (uint32_t)(mark - from);
    }
}

int ti_request_valid(const struct ti_request* request)
{
    const struct ti_tag* tag = &request->tag;
    return tag->size == sizeof(*request) && tag->version == TI_VERSION && tag->field && tag->window && tag->sequence
           && ((tag->kind == TI_REFRESH && !tag->serial) || tag->kind == TI_CONTEXT_READY
               || tag->kind == TI_POINTER_ACCEPTED || tag->kind == TI_POINTER_REJECTED
               || ((tag->kind == TI_STAGED || tag->kind == TI_REJECTED) && tag->serial && !request->length
                   && !request->terminal))
           && request->terminal <= 1 && !(request->terminal && request->length) && request->length <= TI_CONTEXT
           && boundary(request->text, request->length, request->caret)
           && boundary(request->text, request->length, request->mark) && valid(request->text, request->length);
}

static int string_valid(const char* text, size_t capacity)
{
    const char* end = memchr(text, 0, capacity);
    if (!end || !valid(text, (size_t)(end - text)))
    {
        return 0;
    }
    for (const char* at = text; at < end;)
    {
        uint32_t cp;
        at += gui_utf8_next(at, (size_t)(end - at), &cp);
        if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0) || cp == 0xfeff)
        {
            return 0;
        }
    }
    return 1;
}

int ti_reply_valid(const struct ti_reply* reply, const struct ti_tag* request)
{
    const struct ti_tag* tag = &reply->tag;
    if (tag->size != sizeof(*reply) || tag->version != TI_VERSION || tag->field != request->field
        || (tag->kind != TI_PROPOSAL && tag->kind != TI_POINTER) || (tag->kind == TI_PROPOSAL && !tag->serial)
        || (tag->kind == TI_POINTER && !reply->taken) || tag->window != request->window
        || tag->sequence != request->sequence || reply->reserved || reply->taken > 1 || reply->chinese > 1
        || reply->rows > TI_ROWS
        || (reply->rows ? reply->selected >= reply->rows || !reply->preedit[0] : reply->selected != 0)
        || (reply->preedit[0] && !reply->chinese) || !string_valid(reply->commit, sizeof(reply->commit))
        || !string_valid(reply->preedit, sizeof(reply->preedit)))
    {
        return 0;
    }
    for (unsigned i = 0; i < reply->rows; ++i)
    {
        if (!reply->candidates[i][0] || !string_valid(reply->candidates[i], TI_CANDIDATE))
        {
            return 0;
        }
    }
    return 1;
}

int ti_peer(int socket, pid_t* pid)
{
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &size) || size != sizeof(peer) || peer.uid != geteuid()
        || peer.pid <= 0)
    {
        return 0;
    }
    *pid = peer.pid;
    return 1;
}

int ti_socket(int listen_for_clients)
{
    const char* dir = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    struct stat st;
    if (!dir || *dir != '/' || lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)
        || snprintf(address.sun_path, sizeof(address.sun_path), "%s/ime.sock", dir) >= (int)sizeof(address.sun_path))
    {
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }
    if (listen_for_clients)
    {
        /* Only the exclusive role holder may recover a socket after a crash. */
        if (!lstat(address.sun_path, &st) && S_ISSOCK(st.st_mode) && st.st_uid == geteuid())
        {
            unlink(address.sun_path);
        }
        if (!bind(fd, (struct sockaddr*)&address, sizeof(address)) && !listen(fd, 4))
        {
            return fd;
        }
    }
    else if (!connect(fd, (struct sockaddr*)&address, sizeof(address)))
    {
        return fd;
    }
    close(fd);
    return -1;
}

int64_t ti_now(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
    {
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* One bounded nonblocking operation. A short send retires this stream. */
int ti_send(int fd, const void* packet, size_t length)
{
    ssize_t n;
    do
    {
        n = send(fd, packet, length, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == (ssize_t)length;
}

int ti_read(int fd, void* packet, size_t length, size_t* used)
{
    ssize_t n = read(fd, (char*)packet + *used, length - *used);
    if (n <= 0)
    {
        return n < 0 && (errno == EAGAIN || errno == EINTR);
    }
    *used += (size_t)n;
    return 1;
}
