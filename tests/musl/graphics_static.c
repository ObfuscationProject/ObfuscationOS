/*
 * A program on /dev/dri of a graphics driver domain, with nothing but the kernel's interface.
 * Without arguments it checks everything once. "load SECONDS" does all but the pictures again and
 * again, so that a desktop keeps the screen, and repeats interrupted calls. "restart" ends the
 * driver under open files and mappings, which only a debug kernel allows.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct version
{
    int number[3];
    size_t name_size;
    char* name;
    size_t date_size;
    char* date;
    size_t text_size;
    char* text;
};

struct dumb
{
    uint32_t height, width, bits, flags, handle, pitch;
    uint64_t size;
};

struct map
{
    uint32_t handle, pad;
    uint64_t offset;
};

struct shared
{
    uint32_t handle, flags;
    int32_t fd;
};

struct sync_make
{
    uint32_t handle, flags;
};

struct sync_wait
{
    uint64_t handles;
    int64_t until;
    uint32_t count, flags, first, pad;
};

struct sync_set
{
    uint64_t handles;
    uint32_t count, pad;
};

struct resources
{
    uint64_t buffers, crtcs, connectors, encoders;
    uint32_t n_buffers, n_crtcs, n_connectors, n_encoders, min_width, max_width, min_height, max_height;
};

struct mode
{
    uint32_t clock;
    uint16_t numbers[10];
    uint32_t refresh, flags, type;
    char name[32];
};

struct connector
{
    uint64_t encoders, modes, properties, values;
    uint32_t n_modes, n_properties, n_encoders, encoder, id, type, type_id, connection, mm_width, mm_height, subpixel,
        pad;
};

struct buffer
{
    uint32_t id, width, height, pitch, bits, depth, handle;
};

struct crtc
{
    uint64_t connectors;
    uint32_t n_connectors, id, buffer, x, y, gamma, valid;
    struct mode mode;
};

struct flip
{
    uint32_t crtc, buffer, flags, reserved;
    uint64_t data;
};

struct event
{
    uint32_t type, length;
    uint64_t data;
    uint32_t seconds, microseconds, sequence, crtc;
};

#define VERSION _IOWR('d', 0x00, struct version)
#define CLOSE _IOW('d', 0x09, struct sync_make)
#define TO_FD _IOWR('d', 0x2d, struct shared)
#define FROM_FD _IOWR('d', 0x2e, struct shared)
#define RESOURCES _IOWR('d', 0xa0, struct resources)
#define SET_CRTC _IOWR('d', 0xa2, struct crtc)
#define CONNECTOR _IOWR('d', 0xa7, struct connector)
#define ADD_BUFFER _IOWR('d', 0xae, struct buffer)
#define DROP_BUFFER _IOWR('d', 0xaf, uint32_t)
#define FLIP _IOWR('d', 0xb0, struct flip)
#define DUMB _IOWR('d', 0xb2, struct dumb)
#define MAP _IOWR('d', 0xb3, struct map)
#define DROP_DUMB _IOWR('d', 0xb4, uint32_t)
#define SYNC_MAKE _IOWR('d', 0xbf, struct sync_make)
#define SYNC_DROP _IOWR('d', 0xc0, struct sync_make)
#define SYNC_WAIT _IOWR('d', 0xc3, struct sync_wait)
#define SYNC_SIGNAL _IOWR('d', 0xc5, struct sync_set)
#define END_DRIVER _IO('L', 'G')

static int checks, card, render;
static const char* step = "start";

static void fail(int line)
{
    printf("GRAPHICS_FAIL step=%s line=%d errno=%d\n", step, line, errno);
    fflush(stdout);
    _exit(1);
}

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
            fail(__LINE__);                                                                                            \
        __atomic_fetch_add(&checks, 1, __ATOMIC_RELAXED);                                                              \
    } while (0)
#define FAILS(call, error) CHECK((call) == -1 && errno == (error))

static int64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ll + t.tv_nsec;
}

static void name_and_errors(int fd)
{
    char name[32] = {0};
    struct version v = {.name_size = sizeof(name) - 1, .name = name};
    struct stat st;

    CHECK(!fstat(fd, &st) && S_ISCHR(st.st_mode) && major(st.st_rdev) == 226);
    CHECK(!ioctl(fd, VERSION, &v) && !strcmp(name, "virtio_gpu") && v.name_size == strlen(name));
    FAILS(ioctl(fd, VERSION, (void*)16), EFAULT);
    v.name = (char*)16;
    v.name_size = 8;
    FAILS(ioctl(fd, VERSION, &v), EFAULT);
    CHECK(ioctl(fd, _IO('d', 0x9f), 0) == -1 && (errno == EINVAL || errno == EACCES || errno == ENOTTY));
    FAILS(ioctl(fd, _IO('x', 1), 0), ENOTTY);
}

/* Under load the kernel may give up a call's copies and end it with EINTR. libdrm repeats such calls. */
static int patient;
static unsigned repeats;

