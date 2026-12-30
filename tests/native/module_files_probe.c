/*
 * Module files gate probe (scripts/test_module_files.py, docs/DRIVER_MODULES.md):
 * a real user process in a booted guest uses the character device of the
 * "files-fixture" module (drivers/test/files_fixture.cpp) end to end.
 *
 * One source, two personalities, like shared_rights_probe.c:
 *   - OK_MODULE_FILES_NATIVE: the native personality with okcrt
 *     (/bin/module-files-native); the native ABI has no epoll, so epoll=n/a;
 *   - otherwise static musl over the Linux personality
 *     (/bin/module-files-musl), which also runs epoll and the threaded phase:
 *     four threads hammer ioctl echo and poll on one descriptor while a fifth
 *     reads with blocking reads that the module's work item wakes.
 *
 * Steps: open the node; ioctl echo with real user copies and a bad pointer
 * (EFAULT); a non-blocking read (EAGAIN); a blocking read woken by the
 * module; poll (and epoll) before and after the module fills the buffer; an
 * anonymous file made by an ioctl, checked with fget, passed by SCM_RIGHTS
 * to a forked child that checks it again; driver-backed mmap when the kernel
 * provides it (else mmap=absent); close everything and check through the
 * module's counters that every file was released exactly once.
 *
 * Signals (ObfuscationKernel module-files.md "Signals", when the module was
 * built with OK_MODULE_FILE_SIGNALS; else signal_read=absent and
 * signal_wait=absent). A forked signaller child watches the module's counters
 * so its signal lands while the caller is inside the call:
 *   - musl: a parked blocking read interrupted by a caught signal (EINTR
 *     without SA_RESTART; with it the read restarts, parks again and gets
 *     the byte the signaller then arms); an in-place interruptible wait for a
 *     completion (EINTR; with SA_RESTART the restarted ioctl gets the
 *     completion); an interruptible mutex lock (EINTR even with SA_RESTART);
 *     SIGTERM killing a child inside the wait;
 *   - native (no caught handlers): SIGTERM killing a child parked in a read
 *     and a child inside the in-place wait; an ignored SIGHUP that does not
 *     end the wait.
 * An in-place wait holds its CPU (nothing preempts kernel code), so the
 * signal for it can only come from another CPU: the wait checks run with
 * `--smp` (the gate passes it when the guest has more than one CPU); with one
 * CPU signal_wait=n/a.
 *
 * Windows (window_steps.h): the kernel's window service on /dev/windows, a
 * module file of the kernel itself, then the seat's keyboard through it: the
 * harness presses the key an OK_MODULE_FILES_INPUT line asks for.
 *
 * Events (event_queue_steps.h): the kernel's event queue on /dev/events.
 *
 * It prints one line:
 *   OK_MODULE_FILES_GATE probe=native|musl open=pass ioctl=pass ... result=pass|fail
 * and, on the first failed check, OK_MODULE_FILES_DETAIL probe=... step=... errno=N.
 */
#define _GNU_SOURCE 1
#include "../../drivers/test/files_fixture.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef OK_MODULE_FILES_NATIVE
#include <ok/socket.h>
#include <ok/syscall.h>
#define PROBE_NAME "native"
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#define PROBE_NAME "musl"
#endif

#define PAGE OK_FILES_FIXTURE_PAGE

/* ---- Result fields ---------------------------------------------------- */

enum field
{
    F_OPEN,
    F_IOCTL,
    F_EFAULT,
    F_READ_EAGAIN,
    F_READ_WAKE,
    F_POLL,
    F_EPOLL,
    F_ANON,
    F_SCM_RIGHTS,
    F_THREADS,
    F_PIO,
    F_ANON_STAT,
    F_SIGNAL_READ,
    F_SIGNAL_WAIT,
    F_MMAP,
    F_WINDOWS,
    F_WINDOW_INPUT,
    F_EVENTS,
    F_CLOSE,
    F_COUNT
};

static const char* const field_names[F_COUNT] = {
    "open",
    "ioctl",
    "efault",
    "read_eagain",
    "read_wake",
    "poll",
    "epoll",
    "anon",
    "scm_rights",
    "threads",
    "pio",
    "anon_stat",
    "signal_read",
    "signal_wait",
    "mmap",
    "windows",
    "window_input",
    "events",
    "close",
};
static const char* field_values[F_COUNT];
static int failed;

/* Output lines are built in memory and written with one write(2), so a
 * line never interleaves with another writer (okcrt has no snprintf). */
struct line
{
    char text[1024];
    size_t used;
};

static void put(struct line* line, const char* text)
{
    while (*text && line->used + 1 < sizeof line->text)
    {
        line->text[line->used++] = *text++;
    }
    line->text[line->used] = 0;
}

static void put_number(struct line* line, long value)
{
    char digits[24];
    unsigned long magnitude = value < 0 ? 0ul - (unsigned long)value : (unsigned long)value;
    int at = (int)sizeof digits - 1;
    digits[at] = 0;
    do
    {
        digits[--at] = (char)('0' + magnitude % 10u);
    } while ((magnitude /= 10u) && at > 1);
    if (value < 0)
    {
        digits[--at] = '-';
    }
    put(line, digits + at);
}

static void put_field(struct line* line, const char* name, long value)
{
    put(line, " ");
    put(line, name);
    put(line, "=");
    put_number(line, value);
}

static void emit(struct line* line)
{
    put(line, "\n");
    size_t done = 0;
    while (done < line->used)
    {
        ssize_t n = write(1, line->text + done, line->used - done);
        if (n <= 0)
        {
            break;
        }
        done += (size_t)n;
    }
}

/* The mmap sub-checks, reported after mmap= when mappings exist. */
#define MAP_CHECKS 20
static const char* map_names[MAP_CHECKS];
static int map_results[MAP_CHECKS];
static int map_count;
static const char* mmap_module;

static void detail(const char* step, long value)
{
    if (failed++ >= 8)
    {
        return; /* Report the first eight failures. */
    }
    int error = errno;
    struct line line = {.used = 0};
    put(&line, "OK_MODULE_FILES_DETAIL probe=" PROBE_NAME " step=");
    put(&line, step);
    put_field(&line, "errno", error);
    put_field(&line, "value", value);
    emit(&line);
}

/* Records a field; a failed check marks the field and the result failed. */
static int expect(enum field which, int ok, const char* step, long value)
{
    if (ok)
    {
        if (!field_values[which])
        {
            field_values[which] = "pass";
        }
        return 1;
    }
    field_values[which] = "fail";
    detail(step, value);
    return 0;
}

/* ---- Personality seams ------------------------------------------------- */

static long fixture_ioctl(int fd, uint32_t request, uintptr_t argument)
{
#ifdef OK_MODULE_FILES_NATIVE
    /* okcrt's ioctl reads no argument for requests it does not know. */
    return ok_syscall_ret(ok_syscall3(OK_SYS_IOCTL, fd, (long)request, (long)argument));
#else
    return ioctl(fd, (int)request, (void*)argument);
#endif
}

