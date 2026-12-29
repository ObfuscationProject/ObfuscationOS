/* The window of repaint_driver.h, its events, and a program's surroundings. */
#define _GNU_SOURCE
#include "repaint_driver.h"

#include "../../apps/setupd/media.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned repaint_step, repaint_stale;
char repaint_what[256] = "the start";

/* Random numbers and the steps */

static uint64_t state;
static unsigned steps = 1;
static int tracing;

unsigned repaint_random(void)
{
    state = state * 6364136223846793005u + 1442695040888963407u;
    return (unsigned)(state >> 33);
}

int repaint_below(int limit)
{
    return (int)(repaint_random() % (unsigned)limit);
}

void repaint_say(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(repaint_what, sizeof(repaint_what), format, arguments);
    va_end(arguments);
}

static const char* setting(const char* name)
{
    const char* value = getenv(name);
    return value ? value : "";
}

void repaint_start(void)
{
    state = strtoull(setting("REPAINT_SEED"), NULL, 10) * 7919 + 1;
    steps = (unsigned)strtoul(setting("REPAINT_STEPS"), NULL, 10);
    tracing = *setting("REPAINT_TRACE") != 0;
    repaint_random();
}

unsigned repaint_steps(void)
{
    return steps;
}

int repaint_tracing(void)
{
    return tracing;
}

void repaint_end(unsigned frames)
{
    printf("repaint: %u steps, %u frames, %u stale\n", repaint_step, frames, repaint_stale);
    fflush(stdout);
    _exit(repaint_stale != 0);
}

/* The surroundings. A random program is told to delete, move and end things:
 * it reaches files in its working directory only, and no process. */

int __real_open(const char* path, int flags, ...);
DIR* __real_opendir(const char* path);
int __real_unlink(const char* path);
int __real_rmdir(const char* path);
int __real_mkdir(const char* path, mode_t mode);
int __real_rename(const char* from, const char* to);
pid_t __real_fork(void);
ssize_t __real_read(int fd, void* data, size_t size);
ssize_t __real_write(int fd, const void* data, size_t size);
gui_font_data* __real_gui_font_data_load(const char* directory);

/* About and the installer use the image's default fonts. */
gui_font_data* __wrap_gui_font_data_load(const char* directory)
{
    return __real_gui_font_data_load(directory ? directory : setting("REPAINT_SHARE"));
}

/* Only the installer sees a live session, with no setup service. */
uid_t __wrap_geteuid(void)
{
    return 1000;
}

int __wrap_lstat(const char* path, struct stat* st)
{
    if (strcmp(path, SETUP_SESSION))
    {
        errno = ENOENT;
        return -1;
    }
    *st = (struct stat){.st_mode = S_IFREG | 0600};
    return 0;
}

int __wrap_connect(int fd, const struct sockaddr* address, socklen_t length)
{
    errno = ECONNREFUSED;
    return -1;
}

static int below_directory(const char* path, const char* directory)
{
    const size_t length = strlen(directory);
    return length && !strncmp(path, directory, length) && (path[length] == '/' || !path[length]);
}

static int inside(const char* path)
{
    static char here[4096];
    if (!*here && !getcwd(here, sizeof(here)))
    {
        return 0;
    }
    return !strstr(path, "..") && (path[0] != '/' || below_directory(path, here));
}

static int may_read(const char* path)
{
    return inside(path) || (!strstr(path, "..") && below_directory(path, setting("REPAINT_SHARE")));
}

int __wrap_open(const char* path, int flags, ...)
{
#ifdef OK_GUI_SERVER_FRAME
    if (!strcmp(path, "/dev/windows"))
    {
        return repaint_open(flags);
    }
#endif
    va_list arguments;
    va_start(arguments, flags);
    const mode_t mode = flags & O_CREAT ? (mode_t)va_arg(arguments, int) : 0;
    va_end(arguments);
    /* A directory descriptor can now be used to replace a file. */
    const int reads = (flags & (O_ACCMODE | O_CREAT | O_TRUNC | O_DIRECTORY)) == O_RDONLY;
    if (!(reads ? may_read(path) : inside(path)) && strcmp(path, "/dev/null") && !below_directory(path, "/dev/pts"))
    {
        errno = EACCES;
        return -1;
    }
    return __real_open(path, flags, mode);
}