static int request(int fd, unsigned long number, void* argument)
{
    int result;
    while ((result = ioctl(fd, number, argument)) == -1 && errno == EINTR && patient)
    {
        __atomic_fetch_add(&repeats, 1, __ATOMIC_RELAXED);
    }
    return result;
}

static uint32_t* dumb(int fd, struct dumb* d, unsigned width, unsigned height)
{
    struct map m = {0};
    uint32_t* at;

    *d = (struct dumb){.width = width, .height = height, .bits = 32};
    if (request(fd, DUMB, d) || d->size < 4ull * width * height)
    {
        return NULL;
    }
    m.handle = d->handle;
    if (request(fd, MAP, &m))
    {
        return NULL;
    }
    at = mmap(NULL, d->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)m.offset);
    return at == MAP_FAILED ? NULL : at;
}

static void memory(void)
{
    struct dumb d;
    uint32_t *a = dumb(card, &d, 256, 256), *b, *c;
    struct shared share;
    size_t words = d.size / 4;
    int status, other;
    pid_t child;

    CHECK(a);
    for (size_t i = 0; i < words; ++i)
    {
        CHECK(!a[i]);
    }
    for (size_t i = 0; i < words; ++i)
    {
        a[i] = (uint32_t)i * 2654435761u;
    }
    // As a descriptor it has the same memory, for another process and for another file of the card.
    share = (struct shared){.handle = d.handle, .flags = O_CLOEXEC | O_RDWR, .fd = -1};
    CHECK(!request(card, TO_FD, &share) && share.fd > 2 && fcntl(share.fd, F_GETFD) == FD_CLOEXEC);
    CHECK((b = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, share.fd, 0)) != MAP_FAILED);
    CHECK(!memcmp(a, b, d.size));
    child = fork();
    CHECK(child >= 0);
    if (!child)
    {
        a[5] = 55;
        b[6] = 66;
        _exit(a[7] == 7 * 2654435761u ? 9 : 1);
    }
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 9);
    CHECK(b[5] == 55 && a[6] == 66);
    other = share.fd;
    share = (struct shared){.fd = other};
    CHECK(!request(render, FROM_FD, &share) && share.handle);
    CHECK(!request(render, CLOSE, &(struct sync_make){share.handle, 0}));
    share.fd = 0;
    CHECK(request(card, FROM_FD, &share) == -1);
    // The memory lives as long as somebody maps it.
    CHECK(!request(card, DROP_DUMB, &d.handle) && request(card, DROP_DUMB, &d.handle) == -1);
    CHECK(!close(other) && !munmap(a, d.size));
    CHECK(b[words - 1] == (uint32_t)(words - 1) * 2654435761u);
    CHECK(!munmap(b, d.size));
    CHECK((c = dumb(card, &d, 256, 256)) && !c[5] && !c[words - 1]);
    CHECK(!munmap(c, d.size) && !request(card, DROP_DUMB, &d.handle));
}

static uint32_t sync_object(void)
{
    struct sync_make s = {0};
    CHECK(!request(render, SYNC_MAKE, &s) && s.handle);
    return s.handle;
}

/* Waits for a submission that may never come. A signal ends it. */
static int wait_until(uint32_t object, int64_t until)
{
    struct sync_wait w = {.handles = (uintptr_t)&object, .until = until, .count = 1, .flags = 2};
    return ioctl(render, SYNC_WAIT, &w);
}

