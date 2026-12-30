/*
 * The window compositor's guest gate (scripts/test_window_compositor.py): a
 * manager, /bin/window-compositor and two programs with uid 1000 on one desktop.
 * The harness moves the pointer and presses keys through QMP, writes one word a
 * line on the console, and compares screenshots with the patterns drawn here.
 * `window-probe limits` fills a desktop instead (limits.h).
 */
#define _GNU_SOURCE
#include "../../lib/gui/native.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define USER 1000u
#define KEY_F 33
#define MARK_WIDTH 40
#define MARK_HEIGHT 24

static void need(int condition, const char* what)
{
    if (!condition)
    {
        printf("OK_TEST_FAIL window-probe step=%s errno=%d\n", what, errno);
        fflush(stdout);
        kill(0, SIGKILL);
    }
}

static uint32_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u);
}

static int connect_as(uint32_t role, uint32_t desktop)
{
    struct ok_window_connect record = {.size = sizeof(record), .version = OK_WINDOW_UAPI_VERSION};
    record.role = role;
    record.desktop = desktop;
    int fd = open("/dev/windows", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    need(fd >= 0 && ioctl(fd, OK_WINDOW_IOC_CONNECT, &record) == 0, "connect");
    return fd;
}

/* ---- a program ---- */

struct picture
{
    uint32_t number, width, height;
    size_t length;
    uint32_t* pixels;
};

static struct
{
    char name;
    int fd;
    struct gui_native client;
    uint32_t base, mark, format;
    struct picture pictures[OK_WINDOW_MAX_BUFFERS];
    int animate, animating;
    uint32_t started;
} program;

/* A checkerboard inside a white line; the mark is a square that changes colour. */
static uint32_t pattern(int x, int y)
{
    if (program.format == OK_WINDOW_FORMAT_ARGB8888)
    {
        return 0x80000000u | (program.base >> 1 & 0x7f7f7f);
    }
    if (x == 0 || y == 0 || x == program.client.width - 1 || y == program.client.height - 1)
    {
        return 0xffffff;
    }
    if (x >= 10 && y >= 10 && x < 10 + MARK_WIDTH && y < 10 + MARK_HEIGHT)
    {
        return program.mark * 0x3b5d79u & 0xffffff;
    }
    return program.base ^ (((x / 16) ^ (y / 16)) & 1u ? 0x202020u : 0);
}

static void drop(struct picture* picture)
{
    if (picture->number)
    {
        need(munmap(picture->pixels, picture->length) == 0, "unmap");
        need(ioctl(program.fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)picture->number) == 0, "destroy-buffer");
        memset(picture, 0, sizeof(*picture));
    }
}

static void draw(void* user, gui_canvas* canvas)
{
    (void)user;
    for (int y = canvas->clip_y0; y < canvas->clip_y1; ++y)
    {
        for (int x = canvas->clip_x0; x < canvas->clip_x1; ++x)
        {
            canvas->pixels[y * canvas->stride + x] = pattern(x, y);
        }
    }
}

static void change_mark(void)
{
    ++program.mark;
    gui_native_damage(&program.client, (gui_rect){10, 10, MARK_WIDTH, MARK_HEIGHT});
}

static int show(void)
{
    struct gui_native* client = &program.client;
    int slot = gui_native_slot(client);
    if (slot < 0 || gui_native_timeout(client, now_ms()) > 0)
    {
        return 0;
    }
    struct picture* picture = &program.pictures[slot];
    if (picture->width != (uint32_t)client->width || picture->height != (uint32_t)client->height)
    {
        drop(picture);
    }
    if (!picture->number)
    {
        struct ok_window_buffer record = {.size = sizeof(record), .window = program.client.window};
        record.width = program.client.width;
        record.height = program.client.height;
        record.format = program.format;
        need(ioctl(program.fd, OK_WINDOW_IOC_CREATE_BUFFER, &record) == 0, "create-buffer");
        void* pixels =
            mmap(NULL, (size_t)record.length, PROT_READ | PROT_WRITE, MAP_SHARED, program.fd, (off_t)record.offset);
        need(pixels != MAP_FAILED && record.pitch == record.width * 4, "map-buffer");
        *picture = (struct picture){record.buffer, record.width, record.height, (size_t)record.length, pixels};
    }
    gui_canvas canvas;
    gui_canvas_init(&canvas, picture->pixels, client->width, client->height, client->width);
    gui_paint_buffer(&canvas, &client->age[slot], draw, NULL);
    int accepted = gui_native_present(client, program.fd, slot, picture->number, now_ms());
    need(accepted >= 0, "present");
    if (!accepted)
    {
        return 0;
    }
    program.animating = program.animate != 0;
    printf(
        "OK_WINDOW_PROBE program=%c presented=%dx%d mark=%u\n",
        program.name,
        program.client.width,
        program.client.height,
        program.mark
    );
    return 1;
}