DIR* __wrap_opendir(const char* path)
{
    if (!may_read(path))
    {
        errno = EACCES;
        return NULL;
    }
    return __real_opendir(path);
}

int __wrap_unlink(const char* path)
{
    return inside(path) ? __real_unlink(path) : (errno = EACCES, -1);
}

int __wrap_rmdir(const char* path)
{
    return inside(path) ? __real_rmdir(path) : (errno = EACCES, -1);
}

int __wrap_mkdir(const char* path, mode_t mode)
{
    return inside(path) ? __real_mkdir(path, mode) : (errno = EACCES, -1);
}

int __wrap_rename(const char* from, const char* to)
{
    return inside(from) && inside(to) ? __real_rename(from, to) : (errno = EACCES, -1);
}

int __wrap_kill(pid_t process, int signal)
{
    if (process % 3)
    {
        return 0;
    }
    errno = EPERM;
    return -1;
}

/* A child has ended when its parent goes on, so that a seed repeats. The
 * terminal lives as long as its shell: that one sleeps until the run is over. */
pid_t __wrap_fork(void)
{
    const pid_t child = __real_fork();
    if (!strcmp(setting("REPAINT_WORLD"), "shell"))
    {
        while (!child)
        {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            pause();
        }
        return child;
    }
    siginfo_t ended;
    while (child > 0 && waitid(P_PID, (id_t)child, &ended, WEXITED | WNOWAIT) && errno == EINTR)
    {
    }
    return child;
}

/* Every other program starts, and ends at once. */
int __wrap_execv(const char* path, char* const* arguments)
{
    if (!strcmp(path, "/bin/pkg"))
    {
        assert(!strcmp(arguments[1], "--records") && !strcmp(arguments[2], "catalog"));
        static const char catalog[] =
            "OK_PKG_ITEM kind=system name=base version=1 token=- size=500 download=0 entries=3 summary=- license=-\n"
            "OK_PKG_ITEM kind=current name=demo version=1 token=- size=100 download=0 entries=2 summary=4869 "
            "license=4d4954\n"
            "OK_PKG_ADD command=example\nOK_PKG_END state=complete\n";
        assert(__real_write(1, catalog, sizeof(catalog) - 1) == sizeof(catalog) - 1);
        _exit(0);
    }
    if (repaint_below(2))
    {
        _exit(0);
    }
    errno = ENOENT;
    return -1;
}

/* What a terminal's program prints, instead of a program. */
static int terminal_fd = -1;

static size_t terminal_output(char* data, size_t size)
{
    static const char* const words[] = {
        "a",
        "text ",
        "中文",
        "Å\xcc\x82 ",
        "\x1b[31m",
        "\x1b[0m",
        "\x1b[7m",
        "\x1b[1m",
        "\x1b[4m",
        "\r\n",
        "\r",
        "\t",
        "\b",
        "\x1b[2J",
        "\x1b[K",
        "\x1b[1K",
        "\x1b[J",
        "\x1b[3;7r",
        "\x1b[r",
        "\x1bM",
        "\x1b[?25l",
        "\x1b[?25h",
        "\x1b[?1049h",
        "\x1b[?1049l",
        "\x1b[2L",
        "\x1b[3M",
        "\x1b[4P",
        "\x1b[2@",
        "\x1b[5X",
        "\x1b]2;a title\a",
        "\x1b[S",
        "\x1b[T",
        "g\xcc\xa7\xcc\xa3 ",
        "\xc3\x87|Qj",
        "\xf0\x9f\x98\x80",
        "\x1b[44m",
        "\x1b[48;5;200m",
        "─│┌",
        "\x1b"
        "c",
    };
    size_t used = 0;
    for (int count = 1 + repaint_below(8); count > 0; --count)
    {
        char word[32];
        if (repaint_below(10) < 3)
        {
            snprintf(word, sizeof(word), "\x1b[%d;%dH", 1 + repaint_below(19), 1 + repaint_below(81));
        }
        else
        {
            snprintf(word, sizeof(word), "%s", words[repaint_below(sizeof(words) / sizeof(words[0]))]);
        }
        const size_t length = strlen(word);
        if (used + length > size)
        {
            break;
        }
        memcpy(data + used, word, length);
        used += length;
    }
    return used;
}

