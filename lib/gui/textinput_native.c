/* The client owns both the physical key and the uncommitted spelling. */
#include <ok/uapi/input.h>
#include "textinput.h"
#include "textinput_popup.h"
#include "textinput_protocol.h"

#include <poll.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#define RETRY_MS 1000

struct gui_text_input
{
    int (*state)(void*, gui_text_state*);
    void (*edit)(void*, const gui_text_edit*);
    void* user;
    int windows, focused, width, height;
    uint32_t window;
    int socket;
    pid_t engine;
    struct ti_tag tag;
    unsigned local;
    int64_t retry;
    char raw[TI_LETTERS + 1];
    size_t used;
    struct ti_popup popup;
    uint8_t consumed[768 / 8];
};

struct gui_text_input* gui_text_input_new(
    int (*state)(void*, gui_text_state*),
    void (*edit)(void*, const gui_text_edit*),
    void* user
)
{
    struct gui_text_input* input = calloc(1, sizeof(*input));
    if (input)
    {
        input->state = state;
        input->edit = edit;
        input->user = user;
        input->socket = input->windows = -1;
    }
    return input;
}

static int active(struct gui_text_input* input, gui_text_state* state)
{
    *state = (gui_text_state){0};
    return input->focused && input->state && input->edit && input->state(input->user, state);
}

static int current(const struct gui_text_input* input)
{
    return ti_current(input->windows, input->window, input->tag.field, input->engine);
}

static void deliver(struct gui_text_input* input, const char* commit, const char* preedit)
{
    gui_text_edit edit =
        {.commit = commit, .preedit = preedit, .commit_length = strlen(commit), .preedit_length = strlen(preedit)};
    edit.begin = edit.end = (int)edit.preedit_length;
    input->edit(input->user, &edit);
}

static void retire(struct gui_text_input* input)
{
    ti_popup_close(&input->popup, input->windows);
    if (input->socket >= 0)
    {
        close(input->socket);
        input->socket = -1;
    }
    if (input->tag.field)
    {
        ti_end(input->windows, input->window, input->tag.field);
        input->tag.field = 0;
    }
    input->used = 0;
    input->raw[0] = 0;
}

void gui_text_input_finish(struct gui_text_input* input)
{
    gui_text_state state;
    if (input->used && active(input, &state) && state.field == input->local)
    {
        char spelling[sizeof(input->raw)];
        memcpy(spelling, input->raw, input->used + 1);
        retire(input);
        deliver(input, spelling, "");
        return;
    }
    retire(input);
}

void gui_text_input_attach(struct gui_text_input* input, int windows, uint32_t window, int width, int height)
{
    gui_text_input_finish(input);
    input->windows = windows;
    input->window = window;
    input->width = width;
    input->height = height;
    input->focused = 0;
    memset(input->consumed, 0, sizeof(input->consumed));
}

int gui_text_input_fd(const struct gui_text_input* input)
{
    return input->socket;
}

void gui_text_input_sync(struct gui_text_input* input)
{
    if (!input->tag.field)
    {
        return;
    }
    gui_text_state state;
    struct pollfd peer = {.fd = input->socket, .events = POLLIN};
    if (!active(input, &state) || state.field != input->local)
    {
        retire(input);
    }
    else if (!current(input) || poll(&peer, 1, 0) > 0)
    {
        /* There are no unsolicited edits, even after a reconnect. */
        gui_text_input_finish(input);
    }
    else if (input->popup.window)
    {
        ti_popup_show(
            &input->popup,
            input->windows,
            input->engine,
            input->width,
            input->height,
            &state,
            &input->popup.page
        );
    }
}

static int start(struct gui_text_input* input, unsigned local)
{
    input->local = local;
    input->tag = (struct ti_tag){.version = TI_VERSION, .window = input->window, .size = sizeof(struct ti_request)};
    input->tag.field = ti_begin(input->windows, input->window);
    if (!input->tag.field)
    {
        return 0;
    }
    input->socket = ti_socket(0);
    return input->socket >= 0 && ti_peer(input->socket, &input->engine);
}

static int letter(char c)
{
    return (c >= 'a' && c <= 'z') || c == '\'';
}