static int pair_create(int pair[2])
{
#ifdef OK_MODULE_FILES_NATIVE
    return ok_socketpair(OK_AF_UNIX, OK_SOCK_STREAM, 0, pair);
#else
    return socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
#endif
}

static int send_fd(int socket, int fd)
{
    char byte = 'F';
#ifdef OK_MODULE_FILES_NATIVE
    union
    {
        struct ok_cmsghdr align;
        unsigned char bytes[OK_CMSG_SPACE(sizeof(int))];
    } control;

    memset(&control, 0, sizeof control);
    struct ok_cmsghdr* cmsg = (struct ok_cmsghdr*)control.bytes;
    cmsg->length = OK_CMSG_LEN(sizeof(int));
    cmsg->level = OK_SOL_SOCKET;
    cmsg->type = OK_SCM_RIGHTS;
    memcpy(control.bytes + sizeof *cmsg, &fd, sizeof fd);
    struct ok_iovec vector = {(uintptr_t)&byte, 1};
    struct ok_msghdr header;
    memset(&header, 0, sizeof header);
    header.vectors = (uintptr_t)&vector;
    header.vector_count = 1;
    header.control = (uintptr_t)control.bytes;
    header.control_length = sizeof control.bytes;
    return ok_sendmsg(socket, &header, 0) == 1 ? 0 : -1;
#else
    union
    {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int))];
    } control;

    memset(&control, 0, sizeof control);
    struct iovec vector = {&byte, 1};
    struct msghdr header;
    memset(&header, 0, sizeof header);
    header.msg_iov = &vector;
    header.msg_iovlen = 1;
    header.msg_control = control.bytes;
    header.msg_controllen = sizeof control.bytes;
    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header);
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    memcpy(CMSG_DATA(cmsg), &fd, sizeof fd);
    return sendmsg(socket, &header, 0) == 1 ? 0 : -1;
#endif
}

/* What a failed receive_fd saw (the forked child reports it). */
static long receive_result;
static int receive_errno;

static int receive_fd(int socket)
{
    char byte = 0;
    int fd = -1;
    /* The kernel's UNIX rights receive is immediate: it never parks, so an
     * empty stream is EAGAIN even for a blocking socket (ObfuscationKernel
     * src/sched/unix_rights.inc). Wait until the message is there. */
    struct pollfd ready = {socket, POLLIN, 0};
    if (poll(&ready, 1, 5000) != 1 || !(ready.revents & POLLIN))
    {
        receive_result = -2;
        receive_errno = errno;
        return -1;
    }
#ifdef OK_MODULE_FILES_NATIVE
    union
    {
        struct ok_cmsghdr align;
        unsigned char bytes[OK_CMSG_SPACE(sizeof(int))];
    } control;

    memset(&control, 0, sizeof control);
    struct ok_iovec vector = {(uintptr_t)&byte, 1};
    struct ok_msghdr header;
    memset(&header, 0, sizeof header);
    header.vectors = (uintptr_t)&vector;
    header.vector_count = 1;
    header.control = (uintptr_t)control.bytes;
    header.control_length = sizeof control.bytes;
    receive_result = ok_recvmsg(socket, &header, 0);
    receive_errno = errno;
    if (receive_result != 1)
    {
        return -1;
    }
    if (byte != 'F')
    {
        return -2;
    }
    const struct ok_cmsghdr* cmsg = (const struct ok_cmsghdr*)control.bytes;
    if (header.control_length < OK_CMSG_LEN(sizeof(int)) || cmsg->level != OK_SOL_SOCKET || cmsg->type != OK_SCM_RIGHTS)
    {
        return -3;
    }
    memcpy(&fd, control.bytes + sizeof *cmsg, sizeof fd);
#else
    union
    {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int))];
    } control;

    memset(&control, 0, sizeof control);
    struct iovec vector = {&byte, 1};
    struct msghdr header;
    memset(&header, 0, sizeof header);
    header.msg_iov = &vector;
    header.msg_iovlen = 1;
    header.msg_control = control.bytes;
    header.msg_controllen = sizeof control.bytes;
    receive_result = recvmsg(socket, &header, 0);
    receive_errno = errno;
    if (receive_result != 1)
    {
        return -1;
    }
    if (byte != 'F')
    {
        return -2;
    }
    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header);
    if (!cmsg || cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
    {
        return -3;
    }
    memcpy(&fd, CMSG_DATA(cmsg), sizeof fd);
#endif
    return fd;
}

/* ---- Helpers ----------------------------------------------------------- */

static uint64_t now_ms(void)
{
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value))
    {
        return 0;
    }
    return (uint64_t)value.tv_sec * 1000u + (uint64_t)value.tv_nsec / 1000000u;
}

static void sleep_ms(unsigned ms)
{
    struct timespec value = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};
    nanosleep(&value, NULL);
}

static int counts(int fd, struct ok_files_fixture_counts* out)
{
    memset(out, 0, sizeof *out);
    return fixture_ioctl(fd, OK_FILES_FIXTURE_COUNTS, (uintptr_t)out) == 0 ? 0 : -1;
}

static int echo_once(int fd, uint32_t value, uint32_t want_pid)
{
    struct ok_files_fixture_echo echo;
    memset(&echo, 0, sizeof echo);
    echo.value = value;
    if (fixture_ioctl(fd, OK_FILES_FIXTURE_ECHO, (uintptr_t)&echo) != 0)
    {
        return -1;
    }
#ifdef OK_MODULE_FILES_NATIVE
    const uint32_t personality = 0;
#else
    const uint32_t personality = 1;
#endif
    if (echo.result != value * 3u + 1u || echo.personality != personality || !echo.tid)
    {
        return -2;
    }
    if (want_pid && echo.pid != want_pid)
    {
        return -3;
    }
    return 0;
}

static int readable_now(int fd)
{
    struct pollfd entry = {fd, POLLIN, 0};
    int ready = poll(&entry, 1, 0);
    if (ready < 0)
    {
        return -1;
    }
    return ready == 1 && (entry.revents & POLLIN) ? 1 : 0;
}

/* ---- Steps ------------------------------------------------------------- */

/* The node is a character device; on Linux stat (musl) its major is a
 * dynamic one (254 down to 234), never DRM's 226 or the displays' 240. The
 * native stat reports no device number. */
static long node_major = -1;

static void step_node(int fd)
{
    struct stat st;
    memset(&st, 0, sizeof st);
    expect(F_OPEN, fstat(fd, &st) == 0 && S_ISCHR(st.st_mode), "node-chr", (long)st.st_mode);
#ifndef OK_MODULE_FILES_NATIVE
    node_major = (long)major(st.st_rdev);
    expect(
        F_OPEN,
        node_major >= 234 && node_major <= 254 && node_major != 240 && minor(st.st_rdev) == 0,
        "node-major",
        node_major
    );
#endif
}