ssize_t __wrap_read(int fd, void* data, size_t size)
{
#ifdef OK_GUI_SERVER_FRAME
    if (fd == REPAINT_FD)
    {
        return repaint_read(data, size);
    }
#endif
    return fd >= 0 && fd == terminal_fd ? (ssize_t)terminal_output(data, size) : __real_read(fd, data, size);
}

/* What a compiler that fortifies calls instead. */
ssize_t __wrap___read_chk(int fd, void* data, size_t size, size_t room)
{
    assert(size <= room);
    return __wrap_read(fd, data, size);
}

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    if (fd < 0 || fd != terminal_fd)
    {
        return __real_write(fd, data, size);
    }
    if (repaint_below(8))
    {
        return (ssize_t)size;
    }
    errno = EAGAIN;
    return -1;
}

static void change_log(void)
{
    char path[16];
    struct stat status;
    snprintf(path, sizeof(path), "log%d", repaint_below(3));
    const int choice = repaint_below(10);
    if (stat(path, &status) == 0 && S_ISDIR(status.st_mode))
    {
        __real_rmdir(path);
    }
    else if (choice == 7)
    {
        __real_unlink(path);
    }
    else if (choice == 9)
    {
        __real_unlink(path);
        __real_mkdir(path, 0755);
    }
    else
    {
        FILE* stream = fopen(path, choice < 6 ? "a" : "w");
        assert(stream);
        for (int line = choice == 6 ? 0 : choice == 8 ? 1 : 1 + repaint_below(6); line > 0; --line)
        {
            fprintf(
                stream,
                "%03d %s\n",
                repaint_below(1000),
                repaint_below(5) ? "text"
                                 : "中 e\xcc\x81\xcc\x82 a line that is much wider than the window ever gets, "
                                   "and then some more of it to be cut"
            );
        }
        fclose(stream);
    }
}

static void write_file(const char* path, const char* format, ...)
{
    FILE* stream = fopen(path, "w");
    assert(stream);
    va_list arguments;
    va_start(arguments, format);
    vfprintf(stream, format, arguments);
    va_end(arguments);
    fclose(stream);
}

