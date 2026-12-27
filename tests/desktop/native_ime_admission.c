#define _GNU_SOURCE
#include "textinput_protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if TI_ENABLED
static int calls[2];

int __wrap_open(const char* path, int flags, ...)
{
    assert(!strcmp(path, "/dev/windows") && flags == (O_RDWR | O_CLOEXEC | O_NONBLOCK));
    assert(write(calls[1], "O", 1) == 1);
    return dup(calls[1]);
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list args;
    va_start(args, op);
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
        assert(allow ? opened >= 0 : opened == -1 && errno == EPERM);
        _exit(0);
    }
    close(calls[1]);
    close(pair[1]);
    char c;
    assert(read(pair[0], &c, 1) == 1 && c == 'R');
    assert(read(calls[0], &c, 1) == 1 && c == 'O');
    struct ok_window_input_method designation = {.size = sizeof(designation), .desktop = 42, .pid = (uint32_t)pid};
    assert(designation.pid && !designation.reserved && sizeof(designation) == 16);
    assert(write(pair[0], allow ? "G" : "X", 1) == 1);
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(read(calls[0], &c, 1) == allow && (!allow || c == 'C'));
    close(calls[0]);
    close(pair[0]);
}
#endif
int main(void)
{
    setenv("OK_DESKTOP", "42", 1);
    unsetenv("OK_IME_START_FD");
#if TI_ENABLED
    assert(ti_engine_open() == -1 && errno == EINVAL);
    admission(0);
    admission(1);
#else
    assert(ti_engine_open() == -1 && errno == ENOTSUP);
#endif
    puts("native IME admission passed");
}