static void step_ioctl(int fd)
{
    expect(F_IOCTL, echo_once(fd, 41, (uint32_t)getpid()) == 0, "echo", 41);
    expect(F_IOCTL, echo_once(fd, 0xfffffff0u, (uint32_t)getpid()) == 0, "echo-wrap", 0);
    expect(F_IOCTL, fixture_ioctl(fd, 0x4f4600ffu, 0) == -1 && errno == ENOTTY, "unknown-request", 0);
    /* A pointer into the unmapped first page and one past user space. */
    long bad = fixture_ioctl(fd, OK_FILES_FIXTURE_ECHO, 16);
    expect(F_EFAULT, bad == -1 && errno == EFAULT, "efault-low", bad);
    bad = fixture_ioctl(fd, OK_FILES_FIXTURE_COUNTS, ~(uintptr_t)0 - 8);
    expect(F_EFAULT, bad == -1 && errno == EFAULT, "efault-high", bad);
}

static void step_reads(int fd, int nonblocking)
{
    char byte = 0;
    ssize_t got = read(nonblocking, &byte, 1);
    expect(F_READ_EAGAIN, got == -1 && errno == EAGAIN, "read-eagain", (long)got);
    /* Blocking: nothing is ready, so the kernel parks the reader until the
     * module's work item fills the buffer and calls native_module_file_wake. */
    expect(F_POLL, readable_now(fd) == 0, "poll-before", 0);
    long armed = fixture_ioctl(fd, OK_FILES_FIXTURE_ARM_WAKE, 60);
    expect(F_READ_WAKE, armed == 0, "arm-wake", armed);
    uint64_t start = now_ms();
    got = read(fd, &byte, 1);
    uint64_t waited = now_ms() - start;
    expect(F_READ_WAKE, got == 1 && (uint8_t)byte == OK_FILES_FIXTURE_WAKE_BYTE, "read-wake", (long)got);
    /* The module woke it: the read cannot have returned before the delay. */
    expect(F_READ_WAKE, waited >= 40, "read-wake-early", (long)waited);
    /* Poll: wait for the module's fill, then drain. */
    armed = fixture_ioctl(fd, OK_FILES_FIXTURE_ARM_WAKE, 30);
    expect(F_POLL, armed == 0, "poll-arm", armed);
    struct pollfd entry = {fd, POLLIN, 0};
    int ready = poll(&entry, 1, 5000);
    expect(F_POLL, ready == 1 && (entry.revents & POLLIN), "poll-after", ready);
    expect(F_POLL, readable_now(fd) == 1, "poll-level", 0);
    got = read(nonblocking, &byte, 1);
    expect(F_POLL, got == -1 && errno == EAGAIN, "poll-other-open", (long)got); /* Per-open buffer. */
    got = read(fd, &byte, 1);
    expect(F_POLL, got == 1, "poll-drain", (long)got);
    expect(F_POLL, readable_now(fd) == 0, "poll-drained", 0);
#ifdef OK_MODULE_FILES_NATIVE
    field_values[F_EPOLL] = "n/a"; /* The native ABI has no epoll. */
#else
    int ep = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event event = {.events = EPOLLIN, .data.u32 = 0x0f17u};
    expect(F_EPOLL, ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, fd, &event) == 0, "epoll-add", ep);
    struct epoll_event out[2];
    int n = epoll_wait(ep, out, 2, 0);
    expect(F_EPOLL, n == 0, "epoll-before", n);
    armed = fixture_ioctl(fd, OK_FILES_FIXTURE_ARM_WAKE, 30);
    expect(F_EPOLL, armed == 0, "epoll-arm", armed);
    n = epoll_wait(ep, out, 2, 5000);
    expect(F_EPOLL, n == 1 && (out[0].events & EPOLLIN) && out[0].data.u32 == 0x0f17u, "epoll-after", n);
    got = read(fd, &byte, 1);
    expect(F_EPOLL, got == 1, "epoll-drain", (long)got);
    n = epoll_wait(ep, out, 2, 0);
    expect(F_EPOLL, n == 0, "epoll-drained", n);
    expect(F_EPOLL, close(ep) == 0, "epoll-close", 0);
#endif
}

static void step_anon(int fd, int nonblocking)
{
    long anon = fixture_ioctl(fd, OK_FILES_FIXTURE_MAKE_ANON, 1);
    if (!expect(F_ANON, anon >= 0, "make-anon", anon))
    {
        return;
    }
    expect(F_ANON, (fcntl((int)anon, F_GETFD) & FD_CLOEXEC) != 0, "anon-cloexec", anon);
    long value = fixture_ioctl((int)anon, OK_FILES_FIXTURE_ANON_VALUE, 0);
    expect(F_ANON, value == OK_FILES_FIXTURE_ANON_TOKEN, "anon-value", value);
    expect(F_ANON, fixture_ioctl(fd, OK_FILES_FIXTURE_CHECK_ANON, (uintptr_t)anon) == 1, "check-anon", anon);
    /* Another module file is not the anonymous kind; a socket is no module file. */
    expect(F_ANON, fixture_ioctl(fd, OK_FILES_FIXTURE_CHECK_ANON, (uintptr_t)nonblocking) == 0, "check-device", 0);
    int duplicate = dup((int)anon);
    expect(
        F_ANON,
        duplicate >= 0 && fixture_ioctl(fd, OK_FILES_FIXTURE_CHECK_ANON, (uintptr_t)duplicate) == 1,
        "check-dup",
        duplicate
    );
    if (duplicate >= 0)
    {
        close(duplicate);
    }

    /* SCM_RIGHTS: a forked child receives the anonymous file and checks it
     * with fget through its inherited descriptor of the device. */
    int pair[2];
    if (!expect(F_SCM_RIGHTS, pair_create(pair) == 0, "socketpair", 0))
    {
        close((int)anon);
        return;
    }
    expect(
        F_ANON,
        fixture_ioctl(fd, OK_FILES_FIXTURE_CHECK_ANON, (uintptr_t)pair[0]) == -1 && errno == EBADF,
        "check-socket",
        0
    );
    pid_t child = fork();
    if (child == 0)
    {
        close(pair[0]);
        close((int)anon);
        int received = receive_fd(pair[1]);
        int code = 0;
        if (received < 0)
        {
            /* Exit 10, 14 or 15: no message, a wrong byte, no rights. */
            code = received == -1 ? 10 : received == -2 ? 14 : 15;
            errno = receive_errno;
            detail("child-recvmsg", receive_result);
        }
        else if (fixture_ioctl(fd, OK_FILES_FIXTURE_CHECK_ANON, (uintptr_t)received) != 1)
        {
            code = 11;
        }
        else if (fixture_ioctl(received, OK_FILES_FIXTURE_ANON_VALUE, 0) != OK_FILES_FIXTURE_ANON_TOKEN)
        {
            code = 12;
        }
        else if (echo_once(fd, 7, (uint32_t)getpid()) != 0)
        {
            code = 13; /* The child is the caller now. */
        }
        if (received >= 0)
        {
            close(received);
        }
        close(pair[1]);
        close(fd);
        close(nonblocking);
        _Exit(code);
    }
    close(pair[1]);
    if (!expect(F_SCM_RIGHTS, child > 0, "fork", child))
    {
        close(pair[0]);
        close((int)anon);
        return;
    }
    expect(F_SCM_RIGHTS, send_fd(pair[0], (int)anon) == 0, "sendmsg", 0);
    /* The message holds the file in flight; the parent's descriptor goes now. */
    expect(F_ANON, close((int)anon) == 0, "anon-close", 0);
    int status = 0;
    pid_t reaped = waitpid(child, &status, 0);
    expect(
        F_SCM_RIGHTS,
        reaped == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "child",
        reaped == child ? (long)WEXITSTATUS(status) : -1L
    );
    close(pair[0]);
}