static void change_processes(void)
{
    enum
    {
        PROCESSES = 60
    };

    static const char* const names[] = {
        "sh",
        "compositor",
        "a b) c",
        "中文",
        "A\xcc\x8a\xcc\x81\xcc\x82\xcc\x83z",
        "kworker/0:1",
        "กู้",
        "g\xcc\xa7\xcc\xa3\xcc\xa3",
        "Å\xcc\x8a",
        "fjQ|",
    };

    static struct
    {
        const char* name; /* NULL: free */
        unsigned long start, ticks, pages;
        char state;
    } table[PROCESSES];

    static unsigned long uptime = 100000, busy = 1000, all = 2000;
    int changes = uptime == 100000 ? 40 : repaint_below(6);
    uptime += 1 + (unsigned long)repaint_below(300);
    all += 100 + (unsigned long)repaint_below(100);
    busy += (unsigned long)repaint_below(100);
    __real_mkdir("proc", 0755);
    write_file("proc/uptime", "%lu.%02lu 5.00\n", uptime / 100, uptime % 100);
    write_file("proc/stat", "cpu %lu 0 0 %lu 0 0 0 0 0 0\ncpu0 1\n", busy, all - busy);
    write_file(
        "proc/meminfo",
        "MemTotal: 1000000 kB\nMemFree: 5 kB\nMemAvailable: %d kB\n",
        500000 + 1000 * repaint_below(3)
    );
    for (; changes > 0; --changes)
    {
        const int index = repaint_below(PROCESSES), choice = repaint_below(6);
        char directory[32], path[48];
        snprintf(directory, sizeof(directory), "proc/%d", index + 1);
        snprintf(path, sizeof(path), "%s/stat", directory);
        if (!table[index].name)
        {
            table[index].name = names[repaint_below(10)];
            table[index].start = uptime;
            table[index].ticks = 0;
            table[index].state = 'S';
            table[index].pages = 10 + (unsigned long)repaint_below(5000);
            __real_mkdir(directory, 0755);
        }
        else if (choice == 0 && index > 2)
        {
            table[index].name = NULL;
            __real_unlink(path);
            __real_rmdir(directory);
            continue;
        }
        else if (choice == 1)
        {
            table[index].state = "RSDZ"[repaint_below(4)];
        }
        else if (choice == 2)
        {
            table[index].ticks += (unsigned long)repaint_below(100);
        }
        else if (choice == 3)
        {
            table[index].pages = 10 + (unsigned long)repaint_below(5000);
        }
        else if (choice == 4)
        {
            table[index].name = names[repaint_below(10)];
        }
        write_file(
            path,
            "%d (%s) %c 1 1 1 0 -1 0 0 0 0 0 %lu 3 0 0 20 0 3 0 %lu 102400 %lu 1 1\n",
            index + 1,
            table[index].name,
            table[index].state,
            table[index].ticks,
            table[index].start,
            table[index].pages
        );
    }
}

static void change_world(void)
{
    if (!strcmp(setting("REPAINT_WORLD"), "logs"))
    {
        change_log();
    }
    else if (!strcmp(setting("REPAINT_WORLD"), "proc"))
    {
        change_processes();
    }
}

/* Drive the shell's PTY independently of the SIGCHLD pipe. */
int repaint_terminal(int fd)
{
    char name[64];
    if (ptsname_r(fd, name, sizeof(name)))
    {
        return 0;
    }
    terminal_fd = fd;
    return 1;
}

#ifdef OK_GUI_SERVER_FRAME
void repaint_world(void)
{
    change_world();
}
#else
/* Watched descriptors */

static struct pollfd watched[16];
static int watched_count;

int repaint_watch(int fd, short events)
{
    assert(watched_count < 16);
    watched[watched_count++] = (struct pollfd){.fd = fd, .events = events};
    repaint_terminal(fd);
    return 0;
}

void repaint_unwatch(int fd)
{
    for (int i = 0; i < watched_count; ++i)
    {
        if (watched[i].fd == fd)
        {
            watched[i] = watched[--watched_count];
            return;
        }
    }
}

void repaint_poll(void (*ready)(void* user, int fd, short revents), void* user)
{
    for (int i = 0; ready && i < watched_count; ++i)
    {
        struct pollfd one = watched[i];
        if (one.fd == terminal_fd)
        {
            one.revents = (short)(repaint_below(3) ? one.events : 0);
        }
        else if (terminal_fd >= 0 || poll(&one, 1, 0) <= 0)
        {
            one.revents = 0;
        }
        if (one.revents)
        {
            ready(user, one.fd, one.revents);
        }
    }
}

/* The picture */

void repaint_window_init(
    struct gui_window* window,
    int width,
    int height,
    const gui_window_handlers* handlers,
    void* user
)
{
    const size_t pixels = (size_t)width * (size_t)height;
    *window = (struct gui_window){.handlers = *handlers, .user = user, .width = width, .height = height};
    window->buffers = malloc(2 * pixels * sizeof(uint32_t));
    window->screen = calloc(pixels, sizeof(uint32_t));
    window->full = calloc(pixels, sizeof(uint32_t));
    assert(window->buffers && window->screen && window->full);
    memset(window->buffers, 0x5a, 2 * pixels * sizeof(uint32_t)); /* never to be seen */
    gui_window_redraw(window);
}

