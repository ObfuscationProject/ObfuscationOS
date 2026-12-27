#include "native_ime_dict.h"
#include "textinput.h"

#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum fault
{
    GOOD,
    DROP_KEY,
    DROP_REPLY,
    STALE,
    LOCK,
    STALL
};
static struct ime_service service;
static struct ime_stream stream;
static struct gui_text_input* input;
static int engine = -1, locked, absent, impostor;
static uint64_t generation, field;
static unsigned connects, requests;
static int64_t now = 100;
static enum fault fault;

static int program, refuse, presentations;
static uint32_t next_window = 50;
static struct ok_window_create popup;
static int caret_x = 42, caret_y = 70;

int __wrap_ioctl(int fd, unsigned long operation, ...)
{
    assert(fd == program);
    va_list args;
    va_start(args, operation);
    int result = 0;
    switch (operation)
    {
        case OK_WINDOW_IOC_CREATE_WINDOW:
        {
            struct ok_window_create* create = va_arg(args, struct ok_window_create*);
            assert(!popup.window && create->kind == OK_WINDOW_KIND_POPUP && create->parent == 5);
            create->window = ++next_window;
            popup = *create;
            break;
        }
        case OK_WINDOW_IOC_CREATE_BUFFER:
        {
            struct ok_window_buffer* b = va_arg(args, struct ok_window_buffer*);
            assert(b->window == popup.window && b->format == OK_WINDOW_FORMAT_XRGB8888);
            assert(b->width == popup.width && b->height == popup.height);
            b->pitch = b->width * 4 + 16;
            b->buffer = 42;
            b->length = b->pitch * b->height;
            b->offset = 4096;
            assert(b->length + b->offset <= 1024 * 1024);
            result = refuse ? -1 : 0;
            break;
        }
        case OK_WINDOW_IOC_PRESENT:
        {
            struct ok_window_present* p = va_arg(args, struct ok_window_present*);
            assert(p->window == popup.window && p->buffer == 42 && !p->damage_count);
            uint32_t pixel;
            assert(pread(program, &pixel, sizeof(pixel), 4096) == sizeof(pixel) && pixel == OK_THEME_INK);
            ++presentations;
            break;
        }
        case OK_WINDOW_IOC_DESTROY_WINDOW:
            assert(popup.window && va_arg(args, unsigned long) == popup.window);
            popup.window = 0;
            break;
        default:
            assert(0);
    }
    va_end(args);
    return result;
}

/* Fixed metrics. Use the toolkit's real canvas over the mapped picture. */
gui_fontset* gui_open_ui_fonts(const char* path, int size)
{
    assert(!path && size > 0);
    return (gui_fontset*)&popup;
}

void gui_fontset_close(gui_fontset* fonts)
{
    assert(fonts == (gui_fontset*)&popup);
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    (void)fonts;
    return 20;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    (void)fonts;
    return 16;
}

int gui_text_width(gui_fontset* fonts, const char* text, size_t n)
{
    (void)fonts;
    assert(text && n);
    return (int)n * 8;
}

int gui_draw_text(gui_canvas* canvas, gui_fontset* fonts, int x, int y, const char* text, size_t n, uint32_t rgb)
{
    gui_fill(canvas, x, y, 1, 1, rgb);
    return gui_text_width(fonts, text, n);
}

uint64_t ti_begin(int fd, uint32_t window)
{
    assert(fd == program && window == 5);
    return absent || locked ? 0 : (field = ++generation);
}

void ti_end(int fd, uint32_t window, uint64_t old)
{
    assert(fd == program && window == 5);
    if (old == field)
    {
        field = 0;
    }
}

int ti_current(int fd, uint32_t window, uint64_t id, pid_t peer)
{
    return !locked && !absent && window == 5 && id && field == id
           && ((fd == program && peer == 80) || (fd == -2 && peer == 90));
}

int64_t __wrap_ti_now(void)
{
    return now;
}

int __wrap_ti_socket(int listening)
{
    assert(!listening);
    ++connects;
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    if (engine >= 0)
    {
        close(engine);
    }
    engine = pair[1];
    stream = (struct ime_stream){.peer = 90};
    return pair[0];
}

int __wrap_ti_peer(int socket, pid_t* pid)
{
    assert(socket >= 0);
    *pid = impostor ? 81 : 80;
    return 1;
}

int __real_ti_exchange(int, const struct ti_request*, struct ti_reply*);

int __wrap_ti_exchange(int fd, const struct ti_request* r, struct ti_reply* reply)
{
    ++requests;
    if (fault == STALL)
    {
        return __real_ti_exchange(fd, r, reply);
    }
    if (fault == DROP_KEY)
    {
        return 0;
    }
    assert(write(fd, r, sizeof(*r)) == sizeof(*r) && ime_receive(&service, &stream, engine));
    assert(read(fd, reply, sizeof(*reply)) == sizeof(*reply));
    if (fault == DROP_REPLY)
    {
        return 0;
    }
    if (fault == STALE)
    {
        --reply->tag.field;
    }
    if (fault == LOCK)
    {
        locked = 1;
        field = 0;
    }
    return ti_reply_valid(reply, &r->tag);
}

