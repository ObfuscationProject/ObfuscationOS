/* Disposable /init for scripts/test_write_latency.py. Keep both clocks running
 * across every transition, including a sync shorter than a single frame. */
#define _GNU_SOURCE
#include <ok/uapi/window.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>

enum phase
{
    warm,
    idle,
    bulk,
    barrier,
    small,
    setup,
    slow,
    drain,
    done
};

static const char* names[] = {"warm", "idle", "bulk", "fsync", "small", "setup", "slow", "drain"};

struct gap
{
    unsigned count;
    unsigned long long maximum, when;
};

struct monitor
{
    _Atomic unsigned ready;
    struct gap gaps[done];
};

static struct
{
    _Atomic unsigned phase;
    struct monitor paint, wake;
}* shared;

static void need(int ok, const char* step)
{
    if (!ok)
    {
        printf("WRITE_FAIL step=%s errno=%d\n", step, errno);
        fflush(stdout);
        _exit(1);
    }
}

static unsigned long long now(void)
{
    struct timespec ts;
    need(!clock_gettime(CLOCK_MONOTONIC, &ts), "clock");
    return ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000;
}

static void sample(struct monitor* m)
{
    static unsigned last_phase, samples;
    static unsigned long long last;
    unsigned phase = shared->phase;
    unsigned long long t = now();
    /* Charge a gap straddling a boundary to both intervals. Never discard
     * a stall that kept a worker off CPU for the entire phase. */
    if (last)
    {
        need(t >= last, "backwards");
        for (unsigned i = last_phase; i <= phase && i < done; i++)
        {
            struct gap* g = &m->gaps[i];
            ++g->count;
            if (t - last > g->maximum)
            {
                g->maximum = t - last;
                g->when = last;
            }
        }
    }
    last = t;
    last_phase = phase;
    if (++samples == 12)
    {
        m->ready = 1;
    }
    if (phase == done)
    {
        _exit(0);
    }
}

static int connect_role(unsigned role, unsigned desktop)
{
    int fd = open("/dev/windows", O_RDWR | O_CLOEXEC);
    struct ok_window_connect c =
        {.size = sizeof(c), .version = OK_WINDOW_UAPI_VERSION, .role = role, .desktop = desktop};
    need(fd >= 0 && ioctl(fd, OK_WINDOW_IOC_CONNECT, &c) == 0, "connect");
    return fd;
}

static void paint(unsigned desktop)
{
    need(setuid(1000) == 0, "uid");
    int fd = connect_role(OK_WINDOW_ROLE_PROGRAM, desktop);

    enum
    {
        width = 96,
        height = 64
    };
    struct ok_window_create w = {.size = sizeof(w), .kind = OK_WINDOW_KIND_TOPLEVEL, .width = width, .height = height};
    need(!ioctl(fd, OK_WINDOW_IOC_CREATE_WINDOW, &w), "window");
    unsigned *pixels[2], ids[2], serial = 0;
    for (int i = 0; i < 2; i++)
    {
        struct ok_window_buffer b = {
            .size = sizeof(b),
            .window = w.window,
            .width = width,
            .height = height,
            .format = OK_WINDOW_FORMAT_XRGB8888
        };
        need(!ioctl(fd, OK_WINDOW_IOC_CREATE_BUFFER, &b) && b.pitch == width * 4, "buffer");
        pixels[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.offset);
        need(pixels[i] != MAP_FAILED, "map");
        ids[i] = b.buffer;
    }
    for (unsigned frame = 0;; ++frame)
    {
        unsigned slot = frame % 2;
        for (unsigned i = 0; i < width * height; i++)
        {
            pixels[slot][i] = (frame * 0x315791u) & 0xffffff;
        }
        struct ok_window_present p = {.size = sizeof(p), .window = w.window, .buffer = ids[slot], .serial = serial};
        need(!ioctl(fd, OK_WINDOW_IOC_PRESENT, &p), "present");
        int ack = 0, released = !frame;
        while (!ack || !released)
        {
            struct ok_window_event e;
            need(read(fd, &e, sizeof(e)) == sizeof(e), "frame");
            if (e.type == OK_WINDOW_EVENT_CONFIGURE)
            {
                serial = e.serial;
            }
            if (e.type == OK_WINDOW_EVENT_BUFFER_RELEASED && (unsigned)e.values[0] == ids[1 - slot])
            {
                released = 1;
            }
            if (e.type == OK_WINDOW_EVENT_FRAME)
            {
                sample(&shared->paint);
                ack = 1;
            }
        }
    }
}

