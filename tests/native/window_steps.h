/*
 * The window service of the kernel (ObfuscationKernel docs/modules/window-service.md)
 * from real processes. Part of module_files_probe.c, whose personality seams and
 * reports it uses. The probe is root and the manager; a child with uid 1000 is
 * the program.
 */
#include <ok/uapi/input.h>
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
    /* Shown for the first time, it has the focus. */
    NEED(window_ready(fd, 0) == POLLIN && read(fd, &event, sizeof event) == (ssize_t)sizeof event);
    NEED(event.type == OK_WINDOW_EVENT_FOCUS && event.window == window && event.values[0] == 1);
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

/* Both pictures and their mappings must come back on exit. */
static void window_leaver(uint32_t desktop)
{
    NEED(setuid(WINDOW_USER) == 0);
    int fd = open(WINDOW_NODE, O_RDWR);
    NEED(fd >= 0 && window_connect(fd, OK_WINDOW_ROLE_PROGRAM, desktop) == 0);
    const uint32_t window = window_create(fd);
    struct ok_window_budget budget = {.size = sizeof budget};
    NEED(window_request(fd, OK_WINDOW_IOC_GET_BUDGET, &budget) == 0);
    const uint32_t height = budget.pair_pixels < 1024 * 768 ? budget.pair_pixels / 1024 : 768;
    NEED(height >= WINDOW_HEIGHT);
    for (int i = 0; i < 2; ++i)
    {
        struct ok_window_buffer buffer;
        uint32_t* pixels = window_picture(fd, window, 1024, height, &buffer);
        NEED(pixels != NULL && pixels[0] == 0 && pixels[1024 * height - 1] == 0);
        pixels[0] = pixels[1024 * height - 1] = 1;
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

    /* If anything leaked, the desktop's quarter of the memory would run out. */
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
    struct ok_window_desktops list = {.size = sizeof list};
    manager = open(WINDOW_NODE, O_RDWR);
    expect(
        F_WINDOWS,
        window_connect(manager, OK_WINDOW_ROLE_MANAGER, 0) == 0
            && window_request(manager, OK_WINDOW_IOC_GET_DESKTOPS, &list) == 0 && list.count == 1
            && list.entries[0].desktop == desktop && list.entries[0].uid == WINDOW_USER
            && fixture_ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, desktop) == 0,
        "windows-next-manager",
        desktop
    );
    close(manager);
}

/* The next event, and whether it is of this type; none for 20 s is a failure. */
static int window_next(int fd, struct ok_window_event* event, uint32_t type)
{
    memset(event, 0, sizeof *event);
    return (window_ready(fd, 20000) & POLLIN) && read(fd, event, sizeof *event) == (ssize_t)sizeof *event
           && event->type == type;
}

static int window_is_key(const struct ok_window_event* event, uint32_t window, int32_t code, int32_t pressed)
{
    return event->window == window && event->values[0] == code && event->values[1] == pressed;
}

/* The harness sends the seat's keyboard this key when it sees the line. */
static void window_wait_line(const char* key)
{
    struct line line = {.used = 0};
    put(&line, "OK_MODULE_FILES_INPUT probe=" PROBE_NAME " key=");
    put(&line, key);
    emit(&line);
}

/* A program with one shown window on `desktop`. */
static int window_open_program(uint32_t desktop, uint32_t* window)
{
    struct ok_window_buffer buffer;
    struct ok_window_event event;
    int fd = open(WINDOW_NODE, O_RDWR | O_NONBLOCK);
    if (fd < 0 || window_connect(fd, OK_WINDOW_ROLE_PROGRAM, desktop) != 0)
    {
        return -1;
    }
    *window = window_create(fd);
    if (!window_next(fd, &event, OK_WINDOW_EVENT_CONFIGURE)
        || !window_picture(fd, *window, WINDOW_WIDTH, WINDOW_HEIGHT, &buffer)
        || window_present(fd, *window, buffer.buffer) != 0)
    {
        return -1;
    }
    return fd;
}

