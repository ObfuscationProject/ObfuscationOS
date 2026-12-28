/*
 * `window-probe limits`: what one program can take from the window service, that a
 * refusal is an error and nothing else, that other programs and the compositor work
 * while one has all it may have, and that everything comes back when it ends or is
 * killed (ObfuscationKernel docs/modules/window-service.md, "Limits and memory").
 * Part of probe.c, whose helpers it uses.
 */

/* One process may have half of a desktop's windows and half of its picture memory. */
#define PROCESS_WINDOWS (OK_WINDOW_MAX_DESKTOP_WINDOWS / 2u)
#define REMAINING_WINDOWS (OK_WINDOW_MAX_PROGRAM_WINDOWS - PROCESS_WINDOWS)
#define SEQUENCE 300u
#define SMALL_WIDTH 64u
#define SMALL_HEIGHT 48u
#define LARGE_WIDTH 1024u
#define LARGE_HEIGHT 512u

struct client
{
    pid_t pid;
    int orders, answers;
};

/* A window with the two pictures of a program that draws. */
struct drawn
{
    int fd;
    uint32_t window, pictures[2];
    unsigned shown;
};

/* How many large pictures a program has had; known after the first one. */
static uint32_t large_pictures, large_height;

static uint32_t hoard_height(uint32_t limit)
{
    uint32_t height = limit / LARGE_WIDTH;
    return height > LARGE_HEIGHT ? LARGE_HEIGHT : height;
}

static uint32_t try_window(int fd)
{
    struct ok_window_create record = {.size = sizeof(record), .kind = OK_WINDOW_KIND_TOPLEVEL};
    record.width = SMALL_WIDTH;
    record.height = SMALL_HEIGHT;
    return ioctl(fd, OK_WINDOW_IOC_CREATE_WINDOW, &record) == 0 ? record.window : 0;
}

/* A mapped picture that was clear, or 0 when the service refuses it. */
static uint32_t try_picture(int fd, uint32_t window, uint32_t width, uint32_t height)
{
    struct ok_window_buffer record = {.size = sizeof(record), .window = window, .width = width, .height = height};
    record.format = OK_WINDOW_FORMAT_XRGB8888;
    if (ioctl(fd, OK_WINDOW_IOC_CREATE_BUFFER, &record) != 0)
    {
        return 0;
    }
    uint32_t* pixels = mmap(NULL, (size_t)record.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)record.offset);
    need(pixels != MAP_FAILED, "limits-map");
    need(pixels[0] == 0 && pixels[width * height - 1] == 0, "limits-clear");
    pixels[0] = pixels[width * height - 1] = 0xffffff;
    return record.buffer;
}

static void present_picture(const struct drawn* drawn)
{
    struct ok_window_present record = {.size = sizeof(record), .window = drawn->window};
    record.buffer = drawn->pictures[drawn->shown];
    need(ioctl(drawn->fd, OK_WINDOW_IOC_PRESENT, &record) == 0, "limits-present");
}

/* False when the service refuses the window; its pictures must come. */
static int try_drawn(struct drawn* drawn, int fd)
{
    *drawn = (struct drawn){.fd = fd, .window = try_window(fd)};
    if (!drawn->window)
    {
        return 0;
    }
    for (unsigned i = 0; i < 2; ++i)
    {
        drawn->pictures[i] = try_picture(fd, drawn->window, SMALL_WIDTH, SMALL_HEIGHT);
        need(drawn->pictures[i] != 0, "limits-picture");
    }
    present_picture(drawn);
    return 1;
}

/* Until the compositor has shown the newest picture and `released`, if any, is free. */
static void wait_shown(const struct drawn* drawn, uint32_t released)
{
    int shown = 0;
    while (!shown || released)
    {
        struct ok_window_event event;
        struct pollfd wait = {drawn->fd, POLLIN, 0};
        need(poll(&wait, 1, 60000) == 1, "limits-shown");
        need(read(drawn->fd, &event, sizeof(event)) == (ssize_t)sizeof(event), "limits-event");
        if (event.window == drawn->window)
        {
            shown |= event.type == OK_WINDOW_EVENT_FRAME;
            released =
                event.type == OK_WINDOW_EVENT_BUFFER_RELEASED && event.values[0] == (int32_t)released ? 0 : released;
        }
    }
}

/* What an ended program held can come back a moment after it was waited for. */
static int refused_for_good(uint32_t since)
{
    need(errno == ENOSPC, "limits-error");
    usleep(10000);
    return now_ms() - since > 2000;
}

static void answer(const struct client* self, uint32_t value)
{
    need(write(self->answers, &value, sizeof(value)) == (ssize_t)sizeof(value), "limits-answer");
}

/* The next order is another picture; the end of the program otherwise. */
static int ordered(const struct client* self)
{
    char word = 0;
    need(read(self->orders, &word, 1) == 1, "limits-order");
    return word == 'd';
}

