#define _GNU_SOURCE
#include "textinput_protocol.h"

#include <errno.h>
#include <poll.h>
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
    size_t mark = state->mark, from = mark < state->caret ? mark : state->caret;
    size_t to = mark < state->caret ? state->caret : mark;
    if (to - from > 1024)
    {
        from = to = mark = state->caret;
    }
    from = from > 256 ? from - 256 : 0;
    to += state->length - to > 256 ? 256 : state->length - to;
    while (from < state->caret && !boundary(state->text, state->length, from))
    {
        ++from;
    }
    while (to > state->caret && !boundary(state->text, state->length, to))
    {
        --to;
    }
    if (valid(state->text + from, to - from))
    {
        memcpy(request->text, state->text + from, to - from);
        request->length = (uint32_t)(to - from);
        request->caret = (uint32_t)(state->caret - from);
        request->mark = (uint32_t)(mark - from);
    }
}

int ti_request_valid(const struct ti_request* request)
{
    const struct ti_tag* tag = &request->tag;
    return tag->size == sizeof(*request) && tag->version == TI_VERSION && tag->field && tag->window && tag->sequence
           && request->code < 768 && (request->pressed == 1 || request->pressed == 2)
           && !(request->mods & ~(GUI_MOD_CAPS | GUI_MOD_SHIFT | GUI_MOD_ALT | GUI_MOD_CTRL)) && !request->reserved
           && request->terminal <= 1 && !(request->terminal && request->length) && request->length <= TI_CONTEXT
           && boundary(request->text, request->length, request->caret)
           && boundary(request->text, request->length, request->mark) && valid(request->text, request->length);
}

static int string_valid(const char* text, size_t capacity)
{
    const char* end = memchr(text, 0, capacity);
    return end && valid(text, (size_t)(end - text));
}

int ti_reply_valid(const struct ti_reply* reply, const struct ti_tag* request)
{
    const struct ti_tag* tag = &reply->tag;
    if (tag->size != sizeof(*reply) || tag->version != TI_VERSION || tag->field != request->field
        || tag->window != request->window || tag->sequence != request->sequence || reply->reserved || reply->taken > 1
        || reply->chinese > 1 || reply->rows > TI_ROWS
        || (reply->rows ? reply->selected >= reply->rows || !reply->preedit[0] : reply->selected != 0)
        || (reply->preedit[0] && (!reply->chinese || !reply->taken || reply->commit[0]))
        || !string_valid(reply->commit, sizeof(reply->commit)) || !string_valid(reply->preedit, sizeof(reply->preedit)))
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

static int transfer(int fd, const void* out, void* in, size_t length, int64_t deadline)
{
    size_t used = 0;
    while (used < length)
    {
        int64_t now = ti_now();
        if (now < 0 || now >= deadline)
        {
            return 0;
        }
        ssize_t n = out ? send(fd, (const char*)out + used, length - used, MSG_NOSIGNAL)
                        : recv(fd, (char*)in + used, length - used, 0);
        if (n > 0)
        {
            used += (size_t)n;
        }
        else if (n < 0 && errno == EAGAIN)
        {
            struct pollfd wait = {.fd = fd, .events = out ? POLLOUT : POLLIN};
            int ready = poll(&wait, 1, (int)(deadline - now));
            if (!ready || (ready < 0 && errno != EINTR))
            {
                return 0;
            }
        }
        else if (!n || errno != EINTR)
        {
            return 0;
        }
    }
    return 1;
}

int ti_exchange(int socket, const struct ti_request* request, struct ti_reply* reply)
{
    int64_t now = ti_now();
    int64_t deadline = now + TI_TIMEOUT_MS;
    return now >= 0 && transfer(socket, request, NULL, sizeof(*request), deadline)
           && transfer(socket, NULL, reply, sizeof(*reply), deadline) && ti_reply_valid(reply, &request->tag);
}
