/* The field owns a private stream. Only an ordered decision publishes an edit. */
#include "bridge.h"
#include "text_input.h"

#if OK_WINDOW_INPUT_METHOD_VERSION == 1
#include "../../lib/gui/textinput_protocol.h"

#include <sys/socket.h>
#include <unistd.h>

#include <string.h>

static int current(struct bridge_peer* peer)
{
    struct bridge_field* f = &peer->field;
    struct ok_window_text_field check = {
        .size = sizeof(check),
        .window = f->window,
        .field = f->id,
        .action = OK_WINDOW_FIELD_CHECK,
        .peer_pid = f->pid
    };
    return f->id && f->input == comp_text_input_active(&peer->session)
           && !ioctl(peer->fd, OK_WINDOW_IOC_SET_TEXT_FIELD, &check);
}

void bridge_text_finish(struct bridge_peer* peer)
{
    struct bridge_field* f = &peer->field;
    if (!f->id)
    {
        return;
    }
    if (f->watch)
    {
        wl_event_source_remove(f->watch);
    }
    if (f->socket >= 0)
    {
        close(f->socket);
    }
    struct ok_window_text_field end =
        {.size = sizeof(end), .window = f->window, .field = f->id, .action = OK_WINDOW_FIELD_END};
    while (ioctl(peer->fd, OK_WINDOW_IOC_SET_TEXT_FIELD, &end) < 0 && errno == EINTR)
    {
    }
    *f = (struct bridge_field){0};
}

static int valid(const char* s, size_t size)
{
    const char* end = memchr(s, 0, size);
    if (!end)
    {
        return 0;
    }
    while (s < end)
    {
        uint32_t code;
        char bytes[4];
        size_t n = gui_utf8_next(s, end - s, &code);
        if (!n || (size_t)gui_utf8_encode(code, bytes) != n || memcmp(s, bytes, n))
        {
            return 0;
        }
        s += n;
    }
    return 1;
}

static int proposal(int socket, uint32_t mask, void* data)
{
    struct bridge_peer* peer = data;
    struct bridge_field* f = &peer->field;
    struct bridge_edit* edit = &f->edit;
    if (!(mask & WL_EVENT_READABLE) || f->used == sizeof(*edit))
    {
        goto failed;
    }
    ssize_t n = read(socket, (char*)edit + f->used, sizeof(*edit) - f->used);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return 0;
    }
    if (n <= 0)
    {
        goto failed;
    }
    f->used += n;
    if (f->used < sizeof(*edit))
    {
        return 0;
    }
    struct bridge_tag tag = edit->tag;
    if (tag.version != 2 || tag.reserved || tag.size != sizeof(*edit) || tag.window != f->window || tag.field != f->id
        || !tag.serial || !tag.sequence || tag.sequence != f->sequence + 1 || !current(peer)
        || !valid(edit->commit, sizeof(edit->commit)) || !valid(edit->preedit, sizeof(edit->preedit)))
    {
        goto failed;
    }
    f->sequence = tag.sequence;
    tag.size = sizeof(tag);
    if (send(socket, &tag, sizeof(tag), MSG_NOSIGNAL) != sizeof(tag))
    {
        goto failed;
    }
    return 0;
failed:
    bridge_text_finish(peer);
    return 0;
}

static uint32_t clipped(int64_t n, uint32_t limit)
{
    return n < 0 ? 0 : n > limit ? limit : (uint32_t)n;
}

void comp_input_method_update(struct comp_session* session, struct comp_text_input* input, int restarted)
{
    struct bridge_peer* peer = peer_of(session->server);
    struct bridge_field* f = &peer->field;
    struct comp_surface* root = peer->keyboard_root;
    if (restarted || input != f->input || !input || input->surface != root)
    {
        bridge_text_finish(peer);
    }
    if (!input || !root || input->surface != root || !root->mapped || !root->xdg || !root->xdg->toplevel
        || !root->xdg->native.window)
    {
        return;
    }
    struct bridge_window* w = root->xdg->native.window;
    int32_t* r = input->current.rect;
    unsigned x = clipped((int64_t)r[0] - w->accepted_x, OK_WINDOW_MAX_EDGE - 1),
             y = clipped((int64_t)r[1] - w->accepted_y, OK_WINDOW_MAX_EDGE - 1);
    struct ok_window_text_field request = {
        .size = sizeof(request),
        .window = w->picture.native.window,
        .field = f->id,
        .action = f->id ? OK_WINDOW_FIELD_UPDATE : OK_WINDOW_FIELD_BEGIN,
        .caret = {x, y, clipped(r[2], OK_WINDOW_MAX_EDGE - x), clipped(r[3], OK_WINDOW_MAX_EDGE - y)}
    };
    if (ioctl(peer->fd, OK_WINDOW_IOC_SET_TEXT_FIELD, &request))
    {
        bridge_text_finish(peer);
        return;
    }
    if (f->id || !request.field)
    {
        return;
    }
    f->id = request.field;
    f->input = input;
    f->window = request.window;
    f->socket = ti_socket(0);
    pid_t pid;
    if (f->socket < 0 || !ti_peer(f->socket, &pid))
    {
        goto failed;
    }
    f->pid = pid;
    struct bridge_tag bind = {.version = 2, .size = sizeof(bind), .field = f->id, .window = f->window};
    if (!current(peer) || send(f->socket, &bind, sizeof(bind), MSG_NOSIGNAL) != sizeof(bind))
    {
        goto failed;
    }
    f->watch = wl_event_loop_add_fd(session->server->loop, f->socket, WL_EVENT_READABLE, proposal, peer);
    if (f->watch)
    {
        return;
    }
failed:
    bridge_text_finish(peer);
}

void bridge_text_event(struct bridge_peer* peer, const gui_native_wire* wire)
{
    struct bridge_field* f = &peer->field;
    if (wire->type == OK_WINDOW_EVENT_TEXT_FIELD)
    {
        if (!wire->field)
        {
            bridge_text_finish(peer);
        }
        return;
    }
    struct ok_window_event event = gui_native_decode(wire);
    if (!wire->field)
    {
        bridge_event(peer, &event);
        return;
    }
    if (wire->field != f->id || wire->window != f->window || !f->input
        || f->input != comp_text_input_active(&peer->session))
    {
        return;
    }
    int forward = wire->type == OK_WINDOW_EVENT_KEY;
    if (forward && !wire->values[2])
    {
        f->used = 0;
        bridge_event(peer, &event);
        return;
    }
    if ((!forward && wire->type != OK_WINDOW_EVENT_KEY_CONSUMED) || !wire->serial)
    {
        return;
    }
    if (f->used == sizeof(f->edit) && f->edit.tag.serial == wire->serial)
    {
        int cursor = (int)strlen(f->edit.preedit);
        struct comp_text_edit edit =
            {.commit = f->edit.commit, .preedit = f->edit.preedit, .cursor_begin = cursor, .cursor_end = cursor};
        comp_text_input_send(f->input, &edit);
    }
    f->used = 0;
    if (forward)
    {
        bridge_event(peer, &event);
    }
    if (f->id == wire->field)
    {
        struct ok_window_return_key ack =
            {.size = sizeof(ack), .serial = wire->serial, .field = f->id, .action = OK_WINDOW_KEY_DISPATCHED};
        if (ioctl(peer->fd, OK_WINDOW_IOC_RETURN_KEY, &ack))
        {
            bridge_text_finish(peer);
        }
    }
}
#else
void comp_input_method_update(struct comp_session* session, struct comp_text_input* input, int restarted)
{
}
#endif