struct document
{
    char text[16384], preedit[256];
};
static struct document docs[3];
static unsigned selected;
static int secret;

static int state(void* user, gui_text_state* s)
{
    assert(user == docs);
    if (secret)
    {
        return 0;
    }
    s->field = selected;
    s->text = docs[selected].text;
    s->mark = s->caret = s->length = strlen(s->text);
    s->x = caret_x;
    s->y = caret_y;
    s->height = 19;
    return 1;
}

static void edit(void* user, const gui_text_edit* e)
{
    assert(user == docs && !secret && !e->before && !e->after);
    struct document* doc = &docs[selected];
    assert(strlen(doc->text) + e->commit_length < sizeof(doc->text) && e->preedit_length < sizeof(doc->preedit));
    strcat(doc->text, e->commit);
    strcpy(doc->preedit, e->preedit);
}

static void focus(int yes)
{
    if (!yes)
    {
        field = 0;
    }
    struct ok_window_event event = {.window = 5, .type = OK_WINDOW_EVENT_FOCUS, .values = {yes}};
    assert(!gui_text_input_event(input, &event));
}

static int press(uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    int taken = gui_text_input_key(input, &key);
    if (!taken && key.sym == GUI_KEY_CHAR && !mods && !secret)
    {
        struct document* doc = &docs[selected];
        assert(!doc->preedit[0] && strlen(doc->text) + 1 < sizeof(doc->text));
        strcat(doc->text, key.utf8);
    }
    key.pressed = 0;
    assert(gui_text_input_key(input, &key) == taken);
    return taken;
}

static void switch_to(unsigned target)
{
    struct ok_window_event event = {.window = 5, .type = OK_WINDOW_EVENT_BUTTON, .values = {0x110, 1}};
    assert(!gui_text_input_event(input, &event));
    assert(!docs[selected].preedit[0]);
    selected = target;
    gui_text_input_sync(input);
}

static void toggle(void)
{
    int before = service.engine.chinese;
    assert(press(57, GUI_MOD_CTRL) && service.engine.chinese != before);
}

static void exercise(void)
{
    assert(!press(30, 0) && !connects);
    focus(1);
    secret = 1;
    assert(!press(49, 0) && !press(57, GUI_MOD_CTRL) && !connects);
    secret = 0;
    locked = 1;
    assert(!press(48, 0) && !connects);
    locked = 0;
    impostor = 1;
    assert(!press(46, 0) && !requests && gui_text_input_fd(input) < 0);
    impostor = 0;
    toggle();
    gui_key repeat;
    gui_key_translate(57, GUI_MOD_CTRL, 2, &repeat);
    assert(gui_text_input_key(input, &repeat) && service.engine.chinese);
    assert(press(49, 0) && press(23, 0) && !strcmp(docs[0].preedit, "ni"));
    assert(press(57, 0) && !strcmp(docs[0].text, "abc你") && !docs[0].preedit[0]);
    press(49, 0);
    press(23, 0);
    press(14, 0);
    switch_to(1);
    assert(!strcmp(docs[0].text, "abc你n") && !docs[1].text[0]);
    press(49, 0);
    focus(0);
    assert(!strcmp(docs[1].text, "n") && !docs[1].preedit[0]);
    focus(1);
    press(49, 0);
    close(engine);
    engine = -1;
    gui_text_input_sync(input);
    assert(gui_text_input_fd(input) < 0 && !strcmp(docs[1].text, "nn"));
    press(49, 0);
    toggle();
    assert(!strcmp(docs[1].text, "nnn"));
    toggle();
    press(49, 0);
    struct ok_window_event lost = {.window = 5, .type = OK_WINDOW_EVENT_SYNC_LOST};
    gui_text_input_event(input, &lost);
    assert(!strcmp(docs[1].text, "nnnn"));
    switch_to(2);
    for (enum fault f = DROP_KEY; f <= STALL; f++)
    {
        struct document* doc = &docs[2];
        doc->text[0] = 0;
        assert(press(49, 0) && press(23, 0));
        fault = f;
        assert(!press(57, 0));
        assert(!strcmp(doc->text, "ni ") && !doc->preedit[0] && gui_text_input_fd(input) < 0);
        unsigned before = requests;
        fault = GOOD;
        locked = 0;
        assert(!press(30, 0) && requests == before);
        now += 1100;
    }
    for (int i = 0; i < 60; ++i)
    {
        assert(press(47, 0));
    }
    gui_text_input_finish(input);
    assert(strlen(docs[2].text) == 64);
    docs[2].text[0] = 0;
    assert(press(49, 0) && press(23, 0) && !press(10, 0));
    assert(!strcmp(docs[2].text, "ni9"));
    press(49, 0);
    /* A field reset has already removed its preedit. Never replay it elsewhere. */
    docs[2].preedit[0] = 0;
    selected = 1;
    gui_text_input_sync(input);
    assert(!strcmp(docs[1].text, "nnnn") && gui_text_input_fd(input) < 0);
}

