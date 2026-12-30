/* Real widgets and streams. Only the two window connections are modeled. */
#include "native_ime_dict.h"
#include "textinput.h"

#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct ime_service service = {.windows = 2};
static struct ime_stream stream;
static struct gui_text_input* input;
static gui_ui ui;
static gui_widget *entry, *second, *password;
static gui_secret secret;
static int engine = -1, impostor, offline, stalled;
static uint64_t generation = UINT32_MAX, field;
static uint32_t sequence, serial, decision;
static int64_t now = 100;
static int calls, measured, updates, x = 3;

int gui_fontset_line_height(const gui_fontset* fonts)
{
    (void)fonts;
    return 17;
}

int64_t __wrap_ti_now(void)
{
    return now;
}

int __wrap_ti_socket(int listener)
{
    ++calls;
    assert(!listener);
    if (offline)
    {
        return -1;
    }
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    if (engine >= 0)
    {
        close(engine);
    }
    engine = pair[1];
    if (!stalled)
    {
        assert(write(engine, "R", 1) == 1);
    }
    stream = (struct ime_stream){.peer = 70};
    return pair[0];
}

int __wrap_ti_peer(int fd, pid_t* pid)
{
    assert(fd >= 0);
    *pid = impostor ? 82 : 81;
    return 1;
}

static void activation(uint64_t value)
{
    ti_event e = {.size = sizeof(e), .type = OK_WINDOW_EVENT_TEXT_FIELD, .window = value ? 5 : 0, .field = value};
    assert(ime_event(&service, &e));
}

uint64_t ti_begin(int fd, uint32_t window)
{
    assert(fd == 1 && window == 5 && !field && gui_focused(&ui) != password);
    field = ++generation;
    activation(field);
    return field;
}

int ti_current(int fd, uint32_t window, uint64_t id, pid_t peer)
{
    return id && id == field && window == 5 && ((fd == 1 && peer == 81) || (fd == 2 && peer == 70));
}

void ti_end(int fd, uint32_t window, uint64_t id)
{
    assert(fd == 1 && window == 5 && id);
    if (field == id)
    {
        field = 0;
        activation(0);
    }
}

int ti_update(int fd, uint32_t window, uint64_t id, struct ok_window_rectangle caret)
{
    assert(ti_current(fd, window, id, 81));
    assert(caret.x == (uint32_t)x && caret.y == 0 && caret.height == OK_WINDOW_MAX_EDGE);
    ++updates;
    return 1;
}

int ti_return(int fd, uint64_t id, uint32_t number, uint32_t action)
{
    assert(id == field && id > UINT32_MAX && number == serial);
    if (fd == 1)
    {
        assert(decision && action == OK_WINDOW_KEY_DISPATCHED);
        decision = 0;
    }
    else
    {
        assert(fd == 2 && !decision && (action == OK_WINDOW_KEY_FORWARD || action == OK_WINDOW_KEY_CONSUME));
        decision = action;
    }
    return 1;
}

static int state(void* user, gui_text_state* out)
{
    gui_widget* w = gui_focused(user);
    if (!w)
    {
        *out = (gui_text_state){.terminal = 1, .field = 99, .x = x, .height = 100000};
        return 1;
    }
    assert(w->kind == GUI_ENTRY && field);
    ++measured;
    *out = (gui_text_state){
        .field = ui.text_field,
        .text = w->text,
        .length = w->length,
        .caret = w->caret,
        .mark = w->marked ? w->mark : w->caret,
        .x = x,
        .y = -1,
        .width = 1,
        .height = 100000
    };
    return 1;
}

static void edit(void* user, const gui_text_edit* change)
{
    assert(gui_focused(user)->kind == GUI_ENTRY && gui_ui_text_edit(user, change));
}

static void focus(int value)
{
    ti_event e = {.type = OK_WINDOW_EVENT_FOCUS, .window = 5, .values = {value}};
    assert(!gui_text_input_event(input, &e));
    gui_text_input_dispatched(input);
}

static void start(void)
{
    now += 1100;
    gui_text_input_sync(input);
    assert(field && ime_receive(&service, &stream, engine) && service.ready);
}

