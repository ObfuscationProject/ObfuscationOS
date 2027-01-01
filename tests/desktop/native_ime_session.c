/* The poll loop with modeled accept and field ownership, real streams and files. */
#define main pinyin_main
#include "../../apps/gui/ime/native_main.c"
#undef main
#include "../idle_clock.h"
#include "native_ime_dict.h"

#include <fcntl.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <assert.h>
static int decisions[2];

int ti_return(int fd, uint64_t field, uint32_t serial, uint32_t action)
{
    assert(fd >= 0 && field == 7 && action == OK_WINDOW_KEY_CONSUME);
    return write(decisions[1], &serial, sizeof(serial)) == sizeof(serial);
}

static int stalled[2], liar[2], client[2];

int ti_engine_ready(void)
{
    return 1;
}

int ti_engine_open(void)
{
    return -1;
}

int ti_current(int fd, uint32_t window, uint64_t field, pid_t peer)
{
    return fd >= 0 && window == 5 && field == 7 && peer == 90;
}

int __wrap_accept4(int listener, struct sockaddr* address, socklen_t* size, int flags)
{
    assert(!address && !size && (flags & SOCK_NONBLOCK));
    int fd;
    assert(read(listener, &fd, sizeof(fd)) == sizeof(fd));
    return fd;
}

int __wrap_ti_peer(int fd, pid_t* peer)
{
    *peer = fd == liar[1] ? 91 : 90;
    return 1;
}

static void attach(int listener, int pair[2])
{
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    assert(write(listener, &pair[1], sizeof(int)) == sizeof(int));
}

/* The panel's end of OKPANEL1. */
#ifdef MODEL_SOCKETS
static int panel_peer;

int __wrap_connect(int fd, const struct sockaddr* address, socklen_t size)
{
    const struct sockaddr_un* target = (const struct sockaddr_un*)address;
    assert(size == sizeof(*target) && target->sun_family == AF_UNIX && strstr(target->sun_path, "/panel.sock"));
    assert(dup2(panel_peer, fd) == fd);
    close(panel_peer);
    return 0;
}

ssize_t __wrap_recv(int fd, void* data, size_t size, int flags)
{
    assert(!flags);
    return read(fd, data, size);
}

static int panel_listen(void)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    panel_peer = pair[1];
    return pair[0];
}
#else
static int panel_listen(void)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    snprintf(address.sun_path, sizeof(address.sun_path), "%s/panel.sock", getenv("XDG_RUNTIME_DIR"));
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0 && !bind(fd, (struct sockaddr*)&address, sizeof(address)) && !listen(fd, 1));
    return fd;
}
#endif

static void panel_says(int fd, const char* expected)
{
    char line[64] = "";
    size_t used = 0;
    while (!used || line[used - 1] != '\n')
    {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        assert(poll(&p, 1, 5000) == 1 && read(fd, line + used, 1) == 1 && ++used < sizeof(line) - 1);
    }
    assert(!strcmp(line, expected));
}

#define ENGLISH "OKPANEL1 IM label=e88bb1\n"
#define CHINESE "OKPANEL1 IM label=e4b8ad\n"

static void session(ime_learn* learn)
{
    int listener[2], desktop[2];
    assert(!pipe(listener) && !pipe2(desktop, O_NONBLOCK) && !pipe(decisions));
    attach(listener[1], stalled);
    attach(listener[1], liar);
    attach(listener[1], client);
    struct ti_request r = {.tag = {TI_VERSION, 5, 7, 1, sizeof(r), 0, TI_CONTEXT_READY}};
    ti_event field = {.size = sizeof(field), .type = OK_WINDOW_EVENT_TEXT_FIELD, .window = 5, .field = 7};
    assert(write(desktop[1], &field, sizeof(field)) == sizeof(field));
    assert(write(stalled[0], &r, 1) == 1);
    assert(write(liar[0], &r, sizeof(r)) == sizeof(r));
    int panel = panel_listen();
    pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        close(desktop[1]);
        close(stalled[0]);
        close(liar[0]);
        close(client[0]);
        struct ime_service service = {.windows = desktop[0]};
        assert(!ime_engine_init(&service.engine, &dictionary, learn));
        close(panel);
        struct words words;
        words_open(&words, learn, &dictionary);
        assert(*words.store.path);
        assert(!serve(&service, listener[0], &words));
        assert(words_close(&words, learn));
        ime_engine_free(&service.engine);
        _exit(0);
    }
    close(desktop[0]);
    close(stalled[1]);
    close(liar[1]);
    close(client[1]);
    char ready;
    struct pollfd ready_fd = {.fd = client[0], .events = POLLIN};
    assert(poll(&ready_fd, 1, 15000) == 1 && read(client[0], &ready, 1) == 1 && ready == 'R');
    assert(read(liar[0], &ready, 1) == 1 && ready == 'R');
    struct pollfd refused = {.fd = liar[0], .events = POLLIN};
    assert(poll(&refused, 1, 5000) == 1);
    struct ti_reply reply;
    assert(read(liar[0], &reply, sizeof(reply)) == 0);