static void candidates(void)
{
    switch_to(0);
    docs[0].text[0] = 0;
    refuse = 1;
    press(49, 0);
    assert(!popup.window && !strcmp(docs[0].preedit, "n"));
    refuse = 0;
    press(23, 0);
    assert(presentations && popup.window && popup.x == 42 && popup.y == 89);
    unsigned old = popup.window;
    gui_text_input_sync(input);
    assert(popup.window == old);
    caret_x = 635;
    caret_y = 470;
    gui_text_input_sync(input);
    assert(popup.window != old && popup.x + (int)popup.width == 640 && popup.y + (int)popup.height == 470);
    struct ok_window_event click = {.window = old, .type = OK_WINDOW_EVENT_BUTTON, .values = {0x110, 1, 23, 9}};
    assert(!gui_text_input_event(input, &click) && !docs[0].text[0]);
    click.window = popup.window;
    assert(gui_text_input_event(input, &click) && !popup.window && !strcmp(docs[0].text, "你"));
    press(49, 0);
    struct ok_window_event dismiss = {.window = popup.window, .type = OK_WINDOW_EVENT_DISMISSED};
    assert(gui_text_input_event(input, &dismiss) && !popup.window && !strcmp(docs[0].text, "你n"));
}

static uint32_t random_state;

static unsigned draw(unsigned n)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % n;
}

/* The oracle knows only the literal keystrokes and one explicit conversion.
 * A visual syllable separator never belongs to the document. */
static void model(ime_learn* learn)
{
    static char expected[3][sizeof(docs[0].text)];
    const uint32_t codes[] = {49, 23, 35, 30, 24, 47};
    const char letters[] = "nihaov";
    for (unsigned seed = 1; seed <= 16; ++seed)
    {
        random_state = seed;
        memset(expected, 0, sizeof(expected));
        memset(docs, 0, sizeof(docs));
        now += 2000;
        for (int step = 0; step < 2000; ++step)
        {
            char* want = expected[selected];
            unsigned action = draw(20);
            if (action < 11)
            {
                unsigned key = draw(6);
                if (draw(6) == 0)
                {
                    fault = (enum fault)(DROP_KEY + draw(4));
                }
                press(codes[key], 0);
                size_t length = strlen(want);
                want[length] = letters[key];
                want[length + 1] = 0;
                fault = GOOD;
                if (locked)
                {
                    focus(0);
                    locked = 0;
                    focus(1);
                }
            }
            else if (action == 11)
            {
                switch_to(draw(3));
            }
            else if (action == 12)
            {
                focus(0);
                selected = draw(3);
                focus(1);
            }
            else if (action == 13)
            {
                toggle();
            }
            else if (action == 14)
            {
                if (engine >= 0)
                {
                    close(engine);
                    engine = -1;
                }
                field = 0;
                absent = 1;
                gui_text_input_sync(input);
                press(23, 0);
                strcat(want, "i");
                ime_engine_free(&service.engine);
                assert(!ime_engine_init(&service.engine, &dictionary, learn));
                absent = 0;
            }
            else if (action == 15)
            {
                switch_to(selected);
                secret = 1;
                unsigned before = connects;
                assert(!press(49, 0) && connects == before);
                secret = 0;
            }
            else if (action == 16)
            {
                gui_text_input_finish(input);
                if (!service.engine.chinese)
                {
                    toggle();
                }
                now += 1100;
                assert(press(49, 0) && press(23, 0));
                fault = draw(3) == 0 ? DROP_REPLY : GOOD;
                int converted = fault == GOOD;
                assert(press(57, 0) == converted);
                strcat(want, converted ? "你" : "ni ");
                fault = GOOD;
            }
            else if (action == 17)
            {
                gui_text_input_finish(input);
            }
            else
            {
                now += draw(1400);
                gui_text_input_sync(input);
            }
            assert(!popup.window || (docs[selected].preedit[0] && field && !locked && !secret));
            for (unsigned index = 0; index < 3; ++index)
            {
                struct document* doc = &docs[index];
                assert(index == selected || !doc->preedit[0]);
                size_t at = strlen(doc->text);
                assert(!strncmp(expected[index], doc->text, at));
                for (const char* p = doc->preedit; *p; ++p)
                {
                    if (*p != '\'')
                    {
                        assert(expected[index][at++] == *p);
                    }
                }
                assert(!expected[index][at]);
            }
        }
        gui_text_input_finish(input);
        assert(!strcmp(expected[selected], docs[selected].text));
    }
    puts("native IME random model passed (16 seeds, 32000 steps)");
}