static ti_event offer(int code, int mods)
{
    serial = ++sequence;
    ti_event e = {
        .size = sizeof(e),
        .type = OK_WINDOW_EVENT_KEY,
        .window = 5,
        .field = field,
        .serial = serial,
        .values = {code, 1},
        .modifiers = mods
    };
    assert(ime_event(&service, &e));
    assert(ime_offer(&service, &stream, engine));
    assert(!decision && service.waiting);
    return e;
}

static void stage(void)
{
    gui_text_input_sync(input);
    assert(!decision && ime_receive(&service, &stream, engine) && decision);
}

static void dispatch(ti_event e)
{
    int consumed = decision == OK_WINDOW_KEY_CONSUME;
    e.values[2] = (int)decision;
    if (consumed)
    {
        e.type = OK_WINDOW_EVENT_KEY_CONSUMED;
        e.values[0] = e.values[1] = 0;
    }
    assert(gui_text_input_event(input, &e) == consumed);
    if (!consumed)
    {
        gui_key key;
        gui_key_translate(e.values[0], 0, 1, &key);
        gui_ui_key(&ui, &key);
        assert(!field || !e.values[2] || decision);
    }
    gui_text_input_dispatched(input);
    if (field && e.values[2])
    {
        assert(!decision && ime_receive(&service, &stream, engine) && service.ready);
    }
    else
    {
        decision = 0;
    }
}

static void press(int code, int mods)
{
    ti_event e = offer(code, mods);
    ti_event up = e;
    up.values[1] = 0;
    assert(ime_event(&service, &up) && !decision);
    stage();
    int forward = decision == OK_WINDOW_KEY_FORWARD;
    dispatch(e);
    if (forward)
    {
        ++up.serial;
        assert(gui_text_input_event(input, &up));
        --up.serial;
        assert(!gui_text_input_event(input, &up));
        assert(gui_text_input_event(input, &up));
    }
}

static void reset(void)
{
    field = 0;
    activation(0);
    ti_event e = {.type = OK_WINDOW_EVENT_TEXT_FIELD};
    assert(gui_text_input_event(input, &e) && !ui.preedit.length);
}

static void direct(int code)
{
    ti_event e = {.type = OK_WINDOW_EVENT_KEY, .window = 5, .serial = ++sequence, .values = {code, 1}};
    dispatch(e);
}

