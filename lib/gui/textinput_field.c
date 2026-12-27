/* ABI 102 has no text fields. Never substitute a program's own number. */
#include <ok/uapi/window.h>
#include "textinput_protocol.h"
#include "textinput_start.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <limits.h>
#include <stdlib.h>

static int startup_fd = -1;

int ti_engine_ready(void)
{
    int fd = startup_fd;
    startup_fd = -1;
    if (fd < 0)
    {
        return 0;
    }
    int ok = ti_start_byte(fd, 1, 'S', ti_start_time() + TI_START_MS);
    close(fd);
    return ok;
}

int ti_engine_open(void)
{
#if TI_ENABLED
    const char* desktop = getenv("OK_DESKTOP");
    char* end;
    errno = 0;
    unsigned long number = desktop ? strtoul(desktop, &end, 10) : 0;
    if (!number || number > UINT32_MAX || errno || *end || desktop[0] < '0' || desktop[0] > '9')
    {
        errno = EINVAL;
        return -1;
    }
    const char* startup = getenv("OK_IME_START_FD");
    unsigned long channel = startup ? strtoul(startup, &end, 10) : 0;
    if (channel < 3 || channel > INT_MAX || errno || *end || startup[0] < '0' || startup[0] > '9')
    {
        errno = EINVAL;
        return -1;
    }
    /* Keep the publication lock from before designation through process exit. */
    int lock = ti_lock(getenv("XDG_RUNTIME_DIR"), "ime.lock");
    if (lock < 0)
    {
        return -1;
    }
    int fd = open("/dev/windows", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
    {
        close(lock);
        return -1;
    }
    /* The manager can only designate a live, unconnected opener. */
    int64_t deadline = ti_start_time() + TI_START_MS;
    int flags = fcntl((int)channel, F_GETFL);
    int granted = flags >= 0 && !fcntl((int)channel, F_SETFD, FD_CLOEXEC)
                  && !fcntl((int)channel, F_SETFL, flags | O_NONBLOCK) && ti_start_byte((int)channel, 1, 'R', deadline)
                  && ti_start_byte((int)channel, 0, 'G', deadline);
    if (!granted)
    {
        close(lock);
        close((int)channel);
        close(fd);
        errno = EPERM;
        return -1;
    }
    struct ok_window_connect role = {
        .size = sizeof(role),
        .version = TI_WINDOW_VERSION,
        .role = OK_WINDOW_ROLE_INPUT_METHOD,
        .desktop = (uint32_t)number
    };
    int result;
    do
    {
        result = ioctl(fd, OK_WINDOW_IOC_CONNECT, &role);
    } while (result < 0 && errno == EINTR);
    if (result)
    {
        int error = errno;
        close(lock);
        close((int)channel);
        close(fd);
        errno = error;
        return -1;
    }
    startup_fd = (int)channel;
    return fd;
#else
    errno = ENOTSUP;
    return -1;
#endif
}

uint64_t ti_begin(int windows, uint32_t window)
{
#if TI_ENABLED
    struct ok_window_text_field record = {.size = sizeof(record), .window = window, .action = OK_WINDOW_FIELD_BEGIN};
    return ioctl(windows, OK_WINDOW_IOC_SET_TEXT_FIELD, &record) ? 0 : record.field;
#else
    (void)windows, (void)window;
    return 0;
#endif
}

void ti_end(int windows, uint32_t window, uint64_t field)
{
#if TI_ENABLED
    struct ok_window_text_field record =
        {.size = sizeof(record), .window = window, .field = field, .action = OK_WINDOW_FIELD_END};
    ioctl(windows, OK_WINDOW_IOC_SET_TEXT_FIELD, &record);
#else
    (void)windows, (void)window, (void)field;
#endif
}

int ti_current(int windows, uint32_t window, uint64_t field, pid_t peer)
{
#if TI_ENABLED
    struct ok_window_text_field record = {
        .size = sizeof(record),
        .window = window,
        .field = field,
        .action = OK_WINDOW_FIELD_CHECK,
        .peer_pid = (uint32_t)peer
    };
    return peer > 0 && field && !ioctl(windows, OK_WINDOW_IOC_SET_TEXT_FIELD, &record);
#else
    (void)windows, (void)window, (void)field, (void)peer;
    return 0;
#endif
}

#if TI_ENABLED
int ti_update(int windows, uint32_t window, uint64_t field, struct ok_window_rectangle caret)
{
    struct ok_window_text_field record =
        {.size = sizeof(record), .window = window, .field = field, .action = OK_WINDOW_FIELD_UPDATE, .caret = caret};
    return !ioctl(windows, OK_WINDOW_IOC_SET_TEXT_FIELD, &record);
}

int ti_return(int windows, uint64_t field, uint32_t serial, uint32_t action)
{
    struct ok_window_return_key record = {.size = sizeof(record), .field = field, .serial = serial, .action = action};
    return !ioctl(windows, OK_WINDOW_IOC_RETURN_KEY, &record);
}
#endif