static void sleep_tick(void)
{
    const struct timespec tick = {.tv_nsec = 10000000};
    need(!nanosleep(&tick, NULL), "sleep");
}

static unsigned long long started[done + 1], longest[done];

static void begin(enum phase phase)
{
    started[phase] = now();
    shared->phase = phase;
}

static void write_data(int fd, size_t length)
{
    static char data[1024 * 1024];
    static unsigned sequence;
    for (size_t i = 0; i < length; i += 4096)
    {
        data[i] = (char)++sequence;
    }
    unsigned long long start = now();
    size_t sent = 0;
    while (sent < length)
    {
        ssize_t n = write(fd, data + sent, length - sent);
        need(n > 0, "write");
        sent += n;
    }
    unsigned long long elapsed = now() - start;
    unsigned phase = shared->phase;
    if (elapsed > longest[phase])
    {
        longest[phase] = elapsed;
    }
}

static int create(const char* path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    need(fd >= 0, "create");
    return fd;
}

static void bulk_write(const char* path, unsigned kib, enum phase phase)
{
    int fd = create(path);
    begin(phase);
    while (kib)
    {
        unsigned chunk = kib < 1024 ? kib : 1024;
        write_data(fd, chunk * 1024);
        kib -= chunk;
    }
    begin(phase + 1);
    need(!fsync(fd) && !close(fd), "fsync");
}

static void join(pid_t pid)
{
    int status;
    need(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status), "worker");
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    puts("WRITE_START");
    shared = mmap(NULL, sizeof(*shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    need(shared != MAP_FAILED, "shared");
    int manager = connect_role(OK_WINDOW_ROLE_MANAGER, 0);
    struct ok_window_desktop d = {.size = sizeof(d), .uid = 1000};
    need(
        !ioctl(manager, OK_WINDOW_IOC_CREATE_DESKTOP, &d)
            && !ioctl(manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)d.desktop),
        "desktop"
    );
    pid_t compositor = fork();
    if (!compositor)
    {
        char id[16];
        snprintf(id, sizeof(id), "%u", d.desktop);
        mkdir("/run/wayland", 0711);
        execl("/bin/window-compositor", "window-compositor", "--user-desktop", id, "1000", (char*)NULL);
        need(0, "exec");
    }
    need(compositor > 0, "compositor");
    pid_t painter = fork();
    if (!painter)
    {
        paint(d.desktop);
    }
    need(painter > 0, "painter");
    pid_t sleeper = fork();
    if (!sleeper)
    {
        for (;;)
        {
            sleep_tick();
            sample(&shared->wake);
        }
    }
    need(sleeper > 0, "sleeper");
    while (!shared->paint.ready || !shared->wake.ready)
    {
        sleep_tick();
    }
    puts("WRITE_READY");
    begin(idle);
    while (now() - started[idle] < 3000000)
    {
        sleep_tick();
    }
    bulk_write("/bulk", 320 * 1024, bulk);
    begin(small);
    need(!mkdir("/many", 0700), "mkdir");
    for (unsigned i = 0; i < 256; i++)
    {
        char path[48];
        snprintf(path, sizeof(path), "/many/f%u", i);
        int fd = create(path);
        write_data(fd, 4096);
        if (i % 16 == 15)
        {
            need(!fsync(fd), "small-sync");
        }
        need(!close(fd), "small-close");
    }
    begin(setup);
    puts("WRITE_THROTTLE");
    while (now() - started[setup] < 1000000)
    {
        sleep_tick();
    }
    puts("WRITE_SLOW");
    bulk_write("/slow", 64, slow);
    begin(done);
    join(sleeper);
    join(painter);
    for (unsigned i = idle; i < done; i++)
    {
        struct gap a = shared->paint.gaps[i], b = shared->wake.gaps[i];
        printf(
            "WRITE_GAP phase=%s start=%llu us=%llu frames=%u frame_us=%llu frame_at=%llu wakes=%u wake_us=%llu "
            "wake_at=%llu "
            "write_us=%llu\n",
            names[i],
            started[i],
            started[i + 1] - started[i],
            a.count,
            a.maximum,
            a.when,
            b.count,
            b.maximum,
            b.when,
            longest[i]
        );
    }
    puts("WRITE_DONE");
    for (;;)
    {
        pause();
    }
}