/* Many windows one after the other on one connection. */
static void run_sequence(const struct client* self, uint32_t desktop)
{
    int fd = connect_as(OK_WINDOW_ROLE_PROGRAM, desktop);
    for (uint32_t i = 0; i < SEQUENCE; ++i)
    {
        struct ok_window_buffer record = {.size = sizeof(record), .width = SMALL_WIDTH, .height = SMALL_HEIGHT};
        struct drawn drawn = {.fd = fd, .window = try_window(fd)};
        need(drawn.window != 0, "limits-sequence");
        record.window = drawn.window;
        record.format = OK_WINDOW_FORMAT_XRGB8888;
        need(ioctl(fd, OK_WINDOW_IOC_CREATE_BUFFER, &record) == 0, "limits-sequence-picture");
        drawn.pictures[0] = record.buffer;
        void* pixels = mmap(NULL, (size_t)record.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)record.offset);
        need(pixels != MAP_FAILED, "limits-sequence-map");
        memset(pixels, (int)i, (size_t)record.length);
        present_picture(&drawn);
        need(munmap(pixels, (size_t)record.length) == 0, "limits-sequence-unmap");
        need(ioctl(fd, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)drawn.window) == 0, "limits-sequence-destroy");
    }
    answer(self, SEQUENCE);
}

/*
 * A connection for each window, as lib/gui's windows have, up to the process's last
 * one. The service refuses the next; the process has descriptors left.
 */
static void run_connections(const struct client* self, uint32_t desktop)
{
    uint32_t count = 0;
    int fd;
    while ((fd = open("/dev/windows", O_RDWR | O_CLOEXEC)) >= 0)
    {
        struct drawn drawn;
        close(fd);
        need(try_drawn(&drawn, connect_as(OK_WINDOW_ROLE_PROGRAM, desktop)), "limits-connection-window");
        ++count;
    }
    need(errno == ENOSPC, "limits-connections");
    fd = dup(self->orders);
    need(fd >= 0 && close(fd) == 0, "limits-descriptors");
    answer(self, count);
}

/* Fill a process share or the remaining ordinary slots. */
static void draw_crowd(const struct client* self, uint32_t desktop, unsigned windows)
{
    const uint32_t start = now_ms();
    struct drawn first = {0}, last = {0};
    int fds[3];
    for (unsigned i = 0; i < 3; ++i)
    {
        fds[i] = connect_as(OK_WINDOW_ROLE_PROGRAM, desktop);
    }
    for (unsigned i = 0; i < windows; ++i)
    {
        while (!try_drawn(&last, fds[i / OK_WINDOW_MAX_WINDOWS]))
        {
            need(!refused_for_good(start), "limits-crowd");
        }
        first = i ? first : last;
        if (i + 1 == OK_WINDOW_MAX_WINDOWS)
        {
            need(try_window(fds[0]) == 0 && errno == ENOSPC, "limits-connection");
        }
    }
    need(try_window(fds[2]) == 0 && errno == ENOSPC, "limits-process");
    /* A refusal takes nothing: without one window there is room for one, not for two. */
    need(ioctl(fds[0], OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)first.window) == 0, "limits-make-room");
    need(try_drawn(&last, fds[2]), "limits-one-more");
    need(try_window(fds[2]) == 0 && errno == ENOSPC, "limits-process-again");
    wait_shown(&last, 0);
    answer(self, windows);
    while (ordered(self))
    {
        const uint32_t before = last.pictures[last.shown];
        last.shown ^= 1u;
        present_picture(&last);
        wait_shown(&last, before);
        answer(self, 1);
    }
}

static void run_crowd(const struct client* self, uint32_t desktop)
{
    draw_crowd(self, desktop, PROCESS_WINDOWS);
}

static void run_remaining(const struct client* self, uint32_t desktop)
{
    draw_crowd(self, desktop, REMAINING_WINDOWS);
}

/* A desktop that is full takes the program and refuses its window. */
static void run_refused(const struct client* self, uint32_t desktop)
{
    int fd = connect_as(OK_WINDOW_ROLE_PROGRAM, desktop);
    need(try_window(fd) == 0 && errno == ENOSPC, "limits-desktop");
    answer(self, 0);
}

/* As much picture memory as a process may have. */
static void run_hoard(const struct client* self, uint32_t desktop)
{
    const uint32_t start = now_ms();
    int fd = connect_as(OK_WINDOW_ROLE_PROGRAM, desktop);
    struct ok_window_budget budget = {.size = sizeof(budget)};
    need(!ioctl(fd, OK_WINDOW_IOC_GET_BUDGET, &budget), "limits-budget");
    uint32_t height = hoard_height(budget.max_pixels);
    need(height && (!large_height || height == large_height), "limits-height");
    uint32_t count = 0, window = 0, picture = 0;
    for (;; ++count)
    {
        if (count % OK_WINDOW_MAX_BUFFERS == 0)
        {
            window = try_window(fd);
            need(window != 0, "limits-hoard-window");
        }
        uint32_t next;
        while ((next = try_picture(fd, window, LARGE_WIDTH, height)) == 0)
        {
            if (count >= large_pictures || refused_for_good(start))
            {
                break;
            }
        }
        if (!next)
        {
            break;
        }
        picture = next;
    }
    need(errno == ENOSPC && count > 0, "limits-memory");
    /* Mapped still, so the destroyed picture keeps its charge. */
    need(ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)picture) == 0, "limits-destroy");
    need(try_picture(fd, window, LARGE_WIDTH, height) == 0 && errno == ENOSPC, "limits-mapped-charge");
    answer(self, count);
    answer(self, height);
}