static int wait_for(uint32_t object, int64_t patience)
{
    const int64_t until = now() + patience;
    int result;
    while ((result = wait_until(object, until)) == -1 && errno == EINTR && patient)
    {
        __atomic_fetch_add(&repeats, 1, __ATOMIC_RELAXED);
    }
    return result;
}

static void* signals(void* object)
{
    uint32_t handle = (uint32_t)(uintptr_t)object;
    struct sync_set s = {.handles = (uintptr_t)&handle, .count = 1};
    usleep(150000);
    CHECK(!request(render, SYNC_SIGNAL, &s));
    return NULL;
}

static void caught(int number)
{
    (void)number;
}

static void alarm_in(int flags)
{
    struct sigaction action = {.sa_handler = caught, .sa_flags = flags};
    sigaction(SIGALRM, &action, NULL);
    alarm(1);
}

static void waits(void)
{
    const uint32_t object = sync_object();
    int64_t start = now();
    pthread_t thread;
    pid_t child;
    int status;

    FAILS(wait_for(object, 60000000), ETIME);
    CHECK(now() - start >= 60000000);
    // Another thread ends the wait, and the processor is free for it meanwhile.
    start = now();
    CHECK(!pthread_create(&thread, NULL, signals, (void*)(uintptr_t)object));
    CHECK(!wait_for(object, 20000000000));
    CHECK(now() - start >= 100000000 && now() - start < 10000000000);
    CHECK(!pthread_join(thread, NULL) && !wait_for(object, 0));
    CHECK(!request(render, SYNC_DROP, &(struct sync_make){object, 0}));

    const uint32_t never = sync_object();
    alarm_in(0);
    start = now();
    CHECK(wait_until(never, start + 20000000000) == -1);
    CHECK((errno == EINTR || errno == ERESTART) && now() - start < 10000000000);
    // The time is a point on the clock, so a restarted wait does not become longer.
    alarm_in(SA_RESTART);
    start = now();
    FAILS(wait_for(never, 2000000000), ETIME);
    CHECK(now() - start < 10000000000);
    child = fork();
    CHECK(child >= 0);
    if (!child)
    {
        wait_for(never, INT64_MAX / 2);
        _exit(1);
    }
    usleep(200000);
    CHECK(!kill(child, SIGKILL) && waitpid(child, &status, 0) == child && WIFSIGNALED(status));
    CHECK(!request(render, SYNC_DROP, &(struct sync_make){never, 0}));
}

static void* works(void* seed)
{
    for (unsigned i = 0; i < 40; ++i)
    {
        struct dumb d;
        uint32_t* at = dumb(card, &d, 64, 64);
        CHECK(at && !at[i]);
        at[i] = (uint32_t)(uintptr_t)seed + i;
        CHECK(at[i] == (uint32_t)(uintptr_t)seed + i);
        CHECK(!munmap(at, d.size) && !request(card, DROP_DUMB, &d.handle));
    }
    return NULL;
}

static void many(void)
{
    pthread_t threads[6];
    pid_t children[3];
    int status;

    for (unsigned i = 0; i < 6; ++i)
    {
        CHECK(!pthread_create(&threads[i], NULL, works, (void*)(uintptr_t)(i * 1000)));
    }
    for (unsigned i = 0; i < 6; ++i)
    {
        CHECK(!pthread_join(threads[i], NULL));
    }
    // Processes that leave everything behind.
    for (unsigned i = 0; i < 3; ++i)
    {
        children[i] = fork();
        CHECK(children[i] >= 0);
        if (!children[i])
        {
            struct dumb d;
            const int own = open("/dev/dri/card0", O_RDWR);
            uint32_t* at = own < 0 ? NULL : dumb(own, &d, 512, 512);
            if (!at)
            {
                _exit(1);
            }
            at[0] = 1;
            _exit(0);
        }
    }
    for (unsigned i = 0; i < 3; ++i)
    {
        CHECK(waitpid(children[i], &status, 0) == children[i] && WIFEXITED(status) && !WEXITSTATUS(status));
    }
}