void repaint_window_free(struct gui_window* window)
{
    free(window->buffers);
    free(window->screen);
    free(window->full);
    window->buffers = window->screen = window->full = NULL;
}

static void compare(const struct gui_window* window, const uint32_t* pixels, const char* name)
{
    int count = 0, left = window->width, top = window->height, right = 0, bottom = 0;
    for (int y = 0; y < window->height; ++y)
    {
        for (int x = 0; x < window->width; ++x)
        {
            const size_t at = (size_t)y * (size_t)window->width + (size_t)x;
            if ((pixels[at] ^ window->full[at]) & 0xffffffu)
            {
                ++count;
                left = x < left ? x : left;
                right = x > right ? x : right;
                top = y < top ? y : top;
                bottom = y > bottom ? y : bottom;
            }
        }
    }
    if (count)
    {
        ++repaint_stale;
        printf(
            "step %u: %d stale pixels of the %s in %d,%d-%d,%d of %dx%d after %s\n",
            repaint_step,
            count,
            name,
            left,
            top,
            right,
            bottom,
            window->width,
            window->height,
            repaint_what
        );
    }
}

void repaint_present(struct gui_window* window)
{
    const size_t row = (size_t)window->width, pixels = row * (size_t)window->height;
    gui_canvas canvas;
    if (window->damage.count)
    {
        const int slot = repaint_below(2);
        uint32_t* buffer = window->buffers + (size_t)slot * pixels;
        const gui_damage changed = window->damage;
        window->damage.count = 0;
        gui_canvas_init(&canvas, buffer, window->width, window->height, window->width);
        gui_paint(&canvas, window->age, slot, &changed, window->handlers.draw, window->user);
        /* The compositor copies the damage only. */
        for (int i = 0; i < changed.count; ++i)
        {
            const gui_rect* rect = &changed.rects[i];
            for (int y = rect->y; y < rect->y + rect->height; ++y)
            {
                const size_t at = (size_t)y * row + (size_t)rect->x;
                memcpy(window->screen + at, buffer + at, (size_t)rect->width * sizeof(uint32_t));
            }
        }
        gui_canvas_init(&canvas, window->full, window->width, window->height, window->width);
        window->handlers.draw(window->user, &canvas);
        compare(window, buffer, "buffer");
        ++window->frames;
        if (window->handlers.presented)
        {
            window->handlers.presented(window->user, window->frames, 0);
        }
    }
    else
    {
        gui_canvas_init(&canvas, window->full, window->width, window->height, window->width);
        window->handlers.draw(window->user, &canvas);
    }
    compare(window, window->screen, "screen");
}

/* Events */

static char clip[4096];
static size_t clip_length;

static const char* const texts[] = {
    "a",
    "hello world",
    "中文字",
    "Å\xcc\x81\xcc\x82\xcc\x83y",
    "fj|gQ\xc3\x87",
    "",
    "  \t tab",
    "e\xcc\x81\xcc\xa7",
    "\xf0\x9f\x98\x80!",
    "line one\nline two\n\nx",
};
#define TEXTS ((int)(sizeof(texts) / sizeof(texts[0])))

static void random_key(struct gui_window* window)
{
    static const unsigned codes[] = {
        14, 28, 103, 105, 106, 108, 102, 107, 104, 109, 111, 15,  57, 30, 46, 47, 45,
        44, 21, 31,  24,  16,  17,  18,  19,  20,  22,  23,  25,  2,  3,  4,  12, 13,
        26, 27, 39,  40,  51,  52,  53,  1,   59,  42,  58,  110, 33, 34, 35, 38, 61,
    };
    static const unsigned modifiers[] = {
        GUI_MOD_SHIFT,
        GUI_MOD_SHIFT,
        GUI_MOD_CTRL,
        GUI_MOD_CTRL,
        GUI_MOD_CTRL | GUI_MOD_SHIFT,
    };

    enum
    {
        ESCAPE = 1,
        KEY_Q = 16,
        KEY_A = 30
    };

    unsigned code = codes[repaint_below(sizeof(codes) / sizeof(codes[0]))];
    const int chosen = repaint_below(10);
    unsigned mods = chosen < 5 ? modifiers[chosen] : 0;
    if ((code == KEY_Q && mods & GUI_MOD_CTRL)
        || (code == ESCAPE && (repaint_below(4) || (window->handlers.screenshot && repaint_step < steps / 20))))
    {
        code = KEY_A; /* the run would end, or every popup */
    }
    if (!repaint_below(30))
    {
        mods |= GUI_MOD_CAPS;
    }
    gui_key key;
    gui_key_translate(code, mods, repaint_below(8) != 0, &key);
    repaint_say("key %u with modifiers %u %s", code, mods, key.pressed ? "pressed" : "released");
    window->handlers.key(window->user, &key);
}