/* ---- mmap (GPU plan row 15) -------------------------------------------- */

static int pattern_matches(const volatile uint8_t* bytes, uint32_t generation, uint32_t first_page, uint32_t pages)
{
    for (uint32_t page = 0; page < pages; ++page)
    {
        for (uint32_t offset = 0; offset < PAGE; ++offset)
        {
            if (bytes[page * PAGE + offset] != ok_files_fixture_pattern(generation, first_page + page, offset))
            {
                return 0;
            }
        }
    }
    return 1;
}

static long peek(int fd, uint32_t page, uint32_t offset)
{
    struct ok_files_fixture_peek request = {page, offset};
    return fixture_ioctl(fd, OK_FILES_FIXTURE_MAP_PEEK, (uintptr_t)&request);
}

#define MAP_CHECK(name, condition, value)                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        int ok_ = (condition);                                                                                         \
        if (map_count < MAP_CHECKS)                                                                                    \
        {                                                                                                              \
            map_names[map_count] = name;                                                                               \
            map_results[map_count++] = ok_;                                                                            \
        }                                                                                                              \
        expect(F_MMAP, ok_, name, (long)(value));                                                                      \
    } while (0)

/* ---- Positioned and vector I/O, lseek, fstat (K2 small items) ---------- */

static int scratch(int fd, struct ok_files_fixture_scratch* out)
{
    memset(out, 0, sizeof *out);
    return fixture_ioctl(fd, OK_FILES_FIXTURE_SCRATCH, (uintptr_t)out) == 0 ? 0 : -1;
}

static void step_pio(int fd)
{
    struct ok_files_fixture_scratch seen;
    /* pwrite: the module's write sees the offset; the stream position stays. */
    ssize_t n = pwrite(fd, "abcd", 4, 1000);
    expect(F_PIO, n == 4, "pwrite", (long)n);
    expect(
        F_PIO,
        scratch(fd, &seen) == 0 && seen.last_write_position == 1000 && !memcmp(seen.data + 8, "abcd", 4),
        "pwrite-position",
        (long)seen.last_write_position
    );
    /* writev: one module write per segment, the position advancing. */
    char x[2] = {'x', 'y'}, z[1] = {'z'};
    struct iovec out[2] = {{x, 2}, {z, 1}};
    n = writev(fd, out, 2);
    expect(F_PIO, n == 3, "writev", (long)n);
    expect(
        F_PIO,
        scratch(fd, &seen) == 0 && !memcmp(seen.data, "xyz", 3) && seen.last_write_position == 2,
        "writev-segments",
        (long)seen.last_write_position
    );
    /* pread: a blocking positioned read parks until the module's wake. */
    char byte = 0;
    expect(F_PIO, fixture_ioctl(fd, OK_FILES_FIXTURE_ARM_WAKE, 20) == 0, "pread-arm", 0);
    n = pread(fd, &byte, 1, 77);
    expect(F_PIO, n == 1 && (uint8_t)byte == OK_FILES_FIXTURE_WAKE_BYTE, "pread", (long)n);
    expect(
        F_PIO,
        scratch(fd, &seen) == 0 && seen.last_read_position == 77,
        "pread-position",
        (long)seen.last_read_position
    );
    /* readv: the first segment parks; the second meets an empty device and
     * the call returns what the first transferred. */
    char a = 0, b = 0;
    struct iovec in[2] = {{&a, 1}, {&b, 1}};
    expect(F_PIO, fixture_ioctl(fd, OK_FILES_FIXTURE_ARM_WAKE, 20) == 0, "readv-arm", 0);
    n = readv(fd, in, 2);
    expect(F_PIO, n == 1 && (uint8_t)a == OK_FILES_FIXTURE_WAKE_BYTE && b == 0, "readv", (long)n);
    /* lseek: noop_llseek, as DRM's. */
    off_t at = lseek(fd, 0, SEEK_CUR);
    expect(F_PIO, at == 0, "lseek", (long)at);
    at = lseek(fd, 5, SEEK_SET);
    expect(F_PIO, at == 0, "lseek-set", (long)at);
    errno = 0;
    at = lseek(fd, 0, 9);
    expect(F_PIO, at == -1 && errno == EINVAL, "lseek-whence", (long)errno);
    /* fstat of an anonymous module file: anon_inode style. */
    long anon = fixture_ioctl(fd, OK_FILES_FIXTURE_MAKE_ANON, 1);
    if (expect(F_ANON_STAT, anon >= 0, "anon-stat-make", anon))
    {
        struct stat st;
        memset(&st, 0, sizeof st);
        const int r = fstat((int)anon, &st);
        expect(
            F_ANON_STAT,
            r == 0 && (st.st_mode & 0170000) == 0 && (st.st_mode & 0777) == 0600,
            "anon-stat-mode",
            (long)st.st_mode
        );
#ifndef OK_MODULE_FILES_NATIVE
        expect(
            F_ANON_STAT,
            st.st_ino == 0x0a110000 && st.st_size == 0 && st.st_uid == 0,
            "anon-stat-ino",
            (long)st.st_ino
        );
#endif
        expect(F_ANON_STAT, close((int)anon) == 0, "anon-stat-close", 0);
    }
}

/* ---- Signals (module-files.md "Signals") ------------------------------- */

/* Waits until the counter at `offset` reaches `at_least` (5 s at most). */
static int wait_count(int fd, size_t offset, uint32_t at_least)
{
    for (unsigned waited = 0; waited < 5000; waited += 2)
    {
        struct ok_files_fixture_counts now;
        if (counts(fd, &now))
        {
            return -1;
        }
        uint32_t value;
        memcpy(&value, (const char*)&now + offset, sizeof value);
        if (value >= at_least)
        {
            return 0;
        }
        sleep_ms(2);
    }
    return -1;
}

#define COUNT_AT(field) offsetof(struct ok_files_fixture_counts, field)

#ifndef OK_MODULE_FILES_NATIVE
/* A forked child that sends `signal` to `target` once the counter at
 * `offset` reaches `at_least`, then, when `then_request` is given, issues it
 * (argument 1) once the counter at `then_offset` reaches `then_at_least`.
 * It exits 0, or 30 when a counter never got there. */
