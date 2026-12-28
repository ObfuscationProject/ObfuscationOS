/* The poll loop with modeled accept and field ownership, real streams and files. */
#define main pinyin_main
#include "../../apps/gui/ime/native_main.c"
#undef main
#include "native_ime_dict.h"

#include <fcntl.h>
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

static void session(const char* path, ime_learn* learn)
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
        assert(!serve(&service, listener[0], path));
        collect_writer(&service, 1);
        save_words(path, &service.engine);
        ime_engine_free(&service.engine);
        _exit(0);
    }
    close(desktop[0]);
    close(stalled[1]);
    close(liar[1]);
    close(client[1]);
    char ready;
    struct pollfd ready_fd = {.fd = client[0], .events = POLLIN};
    assert(poll(&ready_fd, 1, 5000) == 1 && read(client[0], &ready, 1) == 1 && ready == 'R');
    assert(read(liar[0], &ready, 1) == 1 && ready == 'R');
    struct pollfd refused = {.fd = liar[0], .events = POLLIN};
    assert(poll(&refused, 1, 5000) == 1);
    struct ti_reply reply;
    assert(read(liar[0], &reply, sizeof(reply)) == 0);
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
    }
    /* The final context confirms the choice. A subsequent offer is the barrier. */
    assert(write(client[0], &r, sizeof(r)) == sizeof(r));
    field.serial++;
    field.values[0] = 49;
    assert(write(desktop[1], &field, sizeof(field)) == sizeof(field));
    struct pollfd pending = {.fd = client[0], .events = POLLIN};
    assert(poll(&pending, 1, 5000) == 1 && read(client[0], &reply, sizeof(reply)) == sizeof(reply));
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

static void reload(char path[512], ime_learn* learn)
{
    int owner;
    assert(load_words(path, learn, &dictionary, &owner) && owner >= 0);
    close(owner);
}

static void orphan_writer(char path[512], ime_learn* learn)
{
    int owner, gate[2];
    assert(load_words(path, learn, &dictionary, &owner) && owner >= 0 && !pipe(gate));
    pid_t writer = fork();
    assert(writer >= 0);
    if (!writer)
    {
        close(gate[1]);
        char c;
        assert(read(gate[0], &c, 1) == 1);
        _exit(0);
    }
    close(gate[0]);
    close(owner);
    assert(!load_words(path, learn, &dictionary, &owner) && !*path && owner < 0);
    assert(write(gate[1], "x", 1) == 1);
    close(gate[1]);
    int status;
    assert(waitpid(writer, &status, 0) == writer && WIFEXITED(status) && !WEXITSTATUS(status));
    reload(path, learn);
}

int main(void)
{
    umask(077);
    assert(!setenv("HOME", getenv("XDG_RUNTIME_DIR"), 1));
    char path[512] = "";
    ime_learn learn;
    assert(!ime_learn_init(&learn));
    orphan_writer(path, &learn);
    assert(*path && !learn.count);
    session(path, &learn);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
    reload(path, &learn);
    assert(learn.count == 1 && learn.entries[0].codes[0] == 0x4f60);
    struct ime_service live = {.engine = {.dict = &dictionary, .learn = &learn}};
    struct pollfd fds[STREAMS + 2];
    for (int i = 0; i < STREAMS + 2; ++i)
    {
        fds[i].fd = -1;
    }
    learn.changed = 1;
    schedule_write(&live, path, fds);
    assert(live.writer > 0 && !learn.changed);
    unsigned saved = learn.entries[0].count++;
    learn.changed = 1;
    collect_writer(&live, 1);
    assert(!live.writer && learn.changed);
    ime_learn disk;
    assert(!ime_learn_init(&disk));
    reload(path, &disk);
    assert(disk.entries[0].count == saved);
    save_words(path, &live.engine);
    reload(path, &disk);
    assert(disk.entries[0].count == saved + 1);
    ime_learn_free(&disk);
    char old[560];
    snprintf(old, sizeof(old), "%s.okgui-tmp", path);
    int other = open(old, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(other >= 0 && write(other, "old", 3) == 3);
    close(other);
    assert(!gui_durable_write(path, "damaged", 7));
    assert(!stat(old, &st) && st.st_size == 3);
    reload(path, &learn);
    assert(*path && !learn.count && access(path, F_OK) < 0 && errno == ENOENT);
    char aside[520];
    snprintf(aside, sizeof(aside), "%s.bad", path);
    assert(!stat(aside, &st) && st.st_size == 7);
    assert(!gui_durable_write(path, "x", 1));
    assert(!truncate(path, IME_LEARNED_FILE + 1));
    reload(path, &learn);
    assert(*path && !stat(aside, &st) && st.st_size == IME_LEARNED_FILE + 1);
    assert(!mkdir(path, 0700));
    reload(path, &learn);
    assert(!*path && !stat(aside, &st) && st.st_size == IME_LEARNED_FILE + 1);
    ime_learn_free(&learn);
    puts("native IME session passed");
}
