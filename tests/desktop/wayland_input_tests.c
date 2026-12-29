/* Exercise the actual listeners in one dispatch, without a compositor. */
#include "../../lib/gui/clipboard.c"
#include "../../lib/gui/window.c"

#include <sys/socket.h>

#include <assert.h>

static int pasted, saved, closed, expected;

static void receive(void* user, const char* text, size_t length, int error)
{
    assert(error == expected && (error || (length == 1 && text[0] == 'a')));
    ++pasted;
}

static void input(void* user, const gui_key* key)
{
    if (key->code == 47)
    {
        gui_window_paste(user);
    }
    else
    {
        assert(key->code == 31 && pasted == saved + 1);
        ++saved;
    }
}

static void close_request(void* user)
{
    assert(pasted == closed + 1);
    ++closed;
}

static unsigned pointer_mods;
static int scrolled;

static void zoom(void* user, int x, int y, int steps)
{
    assert(pointer_mods == GUI_MOD_CTRL && steps == -3);
    ++scrolled;
}

int main(void)
{
    gui_ui ui = {.menu_open = -1, .text_field = 1};
    gui_window w = {
        .handlers = {.paste = receive, .key = input, .close = close_request, .widgets = &ui},
        .mods = GUI_MOD_CTRL
    };
    w.user = &w;
    w.clip = gui_clip_new(clip_paste, &w);
    assert(w.clip);
    w.clip->text = malloc(sizeof(struct shared_text) + 1);
    assert(w.clip->text);
    w.clip->text->references = 1;
    w.clip->text->length = 1;
    w.clip->text->data[0] = 'a';
    w.handlers.pointer_mods = &pointer_mods;
    w.handlers.wheel = zoom;
    w.repeat.wheel = -3;
    pointer_axis(&w, NULL, 0, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(1));
    assert(scrolled == 1);
    keyboard_key(&w, NULL, 1, 0, 47, 1);
    keyboard_key(&w, NULL, 2, 0, 31, 1);
    toplevel_close(&w, NULL);
    assert(saved == 1 && closed == 1);
    int sockets[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    w.display = wl_display_connect_to_fd(sockets[0]);
    assert(w.display);
    for (int i = 0; i < 2; ++i)
    {
        int fds[2];
        assert(!pipe(fds));
        assert(write(fds[1], "a", 1) == 1);
        close(fds[1]);
        w.clip->fd = fds[0];
        w.clip->state = PASTE_READING;
        w.clip->deadline = now_ms() + (i ? 0 : 5000);
        expected = i ? ETIMEDOUT : 0;
        gui_paste_begin(&w.paste, &ui, 0);
        toplevel_close(&w, NULL);
    }
    expected = ECANCELED;
    gui_window_paste(&w);
    ++ui.text_field;
    toplevel_close(&w, NULL);
    assert(pasted == 4 && closed == 4);
    wl_display_disconnect(w.display);
    close(sockets[1]);
    gui_clip_free(w.clip);
}