/* A place in the window; with the button down also a little outside. */
static void random_place(struct gui_window* window, int margin)
{
    window->x = repaint_below(window->width + 2 * margin) - margin;
    window->y = repaint_below(window->height + 2 * margin) - margin;
}

static void random_button(struct gui_window* window)
{
    static int other_down;
    if (!window->down || repaint_below(3))
    {
        random_place(window, window->down ? 20 : 0);
    }
    if (window->handlers.pointer_motion)
    {
        window->handlers.pointer_motion(window->user, window->x, window->y);
    }
    if (!window->layer && gui_chrome_hit(window->width, window->x, window->y) == GUI_CHROME_CLOSE)
    {
        return;
    }
    if (repaint_below(8))
    {
        window->down = !window->down;
        const int clicks = window->down ? 1 + repaint_below(3) : 0;
        repaint_say("%d clicks at %d,%d", clicks, window->x, window->y);
        window->handlers.pointer_button(window->user, window->x, window->y, 0x110, clicks);
    }
    else
    {
        const uint32_t button = 0x111 + (uint32_t)repaint_below(2);
        other_down = !other_down;
        repaint_say("button 0x%x %s at %d,%d", button, other_down ? "down" : "up", window->x, window->y);
        window->handlers.pointer_button(window->user, window->x, window->y, button, other_down);
    }
}

static void random_text(struct gui_window* window)
{
    gui_text_state current = {0};
    if (!window->handlers.text_state || !window->handlers.text_state(window->user, &current))
    {
        return;
    }
    const char* text = texts[repaint_below(TEXTS - 1)];
    const int commits = repaint_below(2);
    const gui_text_edit edit = {
        .commit = commits ? text : "",
        .commit_length = commits ? strlen(text) : 0,
        .preedit = commits ? "" : text,
        .preedit_length = commits ? 0 : strlen(text),
    };
    repaint_say("the input method %s \"%s\"", commits ? "commits" : "composes", text);
    window->handlers.text_edit(window->user, &edit);
}

static void random_paste(struct gui_window* window)
{
    const int error = repaint_below(6) ? 0 : ENOENT;
    const int own = !error && clip_length && !repaint_below(3);
    const char* text = own ? clip : texts[repaint_below(TEXTS)];
    const size_t length = error ? 0 : own ? clip_length : strlen(text);
    repaint_say("a paste of %zu bytes, error %d", length, error);
    window->handlers.paste(window->user, error ? NULL : text, length, error);
}

static int about;