static void handle(const struct ok_window_event* event)
{
    enum gui_native_action action = gui_native_event(&program.client, event);
    switch (event->type)
    {
        case OK_WINDOW_EVENT_BUTTON:
            printf(
                "OK_WINDOW_PROBE program=%c button=%d state=%d at=%d,%d\n",
                program.name,
                event->values[0],
                event->values[1],
                event->values[2],
                event->values[3]
            );
            if (action == GUI_NATIVE_RELEASE)
            {
                change_mark();
            }
            break;
        case OK_WINDOW_EVENT_KEY:
            printf("OK_WINDOW_PROBE program=%c key=%d state=%d\n", program.name, event->values[0], event->values[1]);
            if (event->values[0] == KEY_F && event->values[1])
            {
                program.animating = 0;
                program.animate = 30;
                program.started = now_ms();
                change_mark();
            }
            break;
        case OK_WINDOW_EVENT_FRAME:
            if (action != GUI_NATIVE_FRAME || !program.animating)
            {
                break;
            }
            program.animating = 0;
            if (--program.animate)
            {
                change_mark();
            }
            else
            {
                printf("OK_WINDOW_PROBE program=%c frames=30 ms=%u\n", program.name, now_ms() - program.started);
                program.started = 0;
            }
            break;
        case OK_WINDOW_EVENT_CLOSE:
            printf("OK_WINDOW_PROBE program=%c closed\n", program.name);
            exit(0);
        case OK_WINDOW_EVENT_DESKTOP_ENDED:
            exit(0);
        default:
            break;
    }
}

static _Noreturn void run_program(
    char name,
    uint32_t uid,
    uint32_t desktop,
    uint32_t width,
    uint32_t height,
    uint32_t base,
    const char* title,
    int ready
)
{
    need(uid == 0 || setuid(uid) == 0, "setuid");
    program.name = name;
    program.fd = connect_as(OK_WINDOW_ROLE_PROGRAM, desktop);
    gui_native_configure(&program.client, (int)width, (int)height, 0);
    program.base = base;
    program.format = OK_WINDOW_FORMAT_XRGB8888;
    struct ok_window_create record = {.size = sizeof(record), .kind = OK_WINDOW_KIND_TOPLEVEL};
    record.width = width;
    record.height = height;
    need(ioctl(program.fd, OK_WINDOW_IOC_CREATE_WINDOW, &record) == 0, "create-window");
    program.client.window = record.window;
    struct ok_window_set set = {.size = sizeof(set), .window = record.window};
    set.fields = OK_WINDOW_SET_TITLE | OK_WINDOW_SET_CURSOR | OK_WINDOW_SET_LIMITS;
    /* Leave the entire animated mark inside the white border. */
    set.minimum_width = 10 + MARK_WIDTH + 1;
    set.minimum_height = 10 + MARK_HEIGHT + 1;
    set.cursor = OK_WINDOW_CURSOR_CROSS;
    snprintf(set.title, sizeof(set.title), "%s", title);
    need(ioctl(program.fd, OK_WINDOW_IOC_SET_WINDOW, &set) == 0, "set-window");
    int first = 1;
    for (;;)
    {
        if (show() && first)
        {
            if (ready >= 0)
            {
                need(write(ready, &name, 1) == 1, "signal-present");
                close(ready);
            }
            printf("OK_WINDOW_PROBE program=%c window=%u base=%06x\n", name, record.window, base);
            first = 0;
        }
        struct ok_window_event event;
        struct pollfd wait = {program.fd, POLLIN, 0};
        int count = poll(&wait, 1, gui_native_timeout(&program.client, now_ms()));
        need(count >= 0, "poll");
        while (read(program.fd, &event, sizeof(event)) == (ssize_t)sizeof(event))
        {
            handle(&event);
        }
        need(errno == EAGAIN, "read-event");
    }
}

/* ---- the manager ---- */

static pid_t start_compositor(const char* option, uint32_t desktop)
{
    pid_t child = fork();
    if (child == 0)
    {
        char id[16], uid[16];
        snprintf(id, sizeof(id), "%u", desktop);
        snprintf(uid, sizeof(uid), "%u", USER);
        mkdir("/run/wayland", 0711);
        execl("/bin/window-compositor", "window-compositor", "--user-desktop", id, uid, option, (char*)NULL);
        need(0, "exec");
    }
    need(child > 0, "fork");
    return child;
}

static uint32_t create_desktop(int manager, uint32_t uid, uint32_t flags)
{
    struct ok_window_desktop record = {.size = sizeof(record), .uid = uid, .flags = flags};
    need(ioctl(manager, OK_WINDOW_IOC_CREATE_DESKTOP, &record) == 0, "create-desktop");
    return record.desktop;
}