static pid_t signaller(
    int fd,
    size_t offset,
    uint32_t at_least,
    pid_t target,
    int signal,
    size_t then_offset,
    uint32_t then_at_least,
    uint32_t then_request
)
{
    pid_t child = fork();
    if (child)
    {
        return child;
    }
    int code = wait_count(fd, offset, at_least) ? 30 : 0;
    if (!code)
    {
        sleep_ms(10); /* Into the wait proper. */
        if (kill(target, signal))
        {
            code = 31;
        }
    }
    if (!code && then_request)
    {
        if (wait_count(fd, then_offset, then_at_least))
        {
            code = 32;
        }
        else if (fixture_ioctl(fd, then_request, 1))
        {
            code = 33;
        }
    }
    _Exit(code);
}
#endif

static int reaped_with(pid_t child, int exit_code)
{
    int status = 0;
    if (child <= 0 || waitpid(child, &status, 0) != child)
    {
        return 0;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == exit_code;
}

static int killed_by(pid_t child, int signal)
{
    int status = 0;
    if (child <= 0 || waitpid(child, &status, 0) != child)
    {
        return 0;
    }
    return WIFSIGNALED(status) && WTERMSIG(status) == signal;
}

#ifndef OK_MODULE_FILES_NATIVE
static volatile sig_atomic_t handled;

static void on_signal(int number)
{
    (void)number;
    ++handled;
}

static int catch_signal(int number, int restart)
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_signal;
    action.sa_flags = restart ? SA_RESTART : 0;
    sigemptyset(&action.sa_mask);
    handled = 0;
    return sigaction(number, &action, NULL);
}
#endif

static void step_signals(int fd, int smp)
{
    struct ok_files_fixture_counts before, after;
    if (counts(fd, &before) || !before.signals_built)
    {
        field_values[F_SIGNAL_READ] = "absent";
        field_values[F_SIGNAL_WAIT] = "absent";
        return;
    }
    char byte = 0;
#ifndef OK_MODULE_FILES_NATIVE
    const pid_t self = getpid();
    /* A parked read and a caught signal: EINTR. */
    expect(F_SIGNAL_READ, catch_signal(SIGUSR1, 0) == 0, "read-sigaction", 0);
    pid_t child = signaller(fd, COUNT_AT(eagain), before.eagain + 2, self, SIGUSR1, 0, 0, 0);
    errno = 0;
    ssize_t got = read(fd, &byte, 1);
    expect(F_SIGNAL_READ, got == -1 && errno == EINTR && handled == 1, "read-eintr", (long)got);
    expect(F_SIGNAL_READ, reaped_with(child, 0), "read-eintr-signaller", 0);
    /* With SA_RESTART the read restarts, parks again (two more -EAGAIN) and
     * gets the byte the signaller arms then. */
    counts(fd, &before);
    expect(F_SIGNAL_READ, catch_signal(SIGUSR1, 1) == 0, "restart-sigaction", 0);
    child = signaller(
        fd,
        COUNT_AT(eagain),
        before.eagain + 2,
        self,
        SIGUSR1,
        COUNT_AT(eagain),
        before.eagain + 4,
        OK_FILES_FIXTURE_ARM_WAKE
    );
    got = read(fd, &byte, 1);
    counts(fd, &after);
    expect(
        F_SIGNAL_READ,
        got == 1 && (uint8_t)byte == OK_FILES_FIXTURE_WAKE_BYTE && handled == 1,
        "read-restart",
        (long)got
    );
    expect(F_SIGNAL_READ, after.eagain - before.eagain >= 4, "read-restart-parked", after.eagain - before.eagain);
    expect(F_SIGNAL_READ, reaped_with(child, 0), "read-restart-signaller", 0);
    signal(SIGUSR1, SIG_DFL);
    if (!smp)
    {
        field_values[F_SIGNAL_WAIT] = "n/a";
        return;
    }

    /* An in-place wait for a completion: -ERESTARTSYS becomes EINTR. */
    counts(fd, &before);
    expect(F_SIGNAL_WAIT, catch_signal(SIGUSR1, 0) == 0, "wait-sigaction", 0);
    child = signaller(fd, COUNT_AT(waits), before.waits + 1, self, SIGUSR1, 0, 0, 0);
    errno = 0;
    long r = fixture_ioctl(fd, OK_FILES_FIXTURE_WAIT_COMPLETE, 0);
    counts(fd, &after);
    expect(F_SIGNAL_WAIT, r == -1 && errno == EINTR && handled == 1, "wait-eintr", r);
    expect(
        F_SIGNAL_WAIT,
        after.interrupted - before.interrupted == 1,
        "wait-eintr-interrupted",
        after.interrupted - before.interrupted
    );
    expect(F_SIGNAL_WAIT, reaped_with(child, 0), "wait-eintr-signaller", 0);
    /* With SA_RESTART the ioctl restarts and takes the completion the
     * signaller gives once the restarted call waits. */
    counts(fd, &before);
    expect(F_SIGNAL_WAIT, catch_signal(SIGUSR1, 1) == 0, "wait-restart-sigaction", 0);
    child = signaller(
        fd,
        COUNT_AT(waits),
        before.waits + 1,
        self,
        SIGUSR1,
        COUNT_AT(waits),
        before.waits + 2,
        OK_FILES_FIXTURE_ARM_COMPLETE
    );
    r = fixture_ioctl(fd, OK_FILES_FIXTURE_WAIT_COMPLETE, 0);
    counts(fd, &after);
    expect(F_SIGNAL_WAIT, r == 0 && handled == 1, "wait-restart", r);
    expect(
        F_SIGNAL_WAIT,
        after.waits - before.waits == 2 && after.interrupted - before.interrupted == 1,
        "wait-restart-counts",
        after.waits - before.waits
    );
    expect(F_SIGNAL_WAIT, reaped_with(child, 0), "wait-restart-signaller", 0);
    /* An interruptible mutex another context holds: EINTR even with SA_RESTART. */
    counts(fd, &before);
    expect(
        F_SIGNAL_WAIT,
        fixture_ioctl(fd, OK_FILES_FIXTURE_HOLD_MUTEX, 3000) == 0 && wait_count(fd, COUNT_AT(held), 1) == 0,
        "mutex-hold",
        0
    );
    handled = 0;
    child = signaller(fd, COUNT_AT(waits), before.waits + 1, self, SIGUSR1, 0, 0, 0);
    errno = 0;
    r = fixture_ioctl(fd, OK_FILES_FIXTURE_LOCK_MUTEX, 0);
    counts(fd, &after);
    expect(F_SIGNAL_WAIT, r == -1 && errno == EINTR && handled == 1 && after.held == 1, "mutex-eintr", r);
    expect(F_SIGNAL_WAIT, reaped_with(child, 0), "mutex-signaller", 0);
    for (unsigned waited = 0; waited < 6000 && !counts(fd, &after) && after.held; waited += 10)
    {
        sleep_ms(10);
    }
    expect(F_SIGNAL_WAIT, !after.held, "mutex-released", 0);
    signal(SIGUSR1, SIG_DFL);
    counts(fd, &before);
    /* A terminating signal ends a child inside the wait. */
    child = fork();
    if (child == 0)
    {
        _Exit(fixture_ioctl(fd, OK_FILES_FIXTURE_WAIT_COMPLETE, 0) == 0 ? 40 : 41);
    }
    expect(F_SIGNAL_WAIT, wait_count(fd, COUNT_AT(waits), before.waits + 1) == 0, "kill-entered", 0);
    sleep_ms(10);
    expect(F_SIGNAL_WAIT, kill(child, SIGTERM) == 0 && killed_by(child, SIGTERM), "kill-wait", 0);
    counts(fd, &after);
    expect(
        F_SIGNAL_WAIT,
        after.interrupted - before.interrupted == 1,
        "kill-interrupted",
        after.interrupted - before.interrupted
    );
#else
    /* No caught handlers: SIGTERM ends a child parked in a read... */
    pid_t child = fork();
    if (child == 0)
    {
        _Exit(read(fd, &byte, 1) == 1 ? 40 : 41);
    }
    expect(F_SIGNAL_READ, wait_count(fd, COUNT_AT(eagain), before.eagain + 2) == 0, "kill-read-parked", 0);
    sleep_ms(10);
    expect(F_SIGNAL_READ, kill(child, SIGTERM) == 0 && killed_by(child, SIGTERM), "kill-read", 0);
    counts(fd, &after);
    expect(F_SIGNAL_READ, after.reads == before.reads, "kill-read-nothing-read", after.reads - before.reads);
    if (!smp)
    {
        field_values[F_SIGNAL_WAIT] = "n/a";
        return;
    }
    /* ...and one inside the in-place wait, whose wait the exit ends. */
    counts(fd, &before);
    child = fork();
    if (child == 0)
    {
        _Exit(fixture_ioctl(fd, OK_FILES_FIXTURE_WAIT_COMPLETE, 0) == 0 ? 40 : 41);
    }
    expect(F_SIGNAL_WAIT, wait_count(fd, COUNT_AT(waits), before.waits + 1) == 0, "kill-entered", 0);
    sleep_ms(10);
    expect(F_SIGNAL_WAIT, kill(child, SIGTERM) == 0 && killed_by(child, SIGTERM), "kill-wait", 0);
    counts(fd, &after);
    expect(
        F_SIGNAL_WAIT,
        after.interrupted - before.interrupted == 1,
        "kill-interrupted",
        after.interrupted - before.interrupted
    );
    /* An ignored signal does not end the wait: the completion does. */
    counts(fd, &before);
    child = fork();
    if (child == 0)
    {
        if (signal(SIGHUP, SIG_IGN) == SIG_ERR)
        {
            _Exit(42);
        }
        _Exit(fixture_ioctl(fd, OK_FILES_FIXTURE_WAIT_COMPLETE, 0) == 0 ? 0 : 43);
    }
    expect(F_SIGNAL_WAIT, wait_count(fd, COUNT_AT(waits), before.waits + 1) == 0, "ignored-entered", 0);
    sleep_ms(10);
    expect(F_SIGNAL_WAIT, kill(child, SIGHUP) == 0, "ignored-kill", 0);
    sleep_ms(100);
    counts(fd, &after);
    expect(
        F_SIGNAL_WAIT,
        after.interrupted == before.interrupted && after.waiting == 1,
        "ignored-still-waiting",
        after.interrupted - before.interrupted
    );
    expect(
        F_SIGNAL_WAIT,
        fixture_ioctl(fd, OK_FILES_FIXTURE_ARM_COMPLETE, 1) == 0 && reaped_with(child, 0),
        "ignored-completed",
        0
    );
#endif
}

