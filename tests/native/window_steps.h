/*
 * The window service of the kernel (ObfuscationKernel docs/modules/window-service.md)
 * from real processes. Part of module_files_probe.c, whose personality seams and
 * reports it uses. The probe is root and the manager; a child with uid 1000 is
 * the program.
 */
#include <ok/uapi/window.h>

#define WINDOW_NODE "/dev/windows"
#define WINDOW_USER 1000u
#define WINDOW_WIDTH 320u
#define WINDOW_HEIGHT 200u
#define WINDOW_LEAVERS 70

/* In a child a failed check is an exit code: the line it is on. */
#define NEED(condition)                                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            detail("windows-line-" NEED_TEXT(__LINE__), errno);                                                        \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)
#define NEED_TEXT(line) NEED_TEXT_OF(line)
#define NEED_TEXT_OF(line) #line

static long window_request(int fd, uint32_t request, void* record)
{
    return fixture_ioctl(fd, request, (uintptr_t)record);
}

static long window_connect(int fd, uint32_t role, uint32_t desktop)
{
    struct ok_window_connect record = {.size = sizeof record, .version = OK_WINDOW_UAPI_VERSION};
    record.role = role;
    record.desktop = desktop;
    return window_request(fd, OK_WINDOW_IOC_CONNECT, &record);
}

static uint32_t window_desktop(int manager)
{
    struct ok_window_desktop record = {.size = sizeof record, .uid = WINDOW_USER};
    return window_request(manager, OK_WINDOW_IOC_CREATE_DESKTOP, &record) == 0 ? record.desktop : 0;
}

static uint32_t window_create(int fd)
{
    struct ok_window_create record = {.size = sizeof record, .kind = OK_WINDOW_KIND_TOPLEVEL};
    record.width = WINDOW_WIDTH;
    record.height = WINDOW_HEIGHT;
    return window_request(fd, OK_WINDOW_IOC_CREATE_WINDOW, &record) == 0 ? record.window : 0;
}

/* A buffer and its mapping; null when either is refused. */
static uint32_t* window_picture(
    int fd,
    uint32_t window,
    uint32_t width,
    uint32_t height,
    struct ok_window_buffer* record
)
{
    memset(record, 0, sizeof *record);
    record->size = sizeof *record;
    record->window = window;
    record->width = width;
    record->height = height;
    record->format = OK_WINDOW_FORMAT_XRGB8888;
    if (window_request(fd, OK_WINDOW_IOC_CREATE_BUFFER, record) != 0)
    {
        return NULL;
    }
    void* pixels = mmap(NULL, (size_t)record->length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)record->offset);
    return pixels == MAP_FAILED ? NULL : pixels;
}

static long window_present(int fd, uint32_t window, uint32_t buffer)
{
    struct ok_window_present record = {.size = sizeof record, .window = window, .buffer = buffer};
    record.damage_count = 1;
    record.damage[0] = (struct ok_window_rectangle){1, 2, 3, 4};
    return window_request(fd, OK_WINDOW_IOC_PRESENT, &record);
}

static int window_ready(int fd, int milliseconds)
{
    struct pollfd wait = {fd, POLLIN, 0};
    return poll(&wait, 1, milliseconds) == 1 ? wait.revents : 0;
}

static void window_program(uint32_t desktop, int ready)
{
    NEED(setuid(WINDOW_USER) == 0);
    int fd = open(WINDOW_NODE, O_RDWR | O_NONBLOCK);
    NEED(fd >= 0);
    NEED(window_connect(fd, OK_WINDOW_ROLE_MANAGER, 0) == -1 && errno == EPERM);
    NEED(window_connect(fd, OK_WINDOW_ROLE_PROGRAM, desktop + 1) == -1 && errno == ENXIO);
    NEED(window_connect(fd, OK_WINDOW_ROLE_PROGRAM, desktop) == 0);
    struct ok_window_event event;
    NEED(read(fd, &event, sizeof event) == -1 && errno == EAGAIN && window_ready(fd, 0) == 0);
    NEED(window_request(fd, OK_WINDOW_IOC_CREATE_WINDOW, NULL) == -1 && errno == EFAULT);
    const uint32_t window = window_create(fd);
    NEED(window != 0 && window_ready(fd, 0) == POLLIN);
    NEED(read(fd, &event, sizeof event) == (ssize_t)sizeof event && event.type == OK_WINDOW_EVENT_CONFIGURE);
    NEED(event.window == window && event.values[0] == (int32_t)WINDOW_WIDTH && event.serial == 1);

    /* The pages arrive cleared, are shared with a child, and stay when presented. */
    struct ok_window_buffer first, second;
    uint32_t* pixels = window_picture(fd, window, WINDOW_WIDTH, WINDOW_HEIGHT, &first);
    NEED(pixels != NULL && first.pitch == WINDOW_WIDTH * 4u);
    const size_t count = WINDOW_WIDTH * WINDOW_HEIGHT;
    for (size_t i = 0; i < count; ++i)
    {
        NEED(pixels[i] == 0);
        pixels[i] = (uint32_t)(i * 2654435761u);
    }
    pid_t child = fork();
    if (child == 0)
    {
        for (size_t i = 0; i < count; ++i)
        {
            NEED(pixels[i] == (uint32_t)(i * 2654435761u));
        }
        pixels[count - 1] = 7;
        exit(0);
    }
    int status = 0;
    NEED(child > 0 && waitpid(child, &status, 0) == child && status == 0 && pixels[count - 1] == 7);
    NEED(window_present(fd, window, first.buffer) == 0);
    NEED(window_present(fd, window, first.buffer) == -1 && errno == EBUSY);
    NEED(fixture_ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, first.buffer) == -1 && errno == EBUSY);
    uint32_t* other = window_picture(fd, window, WINDOW_WIDTH, WINDOW_HEIGHT, &second);
    NEED(other != NULL && other != pixels && other[count - 1] == 0);
    NEED(window_ready(fd, 0) == 0 && window_present(fd, window, second.buffer) == 0);
    NEED(window_ready(fd, 0) == POLLIN && read(fd, &event, sizeof event) == (ssize_t)sizeof event);
    NEED(event.type == OK_WINDOW_EVENT_BUFFER_RELEASED && event.values[0] == (int32_t)first.buffer);
    /* The mapping outlives its buffer. */
    NEED(fixture_ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, first.buffer) == 0 && pixels[1] == 2654435761u);
    NEED(munmap(pixels, (size_t)first.length) == 0);
    NEED(mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, (off_t)first.offset) == MAP_FAILED && errno == ENXIO);

    /* A blocked reader is woken when its desktop ends. */
    NEED(fcntl(fd, F_SETFL, 0) == 0 && write(ready, "r", 1) == 1);
    NEED(read(fd, &event, sizeof event) == (ssize_t)sizeof event && event.type == OK_WINDOW_EVENT_DESKTOP_ENDED);
    NEED(read(fd, &event, sizeof event) == -1 && errno == ENXIO && (window_ready(fd, 0) & POLLHUP));
    NEED(window_create(fd) == 0 && errno == ENXIO && other[0] == 0);
    exit(0);
}