#ifdef MODEL_SOCKETS
    close(panel_peer);
    int indicator = dup(panel);
#else
    int indicator = accept(panel, NULL, NULL);
#endif
    assert(indicator >= 0);
    panel_says(indicator, ENGLISH);
    unsigned keys[] = {57, 49, 23, 57};
    for (unsigned i = 0; i < 4; i++)
    {
        field.type = OK_WINDOW_EVENT_KEY;
        field.values[0] = keys[i];
        field.values[1] = 1;
        field.serial = i + 1;
        field.modifiers = i ? 0 : OK_WINDOW_MODIFIER_CONTROL;
        assert(write(desktop[1], &field, sizeof(field)) == sizeof(field));
        assert(write(client[0], &r, sizeof(r)) == sizeof(r));
        struct pollfd p = {.fd = client[0], .events = POLLIN};
        assert(poll(&p, 1, 5000) == 1 && read(client[0], &reply, sizeof(reply)) == sizeof(reply));
        assert(ti_reply_valid(&reply, &r.tag) && reply.tag.serial == field.serial && reply.chinese);
        if (i == 1)
        {
            assert(!strcmp(reply.preedit, "n"));
        }
        if (i == 2)
        {
            assert(reply.rows == 1 && !strcmp(reply.candidates[0], "你"));
        }
        if (i == 3)
        {
            assert(!strcmp(reply.commit, "你"));
        }
        p.fd = decisions[0];
        assert(poll(&p, 1, 0) == 0);
        r.tag.serial = field.serial;
        ++r.tag.sequence;
        r.tag.kind = TI_STAGED;
        assert(write(client[0], &r, sizeof(r)) == sizeof(r));
        uint32_t serial;
        assert(
            poll(&p, 1, 5000) == 1 && read(p.fd, &serial, sizeof(serial)) == sizeof(serial) && serial == field.serial
        );
        r.tag.kind = TI_CONTEXT_READY;
        ++r.tag.sequence;
        if (i == 1) /* the context after the toggle confirmed it */
        {
            panel_says(indicator, CHINESE);
        }
    }
    /* The final context confirms the choice. A subsequent offer is the barrier. */
    assert(write(client[0], &r, sizeof(r)) == sizeof(r));
    field.serial++;
    field.values[0] = 49;
    assert(write(desktop[1], &field, sizeof(field)) == sizeof(field));
    struct pollfd pending = {.fd = client[0], .events = POLLIN};
    assert(poll(&pending, 1, 5000) == 1 && read(client[0], &reply, sizeof(reply)) == sizeof(reply));
    /* A click on the indicator during the composition: the letters stay as typed. */
    assert(!strcmp(reply.preedit, "n"));
    r.tag.serial = field.serial;
    ++r.tag.sequence;
    r.tag.kind = TI_STAGED;
    assert(write(client[0], &r, sizeof(r)) == sizeof(r));
    r.tag.kind = TI_CONTEXT_READY;
    ++r.tag.sequence;
    assert(write(client[0], &r, sizeof(r)) == sizeof(r));
    assert(write(indicator, "OKPANEL1 TOGGLE\n", 16) == 16);
    assert(poll(&pending, 1, 5000) == 1 && read(client[0], &reply, sizeof(reply)) == sizeof(reply));
    assert(ti_reply_valid(&reply, &r.tag) && reply.tag.kind == TI_POINTER && !reply.tag.serial);
    assert(!strcmp(reply.commit, "n") && !*reply.preedit && !reply.chinese);
    r.tag.serial = 0;
    r.tag.kind = TI_POINTER_ACCEPTED;
    ++r.tag.sequence;
    assert(write(client[0], &r, sizeof(r)) == sizeof(r));
    panel_says(indicator, ENGLISH);
    /* Without letters it is the engine's own matter. */
    assert(write(indicator, "OKPANEL1 TOGGLE\n", 16) == 16);
    panel_says(indicator, CHINESE);
    close(indicator);
    close(panel);
    close(decisions[0]);
    close(decisions[1]);
    close(desktop[1]);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(!read(client[0], &reply, sizeof(reply)));
    close(stalled[0]);
    close(liar[0]);
    close(client[0]);
    close(listener[0]);
    close(listener[1]);
}

