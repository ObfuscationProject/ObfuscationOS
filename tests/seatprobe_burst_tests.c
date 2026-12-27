#define main seatprobe_main
#include "../apps/seatprobe/main.c"
#undef main

#include <assert.h>
#include <stdarg.h>

int __wrap_open(const char* path, int flags, ...)
{
    (void)flags;
    return !strcmp(path, "/dev/input/event0") ? 100 : -1;
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    assert(fd == 100 && request == OK_INPUT_IOC_GET_INFO);
    va_list args;
    va_start(args, request);
    struct ok_input_device_info* info = va_arg(args, struct ok_input_device_info*);
    va_end(args);
    info->capabilities = 1u << OK_INPUT_TYPE_KEY;
    strcpy(info->name, "keyboard");
    return 0;
}

int __wrap_poll(struct pollfd* watch, nfds_t n, int timeout)
{
    (void)timeout;
    assert(n == 1 && watch->fd == 100);
    watch->revents = POLLIN;
    return 1;
}

ssize_t __wrap_read(int fd, void* data, size_t bytes)
{
    assert(fd == 100);
    struct ok_input_event* events = data;
    for (size_t i = 0; i < bytes / sizeof(*events); ++i)
    {
        events[i] = (struct ok_input_event){.type = OK_INPUT_TYPE_KEY, .code = 30, .value = 1 - (int)(i % 2)};
    }
    return (ssize_t)bytes;
}

int main(void)
{
    assert(!input_burst(1638, 0, 5000, 512));
    assert(input_burst(1639, 0, 5000, 512));
}
