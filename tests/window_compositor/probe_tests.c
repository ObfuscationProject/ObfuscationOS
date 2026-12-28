/* Run the manager through B's fork, with a real pipe and a scripted A. */
#define _GNU_SOURCE
#include <ok/uapi/window.h>

#include <errno.h>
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

static int presented, received, refusal;
static unsigned buffers;
static struct ok_window_present last;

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
    if (number == OK_WINDOW_IOC_SET_WINDOW)
    {
        va_list args;
        va_start(args, number);
        struct ok_window_set* set = va_arg(args, struct ok_window_set*);
        assert((set->fields & OK_WINDOW_SET_LIMITS) && set->minimum_width == 51 && set->minimum_height == 35);
        va_end(args);
    }
    if (number == OK_WINDOW_IOC_CREATE_BUFFER)
    {
        va_list arguments;
        va_start(arguments, number);
        struct ok_window_buffer* buffer = va_arg(arguments, struct ok_window_buffer*);
        buffer->buffer = ++buffers;
        buffer->pitch = buffer->width * 4;
        buffer->length = buffer->pitch * buffer->height;
        va_end(arguments);
    }
    if (number == OK_WINDOW_IOC_PRESENT)
    {
        va_list arguments;
        va_start(arguments, number);
        last = *va_arg(arguments, struct ok_window_present*);
        va_end(arguments);
        if (refusal)
        {
            errno = refusal;
            return -1;
        }
        ++presented;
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
#define munmap(address, length) (free(address), 0)
#define main probe_main
#include "probe.c"
#undef main

static void send_event(uint32_t type, int first, int second)
{
    struct ok_window_event event = {.type = type, .window = 7, .serial = 12, .values = {first, second}};
    handle(&event);
}

static void check_client(void)
{
    program.name = 'B';
    struct gui_native* client = &program.client;
    client->window = 7;
    send_event(OK_WINDOW_EVENT_CONFIGURE, 80, 60);
    assert(show() && last.buffer == 1 && !last.damage_count && last.serial == 12);
    send_event(OK_WINDOW_EVENT_FRAME, 0, 0);
    send_event(OK_WINDOW_EVENT_CONFIGURE, 80, 60);
    assert(!show());

    const int outside[][2] = {{-1, 0}, {0, -1}, {80, 20}, {40, 60}};
    for (unsigned i = 0; i < 4; ++i)
    {
        send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 1);
        struct ok_window_event up = {
            .type = OK_WINDOW_EVENT_BUTTON,
            .window = 7,
            .serial = 12,
            .values = {OK_INPUT_BTN_LEFT, 0, outside[i][0], outside[i][1]}
        };
        handle(&up);
        assert(!client->left_down && !program.mark && !show());
    }
    send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 1);
    send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, -1);
    assert(!client->left_down && !program.mark);
    struct gui_native resizing = *client;
    struct ok_window_event edge = {.values = {OK_INPUT_BTN_LEFT, 0, 80, 59}};
    gui_native_configure(&resizing, 90, 70, 13);
    assert(gui_native_cancelled_release(&resizing, &edge));
    gui_native_configure(&resizing, 51, 35, 14);
    edge.values[2] = 79;
    assert(!gui_native_cancelled_release(&resizing, &edge));

    // Loss, blur and leave all cancel a click, even with a late release.
    const uint32_t cancel[] = {OK_WINDOW_EVENT_SYNC_LOST, OK_WINDOW_EVENT_FOCUS, OK_WINDOW_EVENT_POINTER};
    for (unsigned i = 0; i < 3; ++i)
    {
        send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 1);
        assert(client->left_down && !show());
        struct ok_window_event loss = {.type = cancel[i], .window = i ? 7 : 0};
        handle(&loss);
        assert(!client->left_down);
        send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 0);
        assert(!program.mark && !show());
    }
    send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 1);
    struct ok_window_event unplug = {
        .type = OK_WINDOW_EVENT_BUTTON,
        .window = 7,
        .serial = 12,
        .values = {OK_INPUT_BTN_LEFT, 0, 10, 10},
        .flags = OK_WINDOW_RELEASE_CANCELLED
    };
    handle(&unplug);
    assert(!client->left_down && !program.mark && !show());
    // BUTTON is queued ahead of the coalesced POINTER leave.
    const int edges[][2] = {{-1, 0}, {0, -1}, {80, 59}, {79, 60}};
    for (unsigned i = 0; i < sizeof(edges) / sizeof(*edges); ++i)
    {
        send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 1);
        struct ok_window_event outside = {
            .type = OK_WINDOW_EVENT_BUTTON,
            .window = 7,
            .serial = 12,
            .values = {OK_INPUT_BTN_LEFT, 0, edges[i][0], edges[i][1]}
        };
        handle(&outside);
        assert(!client->left_down && !program.mark && !show());
        send_event(OK_WINDOW_EVENT_POINTER, 0, 0);
    }
    send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 1);
    struct ok_window_event stale =
        {.type = OK_WINDOW_EVENT_BUTTON, .window = 7, .serial = 11, .values = {OK_INPUT_BTN_LEFT, 0}};
    handle(&stale);
    assert(client->left_down && !program.mark);
    send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 0);
    send_event(OK_WINDOW_EVENT_BUTTON, OK_INPUT_BTN_LEFT, 0);
    assert(program.mark == 1 && show() && last.buffer == 2);
    assert(last.damage_count == 1 && last.damage[0].x == 10 && last.damage[0].y == 10);
    assert(last.damage[0].width == 40 && last.damage[0].height == 24);
    assert(program.pictures[1].pixels[0] == 0xffffff);

    // Three buffers in flight. FRAME alone cannot make any of them writable.
    change_mark();
    assert(!show());
    send_event(OK_WINDOW_EVENT_FRAME, 0, 0);
    assert(show() && last.buffer == 3);
    gui_native_damage(client, (gui_rect){72, 55, 30, 10});
    send_event(OK_WINDOW_EVENT_FRAME, 0, 0);
    assert(!show() && presented == 3);
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0);
    uint32_t* pixels = program.pictures[0].pixels;
    pixels[0] = 42; // Outside the missed mark and the new damage.
    refusal = EAGAIN;
    assert(!show() && !client->waiting && !client->busy[0] && presented == 3);
    assert(last.damage_count == 1 && last.damage[0].width == 8 && last.damage[0].height == 5);
    assert(pixels[0] == 42 && pixels[810] == pattern(10, 10));
    assert(gui_native_timeout(client, client->refused_at + 1) == 24);
    assert(gui_native_timeout(client, client->refused_at + 25) == 0);
    pixels[55 * 80 + 72] = 43;
    client->refused_at -= 25;
    refusal = EBUSY;
    assert(!show() && client->retry_ms == 50 && pixels[55 * 80 + 72] == 43);
    client->refused_at -= 50;
    refusal = 0;
    change_mark();
    assert(gui_native_timeout(client, now_ms()) == -1 && !show());
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0);
    assert(show() && last.damage_count == 2 && !client->retry_ms && presented == 4);
    assert(pixels[0] == 42 && pixels[810] == pattern(10, 10));

    send_event(OK_WINDOW_EVENT_CONFIGURE, 90, 70);
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 2, 0);
    assert(!show());
    send_event(OK_WINDOW_EVENT_FRAME, 0, 0);
    assert(show() && !last.damage_count && program.pictures[1].pixels[90 * 70 - 1] == 0xffffff);
    // A pending frame from the resize does not count towards the animation.
    send_event(OK_WINDOW_EVENT_KEY, KEY_F, 1);
    assert(!show());
    send_event(OK_WINDOW_EVENT_FRAME, 0, 0);
    assert(program.animate == 30);
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 3, 0);
    refusal = EAGAIN;
    assert(!show());
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 1, 0);
    assert(gui_native_slot(client) == 2);
    client->refused_at -= 25;
    refusal = 0;
    for (int frame = 0; frame < 30; ++frame)
    {
        assert(show() && last.damage_count == 1);
        send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, (int)last.buffer, 0);
        assert(!show());
        send_event(OK_WINDOW_EVENT_FRAME, 0, 0);
    }
    assert(!show() && presented == 35 && !program.animate);

    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        free(program.pictures[i].pixels);
    }
    memset(&program, 0, sizeof(program));
    presented = 0;
}

int main(int argc, char** argv)
{
    assert(PROCESS_WINDOWS + REMAINING_WINDOWS == 247 && REMAINING_WINDOWS == 119);
    assert(hoard_height(128 * LARGE_WIDTH) == 128 && hoard_height(2 * LARGE_WIDTH * LARGE_HEIGHT) == LARGE_HEIGHT);
    check_client();
    fflush(stdout);
    return probe_main(argc, argv);
}