#ifndef OK_MODULE_FILES_NATIVE
/* Threads reading one mapping on several CPUs while the module moves the
 * buffer: after an evict returned, no thread may see an older generation
 * (a translation that survived the zap would show the previous run). Each
 * read snapshots the published generation first; it may see that one or
 * the next (an evict in progress), never an older one. The evicting thread
 * waits until every reader has read under the current generation before it
 * evicts again, so two evictions never pass one read. */
#define MAP_READERS 3
#define MAP_EVICTIONS 24

struct map_reader
{
    pthread_t thread;
    const volatile uint8_t* map;
    unsigned index;
    uint32_t seen; /* the floor of the last completed read */
    unsigned reads;
    unsigned stale;
};

static uint32_t map_published;
static int map_stop;

static void* map_reader_main(void* argument)
{
    struct map_reader* self = argument;
    unsigned cursor = self->index * 977u;
    while (!__atomic_load_n(&map_stop, __ATOMIC_ACQUIRE))
    {
        const uint32_t floor = __atomic_load_n(&map_published, __ATOMIC_ACQUIRE);
        cursor = (cursor + 4099u) % (2u * PAGE);
        const uint8_t value = self->map[cursor];
        const uint32_t page = cursor / PAGE, offset = cursor % PAGE;
        if (value != ok_files_fixture_pattern(floor, page, offset)
            && value != ok_files_fixture_pattern(floor + 1, page, offset))
        {
            ++self->stale;
        }
        ++self->reads;
        __atomic_store_n(&self->seen, floor, __ATOMIC_RELEASE);
    }
    return NULL;
}

/* Returns the generation after the race (the evictions it made). */
static uint32_t map_race(int fd, const volatile uint8_t* map, uint32_t generation)
{
    struct map_reader readers[MAP_READERS];
    unsigned started = 0, stale = 0, reads = 0, bad_evicts = 0;
    __atomic_store_n(&map_published, generation, __ATOMIC_RELEASE);
    __atomic_store_n(&map_stop, 0, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < MAP_READERS; ++i)
    {
        readers[i] = (struct map_reader){.map = map, .index = i, .seen = generation - 1};
        if (pthread_create(&readers[i].thread, NULL, map_reader_main, &readers[i]) == 0)
        {
            ++started;
        }
        else
        {
            break;
        }
    }
    for (unsigned round = 0; round < MAP_EVICTIONS && started == MAP_READERS; ++round)
    {
        for (unsigned i = 0; i < MAP_READERS; ++i)
        {
            while (__atomic_load_n(&readers[i].seen, __ATOMIC_ACQUIRE) != generation)
            {
                sched_yield();
            }
        }
        const long next = fixture_ioctl(fd, OK_FILES_FIXTURE_EVICT, 0);
        if (next != (long)generation + 1)
        {
            ++bad_evicts;
            break;
        }
        generation = (uint32_t)next;
        __atomic_store_n(&map_published, generation, __ATOMIC_RELEASE);
    }
    for (unsigned i = 0; i < MAP_READERS && started == MAP_READERS; ++i)
    {
        while (__atomic_load_n(&readers[i].seen, __ATOMIC_ACQUIRE) != generation)
        {
            sched_yield();
        }
    }
    __atomic_store_n(&map_stop, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < started; ++i)
    {
        pthread_join(readers[i].thread, NULL);
        stale += readers[i].stale;
        reads += readers[i].reads;
    }
    MAP_CHECK(
        "map_threads",
        started == MAP_READERS && !bad_evicts && !stale && reads >= MAP_EVICTIONS,
        stale ? (long)stale : (long)started
    );
    return generation;
}
#endif