/* What a display server does: its own picture, then another one with news when it is on the screen. */
static void screen(void)
{
    uint32_t crtc_id = 0, connector_id = 0;
    static struct mode modes[64];
    struct resources r = {0};
    struct connector c = {0};
    struct buffer first, second;
    struct dumb d[2];
    uint32_t* at[2];
    struct pollfd wait = {.fd = card, .events = POLLIN};
    struct event e;

    CHECK(!request(card, RESOURCES, &r) && r.n_crtcs && r.n_connectors);
    r = (struct resources){
        .crtcs = (uintptr_t)&crtc_id,
        .connectors = (uintptr_t)&connector_id,
        .n_crtcs = 1,
        .n_connectors = 1
    };
    CHECK(!request(card, RESOURCES, &r) && crtc_id && connector_id);
    c.id = connector_id;
    CHECK(!request(card, CONNECTOR, &c) && c.connection == 1 && c.n_modes && c.n_modes <= 64);
    c = (struct connector){.id = connector_id, .modes = (uintptr_t)modes, .n_modes = c.n_modes};
    CHECK(!request(card, CONNECTOR, &c) && modes[0].numbers[0] >= 640);
    const unsigned width = modes[0].numbers[0], height = modes[0].numbers[5];
    for (unsigned i = 0; i < 2; ++i)
    {
        CHECK((at[i] = dumb(card, &d[i], width, height)));
        for (unsigned y = 0; y < height; ++y)
        {
            for (unsigned x = 0; x < width; ++x)
            {
                at[i][y * d[i].pitch / 4 + x] = i ? 0xc8402a : 0x161a24;
            }
        }
    }
    first = (struct buffer){0, width, height, d[0].pitch, 32, 24, d[0].handle};
    second = (struct buffer){0, width, height, d[1].pitch, 32, 24, d[1].handle};
    CHECK(!request(card, ADD_BUFFER, &first) && !request(card, ADD_BUFFER, &second));
    struct crtc set = {
        .connectors = (uintptr_t)&connector_id,
        .n_connectors = 1,
        .id = crtc_id,
        .buffer = first.id,
        .valid = 1,
        .mode = modes[0]
    };
    CHECK(!request(card, SET_CRTC, &set));
    CHECK(poll(&wait, 1, 0) == 0);
    CHECK(!fcntl(card, F_SETFL, O_NONBLOCK));
    FAILS(read(card, &e, sizeof(e)), EAGAIN);
    for (unsigned i = 0; i < 300; ++i)
    {
        struct flip f = {.crtc = crtc_id, .buffer = i & 1 ? first.id : second.id, .flags = 1, .data = 1000 + i};
        CHECK(!request(card, FLIP, &f));
        CHECK(poll(&wait, 1, 5000) == 1 && (wait.revents & POLLIN));
        CHECK(read(card, &e, sizeof(e)) == sizeof(e) && e.type == 2 && e.data == 1000 + i && e.crtc == crtc_id);
    }
    CHECK(!fcntl(card, F_SETFL, 0));
    CHECK(!request(card, DROP_BUFFER, &first.id) && !request(card, DROP_BUFFER, &second.id));
    for (unsigned i = 0; i < 2; ++i)
    {
        CHECK(!munmap(at[i], d[i].size) && !request(card, DROP_DUMB, &d[i].handle));
    }
}

/* Waits for a fence that nobody signals. Its end must be an error of the lost driver. */
static void* stuck(void* object)
{
    const int result = wait_for((uint32_t)(uintptr_t)object, 60000000000);
    return (void*)(intptr_t)(result ? errno : 0);
}

static int lost(int error)
{
    return error == EIO || error == ENODEV;
}

static uint32_t pattern(size_t i)
{
    return (uint32_t)i * 2654435761u + 1;
}