static long window_clipboard(int fd, uint32_t request, uint32_t serial, void* bytes, uint32_t length, uint32_t* total)
{
    struct ok_window_clipboard record = {.size = sizeof record, .serial = serial, .length = length};
    record.data = (uintptr_t)bytes;
    if (request == OK_WINDOW_IOC_SET_CLIPBOARD)
    {
        strcpy(record.type, "text/plain");
    }
    const long result = window_request(fd, request, &record);
    *total = record.length;
    return result == 0 && strcmp(record.type, "text/plain") != 0 ? -2 : result;
}

/*
 * The seat's keyboard through the kernel to a window, the clipboard and the
 * lock. One root process is the manager, the compositor and two programs.
 */
static void step_window_input(void)
{
    static uint8_t copied[10000], pasted[10000];
    struct ok_seat_lease lease = {.size = sizeof lease, .version = OK_SEAT_UAPI_VERSION};
    struct ok_window_screen screen = {.size = sizeof screen, .width = 640, .height = 480};
    struct ok_window_action action = {.size = sizeof action, .action = OK_WINDOW_ACTION_ACTIVATE};
    struct ok_window_desktop desktop = {.size = sizeof desktop};
    struct ok_window_desktop greeter = {.size = sizeof greeter, .flags = OK_WINDOW_DESKTOP_GREETER};
    struct ok_window_event event;
    uint32_t window = 0, form = 0, total = 0;
    int manager = open(WINDOW_NODE, O_RDWR), compositor = open(WINDOW_NODE, O_RDWR | O_NONBLOCK);
    int seat = open("/dev/seat0", O_RDWR);
    if (!expect(F_WINDOW_INPUT, manager >= 0 && compositor >= 0 && seat >= 0, "input-open", seat))
    {
        return;
    }
#define INPUT(condition, step) expect(F_WINDOW_INPUT, (condition), step, (long)event.type)
    memset(&event, 0, sizeof event);
    INPUT(window_connect(manager, OK_WINDOW_ROLE_MANAGER, 0) == 0, "input-manager");
    INPUT(
        window_request(manager, OK_WINDOW_IOC_CREATE_DESKTOP, &desktop) == 0
            && window_request(manager, OK_WINDOW_IOC_CREATE_DESKTOP, &greeter) == 0
            && fixture_ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, desktop.desktop) == 0,
        "input-desktops"
    );
    /* Root without the seat is not the compositor. */
    INPUT(window_connect(compositor, OK_WINDOW_ROLE_COMPOSITOR, 0) == -1 && errno == EPERM, "input-no-seat");
    INPUT(fixture_ioctl(seat, OK_SEAT_IOC_ACQUIRE, (uintptr_t)&lease) == 0, "input-lease");
    INPUT(window_connect(compositor, OK_WINDOW_ROLE_COMPOSITOR, 0) == 0, "input-compositor");
    INPUT(window_request(compositor, OK_WINDOW_IOC_SET_SCREEN, &screen) == 0, "input-screen");
    int login = window_open_program(greeter.desktop, &form);
    int program = window_open_program(desktop.desktop, &window);
    if (!INPUT(login >= 0 && program >= 0, "input-programs"))
    {
        return;
    }
    INPUT(window_next(program, &event, OK_WINDOW_EVENT_FOCUS) && event.values[0] == 1, "input-focus");

    window_wait_line("a");
    INPUT(window_next(program, &event, OK_WINDOW_EVENT_KEY) && window_is_key(&event, window, 30, 1), "input-press");
    const uint32_t serial = event.serial;
    INPUT(window_next(program, &event, OK_WINDOW_EVENT_KEY) && window_is_key(&event, window, 30, 0), "input-release");
    INPUT(serial != 0 && event.serial == serial, "input-serial");
    /* The holder of the seat reads no key. */
    for (char node[] = "/dev/input/event0"; node[16] < '8'; ++node[16])
    {
        int raw = open(node, O_RDWR | O_NONBLOCK);
        if (raw >= 0)
        {
            uint8_t bytes[256];
            INPUT(read(raw, bytes, sizeof bytes) == -1 && errno == EAGAIN && window_ready(raw, 0) == 0, "input-raw");
            close(raw);
        }
    }

    for (size_t i = 0; i < sizeof copied; ++i)
    {
        copied[i] = (uint8_t)(i * 7 + 1);
    }
    INPUT(
        window_clipboard(login, OK_WINDOW_IOC_SET_CLIPBOARD, serial, copied, 9, &total) == -1 && errno == EPERM,
        "input-copy-other"
    );
    INPUT(
        window_clipboard(program, OK_WINDOW_IOC_SET_CLIPBOARD, serial, (void*)16, 9000, &total) == -1
            && errno == EFAULT,
        "input-copy-fault"
    );
    INPUT(window_clipboard(program, OK_WINDOW_IOC_SET_CLIPBOARD, serial, copied, 9000, &total) == 0, "input-copy");
    INPUT(
        window_clipboard(program, OK_WINDOW_IOC_GET_CLIPBOARD, 0, pasted, sizeof pasted, &total) == 0 && total == 9000
            && memcmp(copied, pasted, 9000) == 0 && pasted[9000] == 0,
        "input-paste"
    );
    INPUT(
        window_clipboard(program, OK_WINDOW_IOC_GET_CLIPBOARD, 0, (void*)16, 9000, &total) == -1 && errno == EFAULT,
        "input-paste-fault"
    );
    action.window = window;
    action.serial = serial;
    INPUT(window_request(program, OK_WINDOW_IOC_ACT, &action) == 0, "input-act");

    /* Locked: the login screen has the keys, and the desktop hears nothing. */
    INPUT(fixture_ioctl(manager, OK_WINDOW_IOC_LOCK, desktop.desktop) == 0, "input-lock");
    INPUT(
        fixture_ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, desktop.desktop) == -1 && errno == EBUSY,
        "input-show-locked"
    );
    INPUT(window_next(program, &event, OK_WINDOW_EVENT_FOCUS) && event.values[0] == 0, "input-blur");
    INPUT(window_next(login, &event, OK_WINDOW_EVENT_FOCUS) && event.values[0] == 1, "input-login-focus");
    window_wait_line("b");
    INPUT(window_next(login, &event, OK_WINDOW_EVENT_KEY) && window_is_key(&event, form, 48, 1), "input-login-press");
    INPUT(window_next(login, &event, OK_WINDOW_EVENT_KEY) && window_is_key(&event, form, 48, 0), "input-login-release");
    INPUT(window_ready(program, 0) == 0, "input-locked-quiet");
    INPUT(window_request(program, OK_WINDOW_IOC_ACT, &action) == -1 && errno == EPERM, "input-act-late");
    INPUT(
        window_clipboard(program, OK_WINDOW_IOC_GET_CLIPBOARD, 0, pasted, 1, &total) == -1 && errno == EPERM,
        "input-paste-locked"
    );
    INPUT(
        fixture_ioctl(manager, OK_WINDOW_IOC_UNLOCK, desktop.desktop) == 0
            && fixture_ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, desktop.desktop) == 0,
        "input-unlock"
    );
    INPUT(window_next(program, &event, OK_WINDOW_EVENT_FOCUS) && event.values[0] == 1, "input-refocus");

    /* Without the seat the compositor's connection is over. */
    INPUT(fixture_ioctl(seat, OK_SEAT_IOC_RELEASE, 0) == 0, "input-give-back");
    INPUT((window_ready(compositor, 20000) & POLLHUP) != 0, "input-compositor-ended");
    INPUT(read(compositor, &event, sizeof event) == -1 && errno == ENXIO, "input-compositor-read");
    INPUT(
        fixture_ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, desktop.desktop) == 0
            && fixture_ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, greeter.desktop) == 0,
        "input-end"
    );
#undef INPUT
    close(program);
    close(login);
    close(seat);
    close(compositor);
    close(manager);
}