static void lock(int manager, uint32_t desktop)
{
    const uint32_t start = now_ms();
    need(ioctl(manager, OK_WINDOW_IOC_LOCK, (unsigned long)desktop) == 0, "lock");
    struct pollfd wait = {manager, POLLIN, 0};
    struct ok_window_event event;
    need(poll(&wait, 1, 20000) == 1, "locked-event");
    need(read(manager, &event, sizeof(event)) == (ssize_t)sizeof(event), "locked-read");
    need(event.type == OK_WINDOW_EVENT_LOCKED && event.values[0] == (int32_t)desktop, "locked");
    printf("OK_WINDOW_PROBE locked blanked=%d ms=%u\n", event.values[1], now_ms() - start);
}

#include "limits.h"

/* Only the disposable development image needs a session without a login. */
static int run_application(char** command)
{
    int manager = connect_as(OK_WINDOW_ROLE_MANAGER, 0);
    uint32_t desktop = create_desktop(manager, USER, 0);
    need(ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)desktop) == 0, "show");
    pid_t compositor = start_compositor("--trace", desktop);
    pid_t child = fork();
    if (!child)
    {
        char id[16];
        snprintf(id, sizeof(id), "%u", desktop);
        need(setgid(USER) == 0 && setuid(USER) == 0, "application-user");
        need(setenv("OK_DESKTOP", id, 1) == 0, "application-desktop");
        execv(command[0], command);
        perror("application");
        _exit(127);
    }
    int status = 0;
    need(child > 0 && waitpid(child, &status, 0) == child, "application");
    need(ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, (unsigned long)desktop) == 0, "end-desktop");
    need(kill(compositor, SIGKILL) == 0 && waitpid(compositor, NULL, 0) == compositor, "compositor-exit");
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    setpgid(0, 0);
    if (argc >= 3 && !strcmp(argv[1], "--app"))
    {
        return run_application(argv + 2);
    }
    if (argc > 1)
    {
        need(!strcmp(argv[1], "limits"), "arguments");
        return limits();
    }
    int manager = connect_as(OK_WINDOW_ROLE_MANAGER, 0);
    const uint32_t greeter = create_desktop(manager, 0, OK_WINDOW_DESKTOP_GREETER);
    const uint32_t desktop = create_desktop(manager, USER, 0);
    need(ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)desktop) == 0, "show");
    pid_t programs[3];
    if ((programs[0] = fork()) == 0)
    {
        run_program('G', 0, greeter, 200, 100, 0x303060, "Login", -1);
    }
    int ready[2];
    need(pipe(ready) == 0, "ready-pipe");
    if ((programs[1] = fork()) == 0)
    {
        close(ready[0]);
        run_program('A', USER, desktop, 320, 200, 0xa04040, "Window A \xe7\xba\xa2\xe8\x89\xb2", ready[1]);
    }
    close(ready[1]);
    char first;
    need(read(ready[0], &first, 1) == 1 && first == 'A', "wait-present");
    close(ready[0]);
    if ((programs[2] = fork()) == 0)
    {
        run_program('B', USER, desktop, 240, 160, 0x4040a0, "Window B", -1);
    }
    need(programs[0] > 0 && programs[1] > 0 && programs[2] > 0, "fork-programs");
    pid_t compositor = start_compositor("--trace", desktop);
    char line[64];
    while (fgets(line, sizeof(line), stdin))
    {
        line[strcspn(line, "\r\n")] = '\0';
        int status = 0;
        if (!strcmp(line, "restart"))
        {
            need(kill(compositor, SIGKILL) == 0 && waitpid(compositor, &status, 0) == compositor, "kill");
            need(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "killed");
            compositor = start_compositor("--trace", desktop);
        }
        else if (!strcmp(line, "lock"))
        {
            lock(manager, desktop);
        }
        else if (!strcmp(line, "unlock"))
        {
            need(ioctl(manager, OK_WINDOW_IOC_UNLOCK, (unsigned long)desktop) == 0, "unlock");
            need(ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)desktop) == 0, "show-again");
        }
        else if (!strcmp(line, "stop"))
        {
            need(kill(compositor, SIGSTOP) == 0, "stop");
            need(waitpid(compositor, &status, WUNTRACED) == compositor && WIFSTOPPED(status), "stopped");
        }
        else if (!strcmp(line, "continue"))
        {
            need(kill(compositor, SIGCONT) == 0, "continue");
        }
        else if (!strcmp(line, "quit"))
        {
            break;
        }
        else
        {
            need(0, "command");
        }
        printf("OK_WINDOW_PROBE done=%s\n", line);
    }
    /* The compositor ends last: the programs go with their desktops. */
    need(ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, (unsigned long)desktop) == 0, "end-desktop");
    need(ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, (unsigned long)greeter) == 0, "end-greeter");
    for (unsigned i = 0; i < 3; ++i)
    {
        int status = 0;
        need(waitpid(programs[i], &status, 0) == programs[i] && status == 0, "program-exit");
    }
    need(waitpid(compositor, NULL, WNOHANG) == 0, "compositor-lives");
    need(kill(compositor, SIGKILL) == 0 && waitpid(compositor, NULL, 0) == compositor, "compositor-exit");
    printf("OK_WINDOW_PROBE exit=0\n");
    return 0;
}