static int offer(struct gui_text_input* input, const gui_key* key)
{
    gui_text_state state;
    if (!active(input, &state))
    {
        return 0;
    }
    const char c = key->sym == GUI_KEY_CHAR ? key->utf8[0] : 0;
    int toggle = c == ' ' && (key->mods & (GUI_MOD_CTRL | GUI_MOD_SHIFT | GUI_MOD_ALT)) == GUI_MOD_CTRL;
    if (!toggle && ti_now() < input->retry)
    {
        return 0;
    }
    if ((input->used == TI_LETTERS && letter(c)) || input->tag.sequence == UINT32_MAX)
    {
        gui_text_input_finish(input);
        if (!active(input, &state))
        {
            return 0;
        }
    }
    if ((!input->tag.field && !start(input, state.field)) || !current(input))
    {
        gui_text_input_finish(input);
        return 0;
    }
    ++input->tag.sequence;
    struct ti_request request =
        {.tag = input->tag, .code = key->code, .pressed = (uint32_t)key->pressed, .mods = key->mods};
    ti_context(&request, &state);
    struct ti_reply reply;
    if (!ti_exchange(input->socket, &request, &reply) || !current(input))
    {
        input->retry = ti_now() + RETRY_MS;
        gui_text_input_finish(input);
        return 0;
    }
    input->retry = 0;
    if (!active(input, &state) || state.field != input->local)
    {
        retire(input);
        return 0;
    }
    int composing = input->used != 0;
    if (!reply.preedit[0])
    {
        input->used = 0;
    }
    else if (letter(c))
    {
        input->raw[input->used++] = c;
    }
    else if (key->sym == GUI_KEY_BACKSPACE && input->used)
    {
        --input->used;
    }
    input->raw[input->used] = 0;
    if (composing || reply.commit[0] || reply.preedit[0])
    {
        deliver(input, reply.commit, reply.preedit);
        if (active(input, &state) && state.field == input->local && current(input))
        {
            ti_popup_show(&input->popup, input->windows, input->engine, input->width, input->height, &state, &reply);
        }
        else
        {
            gui_text_input_finish(input);
        }
    }
    return (int)reply.taken;
}

int gui_text_input_key(struct gui_text_input* input, const gui_key* key)
{
    if (key->code >= sizeof(input->consumed) * 8 || key->sym == GUI_KEY_MODIFIER || key->sym == GUI_KEY_NONE)
    {
        return 0;
    }
    uint8_t* byte = &input->consumed[key->code / 8];
    uint8_t mask = (uint8_t)(1u << (key->code % 8));
    if (!key->pressed)
    {
        int taken = !!(*byte & mask);
        *byte &= (uint8_t)~mask;
        return taken;
    }
    if (key->sym == GUI_KEY_TAB)
    {
        /* The next widget may be a password field. */
        gui_text_input_finish(input);
        *byte &= (uint8_t)~mask;
        return 0;
    }
    gui_text_input_sync(input);
    int taken = offer(input, key);
    if (key->pressed == 1)
    {
        *byte = (uint8_t)((*byte & ~mask) | (taken ? mask : 0));
    }
    return taken;
}

int gui_text_input_event(struct gui_text_input* input, const struct ok_window_event* event)
{
    if (event->type == OK_WINDOW_EVENT_SYNC_LOST || event->type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        gui_text_input_finish(input);
        memset(input->consumed, 0, sizeof(input->consumed));
        input->focused = event->type == OK_WINDOW_EVENT_SYNC_LOST && event->window == input->window;
    }
    else if (event->window && event->window == input->popup.window)
    {
        if (event->type == OK_WINDOW_EVENT_DISMISSED || event->type == OK_WINDOW_EVENT_CLOSE)
        {
            gui_text_input_finish(input);
            return 1;
        }
        gui_text_input_sync(input);
        if (event->window != input->popup.window)
        {
            return 1;
        }
        uint32_t code = 0;
        if (event->type == OK_WINDOW_EVENT_BUTTON && event->values[0] == OK_INPUT_BTN_LEFT && event->values[1]
            && event->values[2] >= OK_THEME_BORDER_WINDOW
            && event->values[2] < input->popup.width - OK_THEME_BORDER_WINDOW
            && event->values[3] >= OK_THEME_BORDER_WINDOW)
        {
            unsigned row = (unsigned)(event->values[3] - OK_THEME_BORDER_WINDOW) / (unsigned)input->popup.step;
            if (row < input->popup.page.rows)
            {
                code = 2 + row; /* evdev 1 through 7 */
            }
        }
        else if (event->type == OK_WINDOW_EVENT_WHEEL && event->values[0])
        {
            code = event->values[0] > 0 ? 104 : 109;
        }
        if (code)
        {
            gui_key key;
            gui_key_translate(code, 0, 1, &key);
            offer(input, &key);
        }
        return 1;
    }
    else if (event->window == input->window)
    {
        if (event->type == OK_WINDOW_EVENT_FOCUS)
        {
            gui_text_input_finish(input);
            input->focused = !!event->values[0];
        }
        else if (event->type == OK_WINDOW_EVENT_CONFIGURE)
        {
            input->width = event->values[0];
            input->height = event->values[1];
        }
        else if (
            (event->type == OK_WINDOW_EVENT_BUTTON && event->values[1]) || event->type == OK_WINDOW_EVENT_WHEEL
            || event->type == OK_WINDOW_EVENT_CLOSE
        )
        {
            gui_text_input_finish(input);
        }
    }
    return 0;
}

void gui_text_input_free(struct gui_text_input* input)
{
    if (input)
    {
        retire(input);
        gui_fontset_close(input->popup.fonts);
        free(input);
    }
}
