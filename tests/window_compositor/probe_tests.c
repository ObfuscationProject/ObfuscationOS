/* Run the manager through B's fork, with a real pipe and a scripted A. */
#define _GNU_SOURCE
#include <ok/uapi/window.h>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>

static int presented, received;

static pid_t start_program(void)
{
    static int launches;
    static pid_t child;
    if (++launches == 1)
    {
        return 1; /* Skip G. */
    }
    if (launches == 2)
    {
        child = fork();
        assert(child >= 0);
        return child;
    }
    int status;
    assert(received && waitpid(child, &status, 0) == child && status == 0);
    exit(0);
}

static int request(int fd, unsigned long number, ...)
{
    (void)fd;
    if (number == OK_WINDOW_IOC_CREATE_BUFFER)
    {
        va_list arguments;
        va_start(arguments, number);
        struct ok_window_buffer* buffer = va_arg(arguments, struct ok_window_buffer*);
        buffer->pitch = buffer->width * 4;
        buffer->length = buffer->pitch * buffer->height;
        va_end(arguments);
    }
    if (number == OK_WINDOW_IOC_PRESENT)
    {
        presented = 1;
    }
    return 0;
}

static ssize_t signal_ready(int fd, const void* data, size_t size)
{
    assert(presented);
    return write(fd, data, size);
}

static ssize_t wait_ready(int fd, void* data, size_t size)
{
    ssize_t n = read(fd, data, size);
    received = n == 1 && *(char*)data == 'A';
    return n;
}

static int unexpected_signal(void)
{
    abort();
}

#define fork start_program
#define ioctl request
#define read wait_ready
#define write signal_ready
#define kill(...) unexpected_signal()
#define setuid(uid) 0
#define open(...) 10
#define mmap(address, length, ...) malloc(length)
#define poll(fds, ...) ((void)(fds), exit(0), 0)
#include "probe.c"