/* Only the popup draws in this test. */
void gui_icon_draw(gui_canvas* c, int icon, int x, int y, int size, uint32_t ink, uint32_t mark)
{
    (void)c, (void)icon, (void)x, (void)y, (void)size, (void)ink, (void)mark;
    abort();
}

void gui_disc(gui_canvas* c, int x, int y, int radius, uint32_t rgb)
{
    (void)c, (void)x, (void)y, (void)radius, (void)rgb;
    abort();
}

size_t gui_text_offset_at(gui_fontset* fonts, const char* text, size_t length, int x)
{
    (void)fonts, (void)text, (void)length, (void)x;
    abort();
}

void gui_draw_selected_text(
    gui_canvas* c,
    gui_fontset* fonts,
    int x,
    int baseline,
    int top,
    int height,
    const char* text,
    size_t length,
    size_t from,
    size_t to,
    int focused,
    int newline
)
{
    (void)c, (void)fonts, (void)x, (void)baseline, (void)top, (void)height, (void)text;
    (void)length, (void)from, (void)to, (void)focused, (void)newline;
    abort();
}

int gui_text_caret_x(gui_fontset* fonts, const char* text, size_t length, size_t offset)
{
    (void)fonts, (void)text;
    assert(offset <= length);
    return (int)offset * 8;
}

static int widget_state(void* user, gui_text_state* s)
{
    return gui_ui_text_state(user, s);
}

static void widget_edit(void* user, const gui_text_edit* e)
{
    assert(gui_focused(user)->kind == GUI_ENTRY);
    assert(gui_ui_text_edit(user, e));
}

static void widget_key(gui_ui* ui, uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    int taken = gui_text_input_key(input, &key);
    if (!taken)
    {
        gui_ui_key(ui, &key);
    }
    key.pressed = 0;
    assert(gui_text_input_key(input, &key) == taken);
    gui_text_input_sync(input);
}

static void password(void)
{
    gui_ui ui;
    gui_secret data = {0};
    gui_ui_init(&ui, (gui_fontset*)&popup);
    gui_widget* entry = gui_entry(&ui, 0, 0, 200, 30, "", NULL, NULL);
    gui_widget* hidden = gui_secret_field(&ui, 0, 30, 200, 30, &data, NULL, NULL);
    assert(entry && hidden);
    gui_focus(&ui, entry);
    input = gui_text_input_new(widget_state, widget_edit, &ui);
    gui_text_input_attach(input, program, 5, 640, 480);
    focus(1);
    if (!service.engine.chinese)
    {
        widget_key(&ui, 57, GUI_MOD_CTRL);
    }
    widget_key(&ui, 49, 0);
    assert(ui.preedit.length && popup.window);
    widget_key(&ui, 15, 0);
    assert(gui_focused(&ui) == hidden && !strcmp(entry->text, "n") && !popup.window && !field);
    unsigned before = requests;
    unsigned opened = connects;
    widget_key(&ui, 49, 0);
    widget_key(&ui, 23, 0);
    widget_key(&ui, 57, GUI_MOD_CTRL);
    assert(requests == before && connects == opened && !field && !ui.preedit.length);
    assert(data.length == 2 && !memcmp(data.bytes, "ni", 2));
    widget_key(&ui, 15, GUI_MOD_SHIFT);
    assert(gui_focused(&ui) == entry);
    widget_key(&ui, 49, 0);
    widget_key(&ui, 23, 0);
    widget_key(&ui, 57, 0);
    assert(!strcmp(entry->text, "n你") && data.length == 2);
    gui_secret_clear(&data);
    gui_text_input_free(input);
    gui_ui_free(&ui);
}

int main(void)
{
    ime_learn learn;
    service.windows = -2;
    char path[256];
    snprintf(path, sizeof(path), "%s/picture.XXXXXX", getenv("XDG_RUNTIME_DIR"));
    program = mkstemp(path);
    assert(program >= 0 && !unlink(path) && !ftruncate(program, 1024 * 1024));
    assert(!ime_learn_init(&learn) && !ime_engine_init(&service.engine, &dictionary, &learn));
    input = gui_text_input_new(state, edit, docs);
    assert(input);
    gui_text_input_attach(input, program, 5, 640, 480);
    exercise();
    candidates();
    model(&learn);
    gui_text_input_free(input);
    password();
    assert(!popup.window);
    close(program);
    if (engine >= 0)
    {
        close(engine);
    }
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    puts("native IME client passed");
}