void repaint_event(struct gui_window* window)
{
    const gui_window_handlers* handlers = &window->handlers;
    const int choice = repaint_below(100);
    repaint_say("nothing");
    /* Navigate About before activating its initially focused Done button. */
    if (about && repaint_step < steps / 20)
    {
        static const unsigned navigation[] = {15, 103, 108, 104, 109};
        gui_key key;
        unsigned code = navigation[repaint_below(5)];
        gui_key_translate(code, 0, 1, &key);
        repaint_say("navigation key %u", code);
        handlers->key(window->user, &key);
    }
    else if (choice == 0 && window->down && handlers->pointer_cancel)
    {
        repaint_say("pointer lost");
        window->down = 0;
        handlers->pointer_cancel(window->user);
    }
    else if (choice < 45 && handlers->key)
    {
        random_key(window);
    }
    else if (choice < 70 && handlers->pointer_button)
    {
        random_button(window);
    }
    else if (choice < 78 && handlers->pointer_motion)
    {
        random_place(window, 20);
        repaint_say("the pointer at %d,%d, button %s", window->x, window->y, window->down ? "down" : "up");
        handlers->pointer_motion(window->user, window->x, window->y);
    }
    else if (choice < 85 && handlers->wheel)
    {
        const int turns = (1 + repaint_below(5)) * (repaint_below(2) ? 1 : -1);
        repaint_say("the wheel by %d", turns);
        handlers->wheel(window->user, repaint_below(window->width), repaint_below(window->height), turns);
    }
    else if (choice < 88 && handlers->focus)
    {
        window->focused = !window->focused;
        repaint_say("the focus %s", window->focused ? "comes" : "goes");
        handlers->focus(window->user, window->focused);
    }
    else if (choice < 92 && handlers->text_edit)
    {
        random_text(window);
    }
    else if (choice < 94 && handlers->paste)
    {
        random_paste(window);
    }
    else if (handlers->timer)
    {
        if (repaint_below(3))
        {
            change_world();
        }
        repaint_say("a tick");
        handlers->timer(window->user);
    }
    if (window->paste)
    {
        window->paste = 0;
        repaint_say("the paste asked for");
        handlers->paste(window->user, clip, clip_length, 0);
    }
}

/* The toolkit's window (gui.h) */

gui_window* gui_window_open(
    const char* title,
    const char* app_id,
    int width,
    int height,
    const gui_window_handlers* handlers,
    void* user
)
{
    static struct gui_window window;
    repaint_window_init(&window, width, height, handlers, user);
    about = !strcmp(app_id, "org.obfuscationos.about");
    return &window;
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    return repaint_watch(fd, events);
}

void gui_window_unwatch(gui_window* window, int fd)
{
    repaint_unwatch(fd);
}

void gui_window_redraw(gui_window* window)
{
    gui_damage_add(&window->damage, window->width, window->height, (gui_rect){0, 0, window->width, window->height});
}

void gui_window_damage(gui_window* window, const gui_damage* changed)
{
    for (int i = 0; i < changed->count; ++i)
    {
        gui_damage_add(&window->damage, window->width, window->height, changed->rects[i]);
    }
}

void gui_window_set_timer(gui_window* window, int interval_ms)
{
}

void gui_window_set_title(gui_window* window, const char* title)
{
}

void gui_window_minimize(gui_window* window)
{
}

void gui_window_quit(gui_window* window, int status)
{
    window->quit = 1;
}

int gui_window_copy(gui_window* window, const char* text, size_t length)
{
    clip_length = length < sizeof(clip) ? length : sizeof(clip);
    memcpy(clip, text, clip_length);
    return 0;
}

void gui_window_paste(gui_window* window)
{
    window->paste = 1;
}

static int clipboard_copy(void* context, const char* text, size_t length)
{
    return gui_window_copy(context, text, length);
}

static void clipboard_paste(void* context)
{
    gui_window_paste(context);
}

gui_clipboard gui_window_clipboard(gui_window* window)
{
    return (gui_clipboard){.copy = clipboard_copy, .paste = clipboard_paste, .context = window};
}

int gui_window_run(gui_window* window)
{
    repaint_start();
    change_world();
    repaint_present(window);
    for (repaint_step = 0; repaint_step < steps && !window->quit && !repaint_stale; ++repaint_step)
    {
        repaint_event(window);
        if (!window->quit)
        {
            repaint_poll(window->handlers.ready, window->user);
            if (terminal_fd >= 0 && window->handlers.timer)
            {
                window->handlers.timer(window->user);
            }
        }
        if (tracing)
        {
            printf("step %u: %s, %d rectangles\n", repaint_step, repaint_what, window->damage.count);
        }
        if (!window->quit && repaint_below(3))
        {
            repaint_present(window);
        }
    }
    repaint_end(window->frames);
}

void gui_window_close(gui_window* window)
{
}
#endif
