#define _GNU_SOURCE
#include "textinput_protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int calls[2], allow_designation, success;
static uint32_t child;
static struct ok_window_text_field expected;
static unsigned ended;

int __real_open(const char* path, int flags, ...);

int __wrap_open(const char* path, int flags, ...)
{
    if (strstr(path, "/ime.lock"))
    {
        return __real_open(path, flags, 0600);
    }
    assert(!strcmp(path, "/dev/windows") && flags == (O_RDWR | O_CLOEXEC | O_NONBLOCK));
    assert(write(calls[1], "O", 1) == 1);
    return dup(calls[1]);
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list args;
    va_start(args, op);
    if (op == OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD)
    {
        struct ok_window_designate* r = va_arg(args, struct ok_window_designate*);
        va_end(args);
        assert(
            fd == calls[0] && r->size == 16 && r->desktop == 42
            && r->flags == (child ? OK_WINDOW_DESIGNATE_NEXT_OPEN : 0) && r->pid == child
        );
        return allow_designation ? 0 : -1;
    }
    if (op == OK_WINDOW_IOC_SET_TEXT_FIELD)
    {
        struct ok_window_text_field* r = va_arg(args, struct ok_window_text_field*);
        va_end(args);
        assert(fd == 70 && !memcmp(r, &expected, sizeof(expected)));
        if (r->action == OK_WINDOW_FIELD_BEGIN)
        {
            r->field = UINT64_MAX;
        }
        if (r->action == OK_WINDOW_FIELD_END)
        {
            ++ended;
        }
        return success ? 0 : -1;
    }
    if (op == OK_WINDOW_IOC_RETURN_KEY)
    {
        struct ok_window_return_key* r = va_arg(args, struct ok_window_return_key*);
        va_end(args);
        assert(
            fd == 70 && r->size == 24 && r->serial == 20 && r->field == UINT64_MAX && !r->reserved
            && r->action == OK_WINDOW_KEY_DISPATCHED
        );
        return success ? 0 : -1;
    }
    struct ok_window_connect* role = va_arg(args, struct ok_window_connect*);
    va_end(args);
    assert(op == OK_WINDOW_IOC_CONNECT && role->size == sizeof(*role) && role->role == OK_WINDOW_ROLE_INPUT_METHOD);
    assert(role->version == OK_WINDOW_UAPI_VERSION && role->desktop == 42);
    assert(write(fd, "C", 1) == 1);
    return 0;
}

static void admission(int allow)
{
    int pair[2];
    assert(!pipe(calls) && !socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid)
    {
        char fd[32];
        snprintf(fd, sizeof(fd), "%d", pair[1]);
        setenv("OK_IME_START_FD", fd, 1);
        close(pair[0]);
        int opened = ti_engine_open();
        assert(allow == 1 ? opened >= 0 : opened == -1 && errno == EPERM);
        if (allow == 1)
        {
            assert(fcntl(pair[1], F_GETFD) == FD_CLOEXEC);
            assert(ti_engine_ready() && !ti_engine_ready());
        }
        assert(fcntl(pair[1], F_GETFD) == -1 && errno == EBADF);
        _exit(0);
    }
    close(calls[1]);
    close(pair[1]);
    char c;
    assert(read(pair[0], &c, 1) == 1 && c == 'R');
    struct pollfd pending = {.fd = calls[0], .events = POLLIN};
    assert(!poll(&pending, 1, 0));
    struct ok_window_designate designation =
        {.size = sizeof(designation), .desktop = 42, .pid = (uint32_t)pid, .flags = OK_WINDOW_DESIGNATE_NEXT_OPEN};
    child = (uint32_t)pid;
    allow_designation = allow;
    if (!ioctl(calls[0], OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD, &designation))
    {
        if (allow == 1)
        {
            char path[512];
            snprintf(path, sizeof(path), "%s/ime.lock", getenv("XDG_RUNTIME_DIR"));
            int contender = open(path, O_CREAT | O_RDWR, 0600);
            assert(contender >= 0 && flock(contender, LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK);
            close(contender);
            assert(write(pair[0], "G", 1) == 1);
            assert(read(calls[0], &c, 1) == 1 && c == 'O');
            assert(read(pair[0], &c, 1) == 1 && c == 'S');
        }
        else if (allow == 2)
        {
            assert(write(pair[0], "X", 1) == 1);
        }
        else
        {
            assert(read(pair[0], &c, 1) == 0);
        }
    }
    close(pair[0]);
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(read(calls[0], &c, 1) == (allow == 1) && (allow != 1 || c == 'C'));
    if (allow)
    {
        designation.flags = designation.pid = child = 0;
        assert(!ioctl(calls[0], OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD, &designation));
    }
    close(calls[0]);
}

int main(void)
{
    setenv("OK_DESKTOP", "42", 1);
    unsetenv("OK_IME_START_FD");
    assert(ti_engine_open() == -1 && errno == EINVAL);
    admission(0);
    admission(1);
    admission(2);
    admission(3);
    expected = (struct ok_window_text_field){.size = sizeof(expected), .window = 6, .action = OK_WINDOW_FIELD_BEGIN};
    /* A failed final copy may have written a number. Never use it. */
    assert(!ti_begin(70, 6));
    success = 1;
    uint64_t field = ti_begin(70, 6);
    assert(field == UINT64_MAX);
    expected.field = field;
    expected.action = OK_WINDOW_FIELD_CHECK;
    expected.peer_pid = 9;
    assert(!ti_current(70, 6, field, -1) && ti_current(70, 6, field, 9));
    expected.action = OK_WINDOW_FIELD_UPDATE;
    expected.peer_pid = 0;
    expected.caret = (struct ok_window_rectangle){2, 3, 1, 18};
    assert(ti_update(70, 6, field, expected.caret));
    assert(ti_return(70, field, 20, OK_WINDOW_KEY_DISPATCHED));
    expected.action = OK_WINDOW_FIELD_END;
    expected.caret = (struct ok_window_rectangle){0};
    ti_end(70, 6, field);
    assert(ended == 1);
    puts("native IME admission passed");
}