/* Ends without closing anything; its nine megabytes must come back. */
static void window_leaver(uint32_t desktop)
{
    NEED(setuid(WINDOW_USER) == 0);
    int fd = open(WINDOW_NODE, O_RDWR);
    NEED(fd >= 0 && window_connect(fd, OK_WINDOW_ROLE_PROGRAM, desktop) == 0);
    const uint32_t window = window_create(fd);
    for (int i = 0; i < 3; ++i)
    {
        struct ok_window_buffer buffer;
        uint32_t* pixels = window_picture(fd, window, 1024, 768, &buffer);
        NEED(pixels != NULL && pixels[0] == 0 && pixels[1024 * 768 - 1] == 0);
        pixels[0] = pixels[1024 * 768 - 1] = 1;
        NEED(i != 0 || window_present(fd, window, buffer.buffer) == 0);
    }
    exit(0);
}

static void step_windows(void)
{
    int manager = open(WINDOW_NODE, O_RDWR), second = open(WINDOW_NODE, O_RDWR);
    int ready[2] = {-1, -1};
    if (!expect(F_WINDOWS, manager >= 0 && second >= 0 && pipe(ready) == 0, "windows-open", manager))
    {
        return;
    }
    expect(F_WINDOWS, window_desktop(manager) == 0 && errno == EPERM, "windows-no-role", 0);
    expect(F_WINDOWS, window_connect(manager, OK_WINDOW_ROLE_MANAGER, 0) == 0, "windows-manager", 0);
    expect(
        F_WINDOWS,
        window_connect(second, OK_WINDOW_ROLE_MANAGER, 0) == -1 && errno == EBUSY,
        "windows-second-manager",
        0
    );
    uint32_t desktop = window_desktop(manager);
    expect(F_WINDOWS, desktop != 0, "windows-desktop", 0);
    expect(F_WINDOWS, fixture_ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, desktop) == 0, "windows-show", desktop);
    /* Root is not the desktop's user either. */
    expect(
        F_WINDOWS,
        window_connect(second, OK_WINDOW_ROLE_PROGRAM, desktop) == -1 && errno == EPERM,
        "windows-other-uid",
        0
    );
    int status = -1;
    char byte = 0;
    pid_t child = fork();
    if (child == 0)
    {
        close(manager);
        close(second);
        close(ready[0]);
        window_program(desktop, ready[1]);
    }
    close(ready[1]);
    if (read(ready[0], &byte, 1) == 1)
    {
        sleep_ms(50); /* Most likely parked by now; the result is the same if not. */
    }
    expect(F_WINDOWS, fixture_ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, desktop) == 0, "windows-end", desktop);
    expect(F_WINDOWS, waitpid(child, &status, 0) == child && status == 0, "windows-program", status);
    close(ready[0]);

    /* If anything leaked, a desktop's 64 connections or its quarter of the memory would run out. */
    desktop = window_desktop(manager);
    for (int i = 0; i < WINDOW_LEAVERS && status == 0; ++i)
    {
        child = fork();
        if (child == 0)
        {
            window_leaver(desktop);
        }
        status = -1;
        expect(F_WINDOWS, waitpid(child, &status, 0) == child && status == 0, "windows-leaver", i);
    }
    close(second);
    close(manager);
    /* A new manager finds the desktop and ends it. */
    manager = open(WINDOW_NODE, O_RDWR);
    expect(
        F_WINDOWS,
        window_connect(manager, OK_WINDOW_ROLE_MANAGER, 0) == 0
            && fixture_ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, desktop) == 0,
        "windows-next-manager",
        desktop
    );
    close(manager);
}