static void ordering(void)
{
    focus(1);
    ui.drag = 0;
    gui_text_input_sync(input);
    assert(!field && !calls);
    ui.drag = -1;
    offline = 1;
    focus(1);
    gui_text_input_sync(input);
    gui_text_input_sync(input);
    assert(calls == 1 && !measured && !field);
    assert(gui_text_input_timeout(input) == 1000);
    now += 999;
    assert(gui_text_input_timeout(input) == 1);
    now++;
    assert(!gui_text_input_timeout(input));
    offline = 0;
    stalled = 1;
    now += 1100;
    gui_text_input_sync(input);
    assert(!field && !measured && gui_text_input_fd(input) >= 0);
    assert(gui_text_input_timeout(input) == -1);
    direct(30);
    assert(!strcmp(entry->text, "a") && !field);
    assert(!gui_set_text(entry, ""));
    focus(0);
    focus(1);
    stalled = 0;
    impostor = 1;
    now += 1100;
    gui_text_input_sync(input);
    char byte;
    assert(!field && !measured && !read(engine, &byte, 1));
    impostor = 0;
    start();
    assert(updates == 1);
    ++x;
    gui_text_input_sync(input);
    assert(updates == 2);
    press(57, OK_WINDOW_MODIFIER_CONTROL);
    press(49, 0);
    press(23, 0);
    assert(!strcmp(ui.preedit.text, "ni") && !entry->length);
    ti_event e = offer(57, 0);
    stage();
    assert(!entry->length && !strcmp(ui.preedit.text, "ni"));
    close(engine);
    engine = -1;
    gui_text_input_sync(input);
    assert(gui_text_input_fd(input) < 0 && !entry->length);
    field = 0;
    dispatch(e);
    assert(!strcmp(entry->text, "你"));
    reset();
    start();
    press(49, 0);
    e = offer(23, 0);
    gui_text_input_sync(input);
    field = 0;
    dispatch(e);
    assert(!strcmp(entry->text, "你i") && !ui.preedit.length);
    reset();
    direct(15);
    assert(gui_focused(&ui) == password);
    int before = calls;
    direct(49);
    direct(23);
    gui_text_input_sync(input);
    assert(before == calls && secret.length == 2 && !memcmp(secret.bytes, "ni", 2));
    assert(gui_text_input_event(input, &e));
    direct(15);
    assert(gui_focused(&ui) == second);
    start();
    press(49, 0);
    e = offer(23, 0);
    stage();
    gui_focus(&ui, entry);
    gui_text_input_dispatched(input);
    assert(!field && !ui.preedit.length);
    decision = 0;
    assert(gui_text_input_event(input, &e) && !second->length);
    start();
    press(49, 0);
    press(68, 0);
    assert(!strcmp(entry->text, "你in") && !ui.preedit.length);
    press(49, 0);
    ti_event lost = {.type = OK_WINDOW_EVENT_SYNC_LOST, .window = 5};
    gui_text_input_event(input, &lost);
    assert(!field && !ui.preedit.length && !strcmp(entry->text, "你in"));
    start();
    press(49, 0);
    focus(0);
    assert(!field && !ui.preedit.length);
    focus(1);
    start();
    e = offer(30, 0);
    gui_text_input_sync(input);
    /* The stream fails before the engine sees STAGED. */
    ime_drop(&service, &stream);
    assert(decision == OK_WINDOW_KEY_FORWARD);
    close(engine);
    engine = -1;
    gui_text_input_sync(input);
    dispatch(e);
    assert(!field && !strcmp(entry->text, "你ina") && !ui.preedit.length);
    start();
    press(49, 0);
    e = offer(23, 0);
    stage();
    assert(!gui_set_text(entry, "other"));
    gui_text_input_dispatched(input);
    assert(!field && !ui.preedit.length && gui_text_input_event(input, &e));
    decision = 0;
    assert(!strcmp(entry->text, "other"));
}

static uint32_t random_state;

static uint32_t draw(unsigned n)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % n;
}

static void random_model(void)
{
    gui_widget* widgets[] = {entry, second};
    for (unsigned seed = 1; seed <= 16; ++seed)
    {
        random_state = seed;
        char docs[2][4097] = {{0}};
        int index = 0;
        for (int i = 0; i < 2; i++)
        {
            assert(!gui_set_text(widgets[i], ""));
        }
        gui_focus(&ui, entry);
        int composing = 0;
        for (unsigned step = 0; step < 2000; ++step)
        {
            if (!field)
            {
                start();
            }
            unsigned op = draw(10);
            if (op == 0)
            {
                focus(0);
                index = 1 - index;
                gui_focus(&ui, widgets[index]);
                focus(1);
                composing = 0;
            }
            else if (op == 1 || op == 2)
            {
                ti_event e = offer(30, 0);
                if (op == 1)
                {
                    gui_text_input_sync(input);
                }
                field = 0;
                dispatch(e);
                reset();
                strcat(docs[index], "a");
                composing = 0;
            }
            else if (op == 3)
            {
                reset();
                composing = 0;
            }
            else if (!composing)
            {
                press(49, 0);
                composing = 1;
            }
            else if (op == 4)
            {
                press(1, 0);
                composing = 0;
            }
            else if (composing == 1)
            {
                press(23, 0);
                composing = 2;
            }
            else
            {
                press(57, 0);
                strcat(docs[index], "你");
                composing = 0;
            }
            assert(!strcmp(widgets[0]->text, docs[0]) && !strcmp(widgets[1]->text, docs[1]));
            assert(!strcmp(ui.preedit.text, composing == 2 ? "ni" : composing ? "n" : ""));
        }
        reset();
    }
    puts("native IME random model passed (16 seeds, 32000 steps)");
}

static int pty_started, pty_cancelled;

static uint64_t begin_pty(void* context, int fd, uint32_t window)
{
    assert(context == &ui && !gui_focused(&ui));
    ++pty_started;
    return ti_begin(fd, window);
}

static int reserve_pty(void* context, const gui_text_edit* change)
{
    (void)context, (void)change;
    abort();
}