static void step_mmap(int fd)
{
    struct ok_files_fixture_counts before, after;
    if (counts(fd, &before))
    {
        expect(F_MMAP, 0, "mmap-counts", 0);
        return;
    }
    /* Start from a freshly written run: an earlier probe's stores stay in
     * the run it left current. ENODEV without the mapping interface. */
    fixture_ioctl(fd, OK_FILES_FIXTURE_EVICT, 0);
    struct ok_files_fixture_map_info info;
    memset(&info, 0, sizeof info);
    long have_info = fixture_ioctl(fd, OK_FILES_FIXTURE_MAP_INFO, (uintptr_t)&info);
    const uintptr_t offset = have_info == 0 ? (uintptr_t)info.offset : OK_FILES_FIXTURE_MAP_OFFSET;
    volatile uint8_t* map = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)offset);
    if (map == MAP_FAILED)
    {
        /* A kernel without driver-backed mappings (or a profile that cannot
         * map a module frame) refuses mmap of a module file with ENODEV. */
        mmap_module = before.mmap_built ? "built" : "absent";
        if (errno == ENODEV)
        {
            field_values[F_MMAP] = "absent";
            return;
        }
        expect(F_MMAP, 0, "mmap", (long)errno);
        return;
    }
    mmap_module = before.mmap_built ? "built" : "absent";
    MAP_CHECK("map_info", have_info == 0 && info.pages == OK_FILES_FIXTURE_MAP_PAGES, have_info);
    uint32_t generation = info.generation;
    MAP_CHECK("map_fault", pattern_matches(map, generation, 0, 2), generation);
    counts(fd, &after);
    MAP_CHECK(
        "map_faults",
        after.faults - before.faults >= 2 && after.mmaps - before.mmaps == 1,
        after.faults - before.faults
    );
    /* A store through the mapping reaches the module's page. */
    map[PAGE + 100] = 0xa5;
    MAP_CHECK("map_write", peek(fd, 1, 100) == 0xa5, peek(fd, 1, 100));
    /* Private (copy-on-write) mappings of module objects are refused. */
    void* private_map = mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE, fd, (off_t)offset);
    MAP_CHECK("map_private", private_map == MAP_FAILED, 0);
    if (private_map != MAP_FAILED)
    {
        munmap(private_map, PAGE);
    }
    /* Evict: the module zaps every translation and rewrites the pattern;
     * the next touch faults again and sees the new pattern. */
    struct ok_files_fixture_counts mid;
    counts(fd, &mid);
    long next = fixture_ioctl(fd, OK_FILES_FIXTURE_EVICT, 0);
    MAP_CHECK("map_evict_call", next == (long)generation + 1, next);
    generation = (uint32_t)next;
    MAP_CHECK("map_evict", pattern_matches(map, generation, 0, 2), generation);
    counts(fd, &after);
    MAP_CHECK("map_refault", after.faults - mid.faults >= 1, after.faults - mid.faults);
#ifndef OK_MODULE_FILES_NATIVE
    generation = map_race(fd, map, generation);
#endif
    /* Fork: the child sees the same pages and its store reaches the parent. */
    counts(fd, &mid);
    pid_t child = fork();
    if (child == 0)
    {
        int code = pattern_matches(map, generation, 0, 2) ? 0 : 20;
        map[50] = 0x3c;
        _Exit(code);
    }
    int status = 0;
    pid_t reaped = child > 0 ? waitpid(child, &status, 0) : -1;
    counts(fd, &after);
    MAP_CHECK(
        "map_fork",
        reaped == child && WIFEXITED(status) && WEXITSTATUS(status) == 0 && map[50] == 0x3c && peek(fd, 0, 50) == 0x3c,
        reaped == child ? WEXITSTATUS(status) : -1
    );
    MAP_CHECK(
        "map_fork_count",
        after.map_opens - mid.map_opens == 1 && after.map_closes - mid.map_closes == 1,
        after.map_closes - mid.map_closes
    );
    /* A mapping of the second page alone: first_page = 1. */
    counts(fd, &mid);
    volatile uint8_t* tail = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, (off_t)(offset + PAGE));
    MAP_CHECK("map_offset", tail != MAP_FAILED && pattern_matches(tail, generation, 1, 1), 0);
    if (tail != MAP_FAILED)
    {
        munmap((void*)tail, PAGE);
    }
    counts(fd, &after);
    MAP_CHECK("map_offset_close", after.map_closes - mid.map_closes == 1, after.map_closes - mid.map_closes);
    /* munmap closes the mapping once. */
    counts(fd, &mid);
    MAP_CHECK("map_munmap_call", munmap((void*)map, 2 * PAGE) == 0, 0);
    counts(fd, &after);
    MAP_CHECK("map_munmap", after.map_closes - mid.map_closes == 1, after.map_closes - mid.map_closes);
    /* A process that exits with a mapping alive closes it at exit. */
    counts(fd, &mid);
    child = fork();
    if (child == 0)
    {
        volatile uint8_t* alive = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, (off_t)offset);
        _Exit(alive != MAP_FAILED && alive[1] == ok_files_fixture_pattern(generation, 0, 1) ? 0 : 21);
    }
    reaped = child > 0 ? waitpid(child, &status, 0) : -1;
    counts(fd, &after);
    MAP_CHECK(
        "map_exit",
        reaped == child && WIFEXITED(status) && WEXITSTATUS(status) == 0 && after.mmaps - mid.mmaps == 1
            && after.map_closes - mid.map_closes == 1,
        after.map_closes - mid.map_closes
    );
}

/* ---- Threads (musl) ----------------------------------------------------- */

#ifndef OK_MODULE_FILES_NATIVE
#define HAMMERS 4
#define HAMMER_ROUNDS 200
#define WAKE_ROUNDS 5

struct hammer
{
    pthread_t thread;
    int fd;
    unsigned index;
    unsigned errors;
};

static void* hammer_main(void* argument)
{
    struct hammer* self = argument;
    for (unsigned round = 0; round < HAMMER_ROUNDS; ++round)
    {
        if (echo_once(self->fd, self->index * 100000u + round, 0) != 0)
        {
            ++self->errors;
        }
        struct pollfd entry = {self->fd, POLLIN | POLLOUT, 0};
        if (poll(&entry, 1, 0) < 1 || !(entry.revents & POLLOUT))
        {
            ++self->errors;
        }
    }
    return NULL;
}

static void* waker_main(void* argument)
{
    struct hammer* self = argument;
    for (unsigned round = 0; round < WAKE_ROUNDS; ++round)
    {
        char byte = 0;
        if (fixture_ioctl(self->fd, OK_FILES_FIXTURE_ARM_WAKE, 20) != 0)
        {
            ++self->errors;
        }
        if (read(self->fd, &byte, 1) != 1 || (uint8_t)byte != OK_FILES_FIXTURE_WAKE_BYTE)
        {
            ++self->errors;
        }
    }
    return NULL;
}