typedef void (*client_run)(const struct client* self, uint32_t desktop);

static uint32_t client_answer(const struct client* client)
{
    uint32_t value = 0;
    need(read(client->answers, &value, sizeof(value)) == (ssize_t)sizeof(value), "limits-client");
    return value;
}

/* Starts a program with uid 1000; `value` is its first answer. It lives until end_client. */
static struct client start_client(int manager, client_run run, uint32_t desktop, uint32_t* value)
{
    int orders[2], answers[2];
    need(pipe(orders) == 0 && pipe(answers) == 0, "limits-pipes");
    const pid_t child = fork();
    if (child == 0)
    {
        const struct client self = {.orders = orders[0], .answers = answers[1]};
        close(manager);
        close(orders[1]);
        close(answers[0]);
        need(setuid(USER) == 0, "limits-setuid");
        run(&self, desktop);
        if (run != run_crowd && run != run_remaining)
        {
            need(!ordered(&self), "limits-unexpected-order");
        }
        exit(0); /* Everything is still open and mapped. */
    }
    need(child > 0, "limits-fork");
    close(orders[0]);
    close(answers[1]);
    const struct client client = {child, orders[1], answers[0]};
    *value = client_answer(&client);
    return client;
}

static void end_client(const struct client* client, int killed)
{
    int status = 0;
    if (killed)
    {
        need(kill(client->pid, SIGKILL) == 0, "limits-kill");
    }
    else
    {
        need(write(client->orders, "q", 1) == 1, "limits-quit");
    }
    need(waitpid(client->pid, &status, 0) == client->pid, "limits-wait");
    need(killed ? WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL : status == 0, "limits-end");
    close(client->orders);
    close(client->answers);
}

static void draw_again(const struct client* client)
{
    need(write(client->orders, "d", 1) == 1 && client_answer(client) == 1, "limits-draw");
}

static int limits(void)
{
    int manager = connect_as(OK_WINDOW_ROLE_MANAGER, 0);
    const uint32_t desktop = create_desktop(manager, USER, 0);
    need(ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)desktop) == 0, "limits-show");
    pid_t compositor = start_compositor(NULL, desktop);
    struct client one, two, three;
    uint32_t connections = 0, value = 0;
    one = start_client(manager, run_sequence, desktop, &value);
    end_client(&one, 0);
    one = start_client(manager, run_connections, desktop, &connections);
    need(connections > 50, "limits-more-than-50");
    end_client(&one, 0);
    for (int killed = 0; killed < 2; ++killed)
    {
        one = start_client(manager, run_crowd, desktop, &value);
        need(value == PROCESS_WINDOWS, "limits-pid-slots");
        two = start_client(manager, run_remaining, desktop, &value);
        need(value == REMAINING_WINDOWS, "limits-program-slots");
        three = start_client(manager, run_refused, desktop, &value);
        end_client(&three, 0);
        draw_again(&two);
        draw_again(&two);
        end_client(&one, killed);
        draw_again(&two);
        /* All of it came back, and no more. */
        one = start_client(manager, run_crowd, desktop, &value);
        three = start_client(manager, run_refused, desktop, &value);
        end_client(&three, killed);
        draw_again(&two);
        end_client(&one, killed);
        end_client(&two, killed);
    }
    for (int killed = 0; killed < 2; ++killed)
    {
        one = start_client(manager, run_hoard, desktop, &value);
        need(!large_pictures || value == large_pictures, "limits-memory-one");
        large_pictures = value;
        large_height = client_answer(&one);
        two = start_client(manager, run_hoard, desktop, &value);
        /* Protected services can leave less than two full PID shares. */
        need(value && value <= large_pictures && client_answer(&two) == large_height, "limits-memory-two");
        end_client(&one, killed);
        one = start_client(manager, run_hoard, desktop, &value);
        need(value == large_pictures && client_answer(&one) == large_height, "limits-memory-back");
        end_client(&one, killed);
        end_client(&two, killed);
    }
    need(waitpid(compositor, NULL, WNOHANG) == 0, "limits-compositor-lives");
    need(ioctl(manager, OK_WINDOW_IOC_END_DESKTOP, (unsigned long)desktop) == 0, "limits-end-desktop");
    need(kill(compositor, SIGKILL) == 0 && waitpid(compositor, NULL, 0) == compositor, "limits-compositor-exit");
    printf(
        "OK_WINDOW_PROBE limits sequence=%u connections=%u connection=%u process=%u desktop=%u memory=%uKiB exit=0\n",
        SEQUENCE,
        connections,
        OK_WINDOW_MAX_WINDOWS,
        PROCESS_WINDOWS,
        OK_WINDOW_MAX_PROGRAM_WINDOWS,
        large_pictures * (LARGE_WIDTH * large_height * 4u / 1024u)
    );
    return 0;
}
