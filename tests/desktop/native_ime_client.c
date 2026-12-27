#include "native_ime_dict.h"
#include "textinput.h"

#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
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

uint64_t ti_begin(int fd, uint32_t window)
{
    assert(fd == 10 && window == 5);
    return absent || locked ? 0 : (field = ++generation);
}

void ti_end(int fd, uint32_t window, uint64_t old)
{
    assert(fd == 10 && window == 5);
    if (old == field)
    {
        field = 0;
    }
}

int ti_current(int fd, uint32_t window, uint64_t id, pid_t peer)
{
    return !locked && !absent && window == 5 && id && field == id
           && ((fd == 10 && peer == 80) || (fd == 11 && peer == 90));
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
    s->x = 42;
    s->y = 70;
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

int main(void)
{
    ime_learn learn;
    service.windows = 11;
    assert(!ime_learn_init(&learn) && !ime_engine_init(&service.engine, &dictionary, &learn));
    input = gui_text_input_new(state, edit, docs);
    assert(input);
    gui_text_input_attach(input, 10, 5, 640, 480);
    exercise();
    model(&learn);
    gui_text_input_free(input);
    if (engine >= 0)
    {
        close(engine);
    }
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    puts("native IME client passed");
}