static void restart(void)
{
    struct dumb d, other;
    struct map m = {0};
    struct shared share;
    uint32_t *at = dumb(card, &d, 256, 256), *next[8];
    const size_t words = d.size / 4;
    const uint32_t never = sync_object();
    struct pollfd watch = {.fd = card, .events = POLLIN};
    const int old_card = card, old_render = render;
    char byte[64];
    pthread_t sleeper;
    void* error;

    CHECK(at);
    m.handle = d.handle;
    CHECK(!request(card, MAP, &m));
    share = (struct shared){.handle = d.handle, .flags = O_CLOEXEC | O_RDWR, .fd = -1};
    CHECK(!request(card, TO_FD, &share));
    // The pages of the second half are first touched when their driver is gone.
    for (size_t i = 0; i < words / 2; ++i)
    {
        at[i] = pattern(i);
    }
    CHECK(!pthread_create(&sleeper, NULL, stuck, (void*)(uintptr_t)never));
    usleep(200000);

    const int64_t start = now();
    CHECK(!ioctl(card, END_DRIVER, 0));
    CHECK(poll(&watch, 1, 10000) == 1 && (watch.revents & (POLLERR | POLLHUP)));
    CHECK(!pthread_join(sleeper, &error) && lost((int)(intptr_t)error) && now() - start < 10000000000);
    // New files once the next driver is there, and a clear error until then.
    while ((card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC)) < 0)
    {
        CHECK(errno == ENXIO && now() - start < 20000000000);
        usleep(10000);
    }
    CHECK((render = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC)) >= 0);
    printf("GRAPHICS_RESTART ms=%lld\n", (long long)((now() - start) / 1000000));
    fflush(stdout);

    // Old files stay dead, also when the new driver uses their numbers again.
    FAILS(request(old_card, DUMB, &(struct dumb){.width = 64, .height = 64, .bits = 32}), ENODEV);
    FAILS(request(old_render, SYNC_DROP, &(struct sync_make){never, 0}), ENODEV);
    FAILS(read(old_card, byte, sizeof(byte)), ENODEV);
    CHECK(mmap(NULL, d.size, PROT_READ, MAP_SHARED, old_card, (off_t)m.offset) == MAP_FAILED && errno == ENODEV);
    CHECK(mmap(NULL, d.size, PROT_READ, MAP_SHARED, share.fd, 0) == MAP_FAILED && errno == ENODEV);
    CHECK(request(render, FROM_FD, &share) == -1);
    // The old memory is still the program's own. New buffers do not show up in it, nor it in them.
    for (unsigned n = 0; n < 8; ++n)
    {
        CHECK((next[n] = dumb(card, &other, 256, 256)) && other.size == d.size);
        for (size_t i = 0; i < words; i += 16)
        {
            CHECK(!next[n][i]);
            next[n][i] = 0xdeadbeef;
        }
    }
    for (size_t i = 0; i < words; ++i)
    {
        CHECK(at[i] == (i < words / 2 ? pattern(i) : 0));
        at[i] = 0x55aa55aa;
    }
    for (unsigned n = 0; n < 8; ++n)
    {
        for (size_t i = 0; i < words; ++i)
        {
            CHECK(next[n][i] == (i % 16 ? 0 : 0xdeadbeef));
        }
        CHECK(!munmap(next[n], d.size));
    }
    CHECK(!munmap(at, d.size) && !close(share.fd) && !close(old_card) && !close(old_render));
    memory();
    waits();
}

struct step
{
    const char* name;
    void (*run)(void);
};

static void perform(const struct step* one)
{
    const int64_t start = now();
    step = one->name;
    one->run();
    printf("GRAPHICS_STEP %s ms=%lld\n", step, (long long)((now() - start) / 1000000));
    fflush(stdout);
}

int main(int argc, char** argv)
{
    static const struct step steps[] = {{"memory", memory}, {"waits", waits}, {"many", many}, {"screen", screen}};
    static const struct step end = {"restart", restart};

    step = "open";
    CHECK((card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC)) >= 0);
    CHECK((render = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC)) >= 0);
    step = "name";
    name_and_errors(card);
    name_and_errors(render);
    if (argc == 3 && !strcmp(argv[1], "load"))
    {
        const int64_t until = now() + atoll(argv[2]) * 1000000000;
        unsigned rounds = 0;
        patient = 1;
        do
        {
            for (unsigned i = 0; i < 3; ++i)
            {
                step = steps[i].name;
                steps[i].run();
            }
            ++rounds;
        } while (now() < until);
        printf("GRAPHICS_LOAD rounds=%u repeats=%u\n", rounds, __atomic_load_n(&repeats, __ATOMIC_RELAXED));
    }
    else if (argc == 2 && !strcmp(argv[1], "restart"))
    {
        perform(&end);
    }
    else
    {
        for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i)
        {
            perform(&steps[i]);
        }
    }
    step = "close";
    CHECK(!close(card) && !close(render));
    printf("GRAPHICS_PASS checks=%d\n", checks);
    return 0;
}
