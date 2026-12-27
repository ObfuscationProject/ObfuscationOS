/* Link with the hosted compositor flags, SDK includes and
 * -ffunction-sections -Wl,--gc-sections. Only the seat backend runs. */
#define _GNU_SOURCE
#include <ok/uapi/display.h>

#include <errno.h>
#include <sys/ioctl.h>

#include <assert.h>
#include <stdarg.h>

static int active, delayed = 3, offered;

static int fake_ioctl(int fd, unsigned long number, ...)
{
    va_list args;
    va_start(args, number);
    int result = 0;
    if (number == OK_DISPLAY_IOC_GET_INFO)
    {
        struct ok_display_info* out = va_arg(args, struct ok_display_info*);
        out->mode_count = 2;
        out->active_mode = active;
        out->version = OK_DISPLAY_UAPI_VERSION;
    }
    else if (number == OK_DISPLAY_IOC_SET_MODE)
    {
        unsigned index = va_arg(args, unsigned long);
        if (!index && delayed > 0)
        {
            --delayed;
            errno = EAGAIN;
            result = -1;
        }
        else
        {
            active = index;
        }
    }
    else if (number == OK_DISPLAY_IOC_CREATE_BUFFER)
    {
        errno = ENOMEM;
        result = -1;
    }
    else
    {
        assert(number == OK_DISPLAY_IOC_PRESENT && active == 0);
        ++offered;
    }
    va_end(args);
    return result;
}

#define ioctl fake_ioctl
#include "../../apps/compositor/backend_seat0.c"
#undef ioctl

void comp_log(const char* format, ...)
{
}

void comp_damage_all(struct comp_server* server)
{
    server->repaint_needed = 1;
}

int comp_output_resize(
    struct comp_server* server,
    uint32_t width,
    uint32_t height,
    uint32_t pitch,
    uint32_t refresh,
    uint32_t* pixels
)
{
    abort();
}

int main(void)
{
    struct comp_server server = {.present_pending = 1};
    uint32_t pixel = 0;
    seat0.scanout.pixels = &pixel;
    seat0.leased = 1;
    assert(backend_mode(&server, 1) == display_unmapped);
    assert(!server.quit && !server.present_pending && server.repaint_needed);
    server.modes.trial.phase = display_trying;
    assert(backend_mode(&server, 1) == -1 && errno == EAGAIN && delayed == 2);
    server.modes.trial.phase = display_idle;
    for (int i = 0; i < 2; ++i)
    {
        assert(backend_present(&server) != 0 && errno == EAGAIN && !offered);
    }
    assert(!backend_present(&server) && offered == 1);
    server.modes.trial.phase = display_trying;
    delayed = 1;
    assert(backend_mode(&server, 1) == display_unmapped && active == 1 && delayed == 1);
    server.modes.trial.phase = display_returning;
    assert(backend_mode(&server, 0) == -1 && active == 1);
    assert(backend_present(&server) && errno == EAGAIN && offered == 1);
    assert(!backend_mode(&server, 0) && !active && !backend_present(&server));
}