static void cancel_pty(void* context)
{
    assert(context == &ui);
    ++pty_cancelled;
}

static void switch_fields(void)
{
    static const gui_text_recipient pty = {begin_pty, reserve_pty, cancel_pty};
    gui_text_input_recipient(input, &pty);
    gui_focus(&ui, NULL);
    focus(1);
    start();
    assert(pty_started == 1);
    gui_focus(&ui, entry);
    gui_text_input_dispatched(input);
    assert(!field && pty_cancelled == 1);
    gui_set_text(entry, "");
    start();
    press(49, 0);
    press(23, 0);
    press(57, 0);
    assert(!strcmp(entry->text, "你"));
    gui_focus(&ui, NULL);
    gui_text_input_dispatched(input);
    assert(!field && pty_cancelled == 1);
    start();
    assert(pty_started == 2);
    reset();
}

int main(void)
{
    ime_learn learn;
    assert(!ime_learn_init(&learn) && !ime_engine_init(&service.engine, &dictionary, &learn));
    gui_ui_init(&ui, NULL);
    entry = gui_entry(&ui, 0, 0, 20, 20, "", NULL, NULL);
    password = gui_secret_field(&ui, 0, 20, 20, 20, &secret, NULL, NULL);
    second = gui_entry(&ui, 0, 40, 20, 20, "", NULL, NULL);
    gui_focus(&ui, entry);
    input = gui_text_input_new(state, edit, &ui);
    assert(input);
    gui_text_input_attach(input, 1, 5, &ui);
    ordering();
    assert(!gui_set_text(entry, ""));
    start();
    ti_event earlier = offer(30, 0);
    /* The engine observes retirement before the program drains its keys. */
    field = 0;
    activation(0);
    gui_text_input_sync(input);
    dispatch(earlier);
    reset();
    /* A field that the kernel ended is asked for again at once. */
    assert(gui_text_input_timeout(input) == 50);
    start();
    field = 0;
    activation(0);
    gui_text_input_sync(input);
    assert(gui_text_input_fd(input) < 0);
    reset();
    assert(gui_text_input_timeout(input) == 50);
    focus(0);
    assert(!strcmp(entry->text, "a") && !ui.preedit.length);
    focus(1);
    assert(gui_text_input_event(input, &earlier));
    assert(!strcmp(entry->text, "a"));
    start();
    assert(service.engine.chinese);
    ti_event toggle = offer(57, OK_WINDOW_MODIFIER_CONTROL);
    assert(service.engine.chinese && toggle.serial);
    stage();
    reset();
    decision = 0;
    assert(service.engine.chinese);
    start();
    press(49, 0);
    press(23, 0);
    unsigned learned = learn.clock;
    offer(57, 0);
    stage();
    assert(learn.clock == learned);
    reset();
    decision = 0;
    assert(learn.clock == learned);
    assert(!gui_set_text(entry, "3x"));
    entry->caret = 2;
    start();
    press(105, 0);
    assert(entry->caret == 1 && gui_text_input_can_repeat(input));
    ti_event period = offer(52, 0);
    gui_key left;
    gui_key_translate(105, 0, 2, &left);
    gui_ui_key(&ui, &left);
    gui_text_input_repeated(input);
    assert(!entry->caret && ime_receive(&service, &stream, engine) && ime_offer(&service, &stream, engine));
    gui_text_input_sync(input);
    stage();
    assert(!gui_text_input_can_repeat(input));
    dispatch(period);
    assert(!strcmp(entry->text, "。3x"));
    reset();
    char full[GUI_ENTRY_LIMIT + 1];
    memset(full, 'x', GUI_ENTRY_LIMIT);
    full[GUI_ENTRY_LIMIT] = 0;
    assert(!gui_set_text(entry, full));
    entry->caret = entry->marked = 1;
    entry->mark = 0;
    start();
    press(49, 0);
    press(23, 0);
    press(2, 0);
    press(57, 0);
    assert(entry->marked && !strcmp(entry->text, full) && !strcmp(ui.preedit.text, "ni") && learn.clock == learned);
    reset();
    random_model();
    switch_fields();
    gui_text_input_free(input);
    close(engine);
    gui_ui_free(&ui);
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    puts("native IME client passed");
}