static void step_threads(void)
{
    int fd = open(OK_FILES_FIXTURE_NODE, O_RDWR | O_CLOEXEC);
    if (!expect(F_THREADS, fd >= 0, "threads-open", fd))
    {
        return;
    }
    struct ok_files_fixture_counts before, after;
    expect(F_THREADS, counts(fd, &before) == 0, "threads-counts", 0);
    struct hammer workers[HAMMERS + 1];
    memset(workers, 0, sizeof workers);
    unsigned started = 0;
    for (unsigned i = 0; i <= HAMMERS; ++i)
    {
        workers[i].fd = fd;
        workers[i].index = i + 1;
        if (pthread_create(&workers[i].thread, NULL, i < HAMMERS ? hammer_main : waker_main, &workers[i]) != 0)
        {
            break;
        }
        ++started;
    }
    expect(F_THREADS, started == HAMMERS + 1, "threads-create", started);
    unsigned errors = 0;
    for (unsigned i = 0; i < started; ++i)
    {
        pthread_join(workers[i].thread, NULL);
        errors += workers[i].errors;
    }
    expect(F_THREADS, errors == 0, "threads-errors", errors);
    expect(F_THREADS, counts(fd, &after) == 0, "threads-counts-after", 0);
    if (started == HAMMERS + 1)
    {
        /* Every ioctl reached the module once: echoes, arms and this count. */
        const uint32_t ioctls = after.ioctls - before.ioctls;
        expect(F_THREADS, ioctls == HAMMERS * HAMMER_ROUNDS + WAKE_ROUNDS + 1, "threads-ioctls", ioctls);
        expect(F_THREADS, after.wakes - before.wakes == WAKE_ROUNDS, "threads-wakes", after.wakes - before.wakes);
        expect(F_THREADS, after.reads - before.reads == WAKE_ROUNDS, "threads-reads", after.reads - before.reads);
        expect(
            F_THREADS,
            after.polls - before.polls >= HAMMERS * HAMMER_ROUNDS,
            "threads-polls",
            after.polls - before.polls
        );
    }
    expect(F_THREADS, close(fd) == 0, "threads-close", 0);
}
#endif

/* ---- Main -------------------------------------------------------------- */

#include "event_queue_steps.h"
#include "window_steps.h"

int main(int argc, char** argv)
{
    /* --smp: the guest has more than one CPU (in-place wait signals). */
    const int smp = argc > 1 && !strcmp(argv[1], "--smp");
    int fd = open(OK_FILES_FIXTURE_NODE, O_RDWR);
    if (expect(F_OPEN, fd >= 0, "open", fd))
    {
        struct ok_files_fixture_counts first = {0}, last = {0};
        int nonblocking = open(OK_FILES_FIXTURE_NODE, O_RDWR | O_NONBLOCK);
        expect(F_OPEN, nonblocking >= 0, "open-nonblocking", nonblocking);
        expect(F_OPEN, counts(fd, &first) == 0, "counts", 0);
        step_node(fd);
        step_ioctl(fd);
        if (nonblocking >= 0)
        {
            step_reads(fd, nonblocking);
            step_anon(fd, nonblocking);
        }
        step_pio(fd);
        step_signals(fd, smp);
#ifndef OK_MODULE_FILES_NATIVE
        step_threads();
#else
        field_values[F_THREADS] = "n/a"; /* okcrt has no threads. */
#endif
        step_mmap(fd);
        step_windows();
        step_window_input();
        step_events();
        expect(F_CLOSE, nonblocking < 0 || close(nonblocking) == 0, "close-nonblocking", 0);
        expect(F_CLOSE, close(fd) == 0, "close", 0);
        /* Every file this probe opened or made was released exactly once.
         * A child's descriptors go at its exit, which can trail its reaping
         * by a moment: settle for up to a second. */
        int check = -1;
        unsigned settle = 0;
        for (; settle <= 1000; settle += 10)
        {
            check = open(OK_FILES_FIXTURE_NODE, O_RDWR);
            if (check < 0 || counts(check, &last) != 0)
            {
                break;
            }
            if (last.opens - last.releases == 1 && last.anon_creates == last.anon_releases
                && last.mmaps + last.map_opens == last.map_closes)
            {
                break;
            }
            close(check);
            check = -1;
            sleep_ms(10);
        }
        if (expect(F_CLOSE, check >= 0, "close-check-open", check))
        {
#ifdef OK_MODULE_FILES_NATIVE
            const uint32_t opened = 2; /* fd, nonblocking */
#else
            const uint32_t opened = 3; /* fd, nonblocking, the threads' descriptor */
#endif
            /* `first` counted fd and nonblocking already; `last` counts check. */
            expect(F_CLOSE, last.opens - first.opens == opened - 2 + 1, "close-opens", last.opens - first.opens);
            expect(F_CLOSE, last.releases - first.releases == opened, "close-releases", last.releases - first.releases);
            expect(F_CLOSE, last.opens - last.releases == 1, "close-open-files", last.opens - last.releases);
            /* One anonymous file from step_anon, one from step_pio's fstat. */
            expect(
                F_CLOSE,
                last.anon_creates - first.anon_creates == 2 && last.anon_creates == last.anon_releases,
                "close-anon",
                last.anon_releases - first.anon_releases
            );
            expect(F_CLOSE, last.mmaps + last.map_opens == last.map_closes, "close-maps", last.map_closes);
            expect(F_CLOSE, close(check) == 0, "close-check", 0);
        }
        struct line line = {.used = 0};
        put(&line, "OK_MODULE_FILES_COUNTS probe=" PROBE_NAME);
        const uint32_t* values = &last.opens;
        static const char* const count_names[] = {
            "opens",      "releases",      "anon_creates", "anon_releases", "ioctls",      "reads",  "eagain",
            "polls",      "wakes",         "mmaps",        "map_opens",     "map_closes",  "faults", "evictions",
            "mmap_built", "signals_built", "waits",        "waiting",       "interrupted", "held",
        };
        for (unsigned i = 0; i < sizeof count_names / sizeof count_names[0]; ++i)
        {
            put_field(&line, count_names[i], (long)values[i]);
        }
        put_field(&line, "settle_ms", (long)settle);
        put_field(&line, "major", node_major);
        emit(&line);
    }
    int pass = !failed;
    struct line line = {.used = 0};
    put(&line, "OK_MODULE_FILES_GATE probe=" PROBE_NAME);
    for (int i = 0; i < F_COUNT; ++i)
    {
        const char* value = field_values[i] ? field_values[i] : "fail";
        if (!strcmp(value, "fail"))
        {
            pass = 0;
        }
        put(&line, " ");
        put(&line, field_names[i]);
        put(&line, "=");
        put(&line, value);
        if (i == F_MMAP)
        {
            if (mmap_module)
            {
                put(&line, " mmap_module=");
                put(&line, mmap_module);
            }
            for (int m = 0; m < map_count; ++m)
            {
                put(&line, " ");
                put(&line, map_names[m]);
                put(&line, map_results[m] ? "=pass" : "=fail");
            }
        }
    }
    put(&line, pass ? " result=pass" : " result=fail");
    emit(&line);
    return pass ? 0 : 1;
}