static int reload(struct words* words, ime_learn* learn)
{
    words_open(words, learn, &dictionary);
    int kept = *words->store.path != 0;
    assert(words_close(words, learn));
    return kept;
}

/* Another engine of the user owns the file: these words stay in memory. */
static void second_engine(ime_learn* learn)
{
    struct words first, second;
    words_open(&first, learn, &dictionary);
    words_open(&second, learn, &dictionary);
    assert(*first.store.path && !*second.store.path && first.store.lock >= 0);
    assert(words_close(&second, learn) && words_close(&first, learn));
}

static void idle(void)
{
    assert(!pipe2(stop_pipe, O_CLOEXEC | O_NONBLOCK));
    stop(SIGTERM);
    struct pollfd stop_fd = {.fd = stop_pipe[0], .events = POLLIN};
    char byte;
    assert(poll(&stop_fd, 1, 0) == 1 && read(stop_fd.fd, &byte, 1) == 1);
    struct ime_stream streams[STREAMS] = {0};
    struct pollfd fds[STREAMS];
    int64_t admitted[STREAMS] = {0};
    ime_indicator panel = {.fd = 4, .path = "panel"};
    for (int i = 0; i < STREAMS; ++i)
    {
        fds[i].fd = -1;
    }
    idle_quiet(wait_time(1000, 0, 0, &panel, fds, streams, admitted));
    assert(wait_time(1000, 0, 1, &panel, fds, streams, admitted) == SAVE_MS);
    assert(wait_time(1000, 1400, 0, &panel, fds, streams, admitted) == 400);
    panel.fd = -1;
    panel.retry = 2500;
    assert(wait_time(1000, 0, 0, &panel, fds, streams, admitted) == 1500);
    fds[1].fd = 8;
    assert(wait_time(1000, 0, 0, &panel, fds, streams, admitted) == 1000);
    assert(!wait_time(2001, 0, 0, &panel, fds, streams, admitted));
}

int main(void)
{
    idle();
    umask(077);
    assert(!setenv("HOME", getenv("XDG_RUNTIME_DIR"), 1));
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/okgui/pinyin-learned", getenv("HOME"));
    ime_learn learn, disk;
    struct words words, other;
    assert(!ime_learn_init(&learn) && !ime_learn_init(&disk));
    second_engine(&learn);
    assert(!learn.count);
    session(&learn);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);

    /* Words chosen while the thread writes are the next save's. */
    words_open(&words, &learn, &dictionary);
    assert(learn.count == 1 && learn.entries[0].codes[0] == 0x4f60);
    unsigned saved = ++learn.entries[0].count;
    learn.changed = 1;
    words_save(&words, &learn);
    assert(words.running && !learn.changed);
    ++learn.entries[0].count;
    learn.changed = 1;
    words_save(&words, &learn);
    struct pollfd done = {.fd = words.completion[0], .events = POLLIN};
    assert(poll(&done, 1, 5000) == 1 && (done.revents & POLLHUP));
    words_collect(&words, &learn, 0);
    assert(!words.running && learn.changed);
    size_t size;
    char* data;
    assert(!gui_read_file(path, IME_LEARNED_FILE, &data, &size) && !ime_learn_parse(&disk, &dictionary, data, size));
    free(data);
    assert(disk.entries[0].count == saved);
    assert(words_close(&words, &learn) && !learn.changed);
    assert(reload(&other, &disk) && disk.entries[0].count == saved + 1);

    /* Clearing while an older snapshot is in flight must survive exit. */
    words_open(&words, &learn, &dictionary);
    learn.changed = 1;
    words_save(&words, &learn);
    assert(words.running);
    ime_learn_clear(&learn);
    assert(words_close(&words, &learn));
    assert(reload(&other, &disk) && !disk.count && !disk.clock);

    /* A file somebody put there meanwhile is not ours to replace. */
    words_open(&words, &learn, &dictionary);
    assert(!gui_durable_write(path, "restored", 8));
    learn.changed = 1;
    words_save(&words, &learn);
    words_collect(&words, &learn, 1);
    assert(!*words.store.path && learn.changed && !stat(path, &st) && st.st_size == 8);
    assert(words_close(&words, &learn));

    /* It is damaged, too, and is put aside. */
    assert(reload(&words, &learn) && !learn.count && access(path, F_OK) < 0 && errno == ENOENT);
    char aside[520];
    snprintf(aside, sizeof(aside), "%s.bad", path);
    assert(!stat(aside, &st) && st.st_size == 8);
    assert(!mkdir(path, 0700));
    assert(!reload(&words, &learn) && !stat(aside, &st) && st.st_size == 8);
    ime_learn_free(&learn);
    ime_learn_free(&disk);
    puts("native IME session passed");
}
