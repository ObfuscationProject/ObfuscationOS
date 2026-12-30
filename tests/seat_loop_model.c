/*
 * The seat handover under a random scheduler (tests/seat_session_model.h).
 *
 * seatd and two seatclients run their real main() as coroutines that stop at
 * every system call, so other processes act between seatd's poll and its
 * reads, or between a look at a process and its last words. The compositor
 * runs one event loop callback at a time. The checks use what a peer or the
 * kernel can see: messages, signals and the lease.
 */
#define _GNU_SOURCE
#include <ok/socket.h>
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../apps/seat/seat_protocol.h"
#include "seat_session_model.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/asan_interface.h>
#else
#define ASAN_UNPOISON_MEMORY_REGION(address, size) ((void)(address), (void)(size))
#endif

enum
{
    PROCESSES = 1024,
    SOCKETS = 32,
    SOCKET_BYTES = 2048,
    PASS_BYTES = 70000, /* more than seatd reads from one client before it looks at the others */
    CONTROLS = 3,
    STEP_MS = 250,
    CALM_MS = 45000,   /* more than a grant, its retirement and the longest backoff */
    STARTUP_MS = 30000 /* PID1's limit without startup progress */
};

/* --- The machine --- */

enum actor
{
    COMPOSITOR,
    NATIVE,
    STUBBORN, /* a seatclient that may ignore DISABLE */
    ACTORS,
};

enum life
{
    RUNNING,
    STOPPED, /* it runs no more, but has not exited */
    ZOMBIE,
    REAPED,
};

/* What a client last said about the last grant it got. */
enum standing
{
    NOTHING,
    ENABLED,
    ACQUIRED,
    FAILED,
    REVOKED,
    RELEASED,
};

struct process
{
    int pid;
    enum life life;
    int doomed;                   /* SIGKILL is on its way: another processor may still run it */
    uint64_t killed_at, progress; /* the last startup progress PID1 heard of */
    int ready;
    int notice;      /* an unread LEASE_REVOKED */
    uint64_t vblank; /* a frame on its way */
    int due;         /* its vblank has come */
    int shown;       /* a frame was shown while it had its present lease */
    int idle;        /* waits in poll with nothing to read */
    uint32_t id;
    enum standing standing;
    uint64_t grant;
    int retiring;               /* that grant has been taken back */
    int confirmed;              /* seatd has read ACQUIRED for it */
    int granted;                /* it has got an ENABLE, and seatd no DISABLED for it */
    int named, barred;          /* a SWITCH asked for that grant; it did and the grant failed */
    uint64_t failed, failed_at; /* the last grant that failed, and when seatd knew */
    size_t flood;               /* bytes of nonsense it goes on sending */
    int wanted, asked;          /* a SWITCH named it: since its last grant, for that grant */
};

struct pipe
{
    char bytes[SOCKET_BYTES];
    size_t size;
    char line[2 * SP_LINE]; /* for the observer below */
    size_t part;
};

struct socket
{
    int open[2]; /* seatd's end, the client's end */
    struct process* owner;
    struct pipe sent[2], consumed;
    size_t stale; /* unread when seatd last took the time */
    size_t taken; /* read since then */
    int finished; /* the client's end is shut down for writing */

    struct
    {
        enum sp_kind kind;
        struct process* target;
        int read;    /* by seatd */
        int live;    /* accepted, and nothing has cancelled or replaced it */
        int won;     /* its target has shown a picture meanwhile */
        int answers; /* what seatd has sent */
    } request;       /* of an administrator */
};

struct task
{
    ucontext_t context;
    char stack[128 * 1024];
};

static struct process processes[PROCESSES], *actors[ACTORS], outsider, administrator;
static struct socket sockets[SOCKETS], *spoken; /* where the line comes from that is looked at */
static int backlog[SOCKETS];
static unsigned process_count, waiting_count, passes;
static struct task seatd_task, native_tasks[ACTORS];
static ucontext_t driver;
static struct task* running;
static struct process *self, *holder;
static struct process* probed;                         /* seatd is about to ask whether this killed process is gone */
static uint64_t time_ms, seatd_ms, generation, frames; /* now, and when seatd last looked */
static uint32_t random_state, model_seed;
static int stalled, calm, collecting;

/* --- What must hold (declared here, told by the machine) --- */

static struct process* sought;        /* the last SWITCH named it and it has not been enabled since */
static struct process* suspended;     /* reported a chord that no SWITCH has answered */
static int report_unread, last_words; /* not read by seatd yet; said after its SIGKILL */
static int collected;                 /* it was reaped when seatd last took the time */
static uint64_t hold_cause;           /* the newest grant when somebody asked for a hold */

static void trace(const char* what, int pid, const char* line, size_t size)
{
    static int on = -1;
    if (on < 0)
    {
        on = getenv("MODEL_TRACE") != NULL;
    }
    if (on)
    {
        printf("%8llu %s pid=%d %.*s%s", (unsigned long long)time_ms, what, pid, (int)size, line, size ? "" : "\n");
    }
}

#define CHECK(condition, what) ((condition) ? (void)0 : violated(what, __LINE__))

static void violated(const char* what, int line)
{
    printf("seat model: %s (line %d, seed %u, time %llu)\n", what, line, model_seed, (unsigned long long)time_ms);
    fflush(stdout);
    abort();
}

uint64_t model_now(void)
{
    return time_ms;
}

uint32_t model_random(uint32_t bound)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % bound;
}

static int connected(const struct process* p)
{
    for (int i = 0; i < SOCKETS; ++i)
    {
        if (sockets[i].owner == p && sockets[i].open[0])
        {
            return 1;
        }
    }
    return 0;
}

static struct process* find_client(uint32_t id)
{
    for (unsigned i = 0; id && i < process_count; ++i)
    {
        if (processes[i].id == id)
        {
            return &processes[i];
        }
    }
    return NULL;
}

/* A client reports: the line is in the socket, read or not. */
static void client_said(struct process* p, const struct sp_message* m)
{
    if (m->kind == SP_OPEN)
    {
        return;
    }
    if (p == &administrator)
    {
        return;
    }
    CHECK(m->grant == p->grant, "a report names another grant");
    if (m->kind == SP_REVOKED)
    {
        CHECK(p->standing == ENABLED || p->standing == ACQUIRED, "a chord is reported without a lease");
        p->standing = REVOKED;
        suspended = p;
        report_unread = 1;
        last_words = p->doomed;
        hold_cause = p->grant;
    }
    else if (m->kind == SP_DISABLED)
    {
        CHECK(holder != p, "DISABLED while it has the lease");
        p->standing = RELEASED;
    }
    else
    {
        CHECK(m->kind != SP_ACQUIRED || p->shown, "ACQUIRED without a picture under the lease");
        p->standing = m->kind == SP_ACQUIRED ? ACQUIRED : FAILED;
    }
}

static uint64_t newest_grant(void);
static uint32_t broker_next_id(void);

/* seatd waits so long for the exit of a process it killed, and no longer. */
static int given_up(const struct process* p)
{
    return p->doomed && seatd_ms - p->killed_at >= 3000;
}

static void excuse_last_words(void)
{
    if (suspended && report_unread && last_words && given_up(suspended) && !collected)
    {
        suspended = NULL;
    }
}

static void forget_switches(void)
{
    for (unsigned i = 0; i < process_count; ++i)
    {
        /* It may have expired before. */
        processes[i].asked |= processes[i].wanted;
        processes[i].wanted = 0;
    }
}

/* The grant failed, as far as seatd can know by now. */
static void grant_failed(struct process* p)
{
    if (p->failed != p->grant)
    {
        p->failed = p->grant;
        p->failed_at = seatd_ms;
        p->barred = p->named;
    }
}

/* Whoever has a grant loses it, except for the client that a SWITCH names. */
static void grants_end(const struct process* target)
{
    for (unsigned i = 0; i < process_count; ++i)
    {
        processes[i].retiring |= &processes[i] != target;
    }
    for (int i = 0; i < SOCKETS; ++i)
    {
        sockets[i].request.live &= sockets[i].request.target == target;
    }
}

static void switch_read(struct process* target)
{
    const int known = target && connected(target);
    if (known)
    {
        target->wanted = 1;
        if (!report_unread && (target != suspended || target->retiring))
        {
            suspended = NULL;
        }
    }
    if (!known || target->doomed || (!target->retiring && (target->confirmed || target->standing == REVOKED)))
    {
        return; /* It is refused and changes nothing. */
    }
    grants_end(target);
    spoken->request.live = 1;
    spoken->request.target = target;
    if (target->granted && !target->retiring)
    {
        target->named = 1;
    }
    else
    {
        sought = target;
    }
}

/* seatd has read a line. */
static void seatd_read(struct process* p, const struct sp_message* m)
{
    const int current = m->grant == p->grant;
    spoken->request.read = 1;
    if (m->kind == SP_OPEN)
    {
        p->id = broker_next_id(); /* A SWITCH in the same pass may name it before OPENED is sent. */
    }
    else if (m->kind == SP_REVOKED && current)
    {
        if (p == suspended)
        {
            report_unread = 0;
            forget_switches();
        }
        p->confirmed = 0;
        sought = NULL;
        for (int i = 0; i < SOCKETS; ++i)
        {
            sockets[i].request.live = 0;
        }
    }
    else if (m->kind == SP_REVOKE)
    {
        hold_cause = newest_grant();
        forget_switches();
        grants_end(NULL);
        sought = NULL;
    }
    else if (m->kind == SP_SWITCH)
    {
        switch_read(find_client((uint32_t)m->id));
    }
    else if (m->kind == SP_ACQUIRE_FAILED && current)
    {
        grant_failed(p);
        p->retiring = 1;
    }
    else if (m->kind == SP_ACQUIRED && current && !p->retiring)
    {
        p->confirmed = 1;
        for (int i = 0; i < SOCKETS; ++i)
        {
            sockets[i].request.won |= sockets[i].request.live && sockets[i].request.target == p;
        }
    }
    else if (m->kind == SP_DISABLED && current)
    {
        p->granted = 0;
    }
}

/* seatd answers an administrator. */
static void seatd_answered(struct process* p, const struct sp_message* m)
{
    (void)p;
    CHECK(++spoken->request.answers == 1, "a request is answered twice");
    CHECK(
        spoken->request.kind != SP_SWITCH || m->kind != SP_OK || spoken->request.won,
        "a SWITCH is confirmed without a picture of its own"
    );
}

/* seatd tells a client. */
static void seatd_said(struct process* p, const struct sp_message* m)
{
    if (m->kind == SP_OPENED || m->kind == SP_ERROR)
    {
        CHECK(m->kind == SP_ERROR || m->id == p->id, "a client is opened under another ID");
        p->id = (uint32_t)m->id;
    }
    if (m->kind == SP_DISABLE)
    {
        if (!p->retiring && !p->confirmed)
        {
            grant_failed(p); /* Nothing else ended it: its time is over. */
        }
        p->retiring = 1;
        p->confirmed = 0;
    }
    if (m->kind != SP_ENABLE)
    {
        return;
    }
    excuse_last_words();
    CHECK(!suspended, "a grant after a chord without a SWITCH");
    for (unsigned i = 0; i < process_count; ++i)
    {
        const struct process* other = &processes[i];
        CHECK(
            other->standing == NOTHING || other->standing == RELEASED || other->life >= ZOMBIE || given_up(other),
            "two clients are enabled"
        );
    }
    p->named = sought == p;
    CHECK(p->named || !p->barred, "a client whose SWITCH failed comes back without one");
    CHECK(p->named || !p->failed || seatd_ms - p->failed_at >= 1000, "a client that failed is asked again at once");
    sought = p->named ? NULL : sought;
    p->barred = 0;
    p->failed = 0;
    p->standing = ENABLED;
    p->grant = m->grant;
    p->granted = 1;
    p->retiring = p->confirmed = 0;
    p->asked = p->wanted;
    p->wanted = 0;
}

static void observe(
    struct pipe* pipe,
    const void* bytes,
    size_t size,
    struct process* p,
    void (*tell)(struct process*, const struct sp_message*),
    const char* what
)
{
    int length;
    CHECK(pipe->part + size <= sizeof(pipe->line), "a message is too long");
    memcpy(pipe->line + pipe->part, bytes, size);
    pipe->part += size;
    while ((length = sp_line(pipe->line, pipe->part)) > 0)
    {
        struct sp_message m;
        trace(what, p->pid, pipe->line, (size_t)length);
        if (!sp_parse(pipe->line, (size_t)length, &m))
        {
            tell(p, &m);
        }
        pipe->part -= (size_t)length;
        memmove(pipe->line, pipe->line + length, pipe->part);
    }
}

/* --- Processes --- */

/* Hand the processor to the scheduler. The compositor is not a coroutine. */
static void pause_here(void)
{
    if (running)
    {
        assert(!swapcontext(&running->context, &driver));
    }
}

static void resume(struct task* task, struct process* p)
{
    struct process* caller = self;
    running = task;
    self = p;
    assert(!swapcontext(&driver, &task->context));
    running = NULL;
    self = caller;
}

static void start_task(struct task* task, void (*entry)(void))
{
    ASAN_UNPOISON_MEMORY_REGION(task->stack, sizeof(task->stack));
    assert(!getcontext(&task->context));
    task->context.uc_stack.ss_sp = task->stack;
    task->context.uc_stack.ss_size = sizeof(task->stack);
    task->context.uc_link = NULL;
    makecontext(&task->context, entry, 0);
}

static void end_process(struct process* p)
{
    trace("exit", p->pid, "", 0);
    p->life = ZOMBIE;
    p->notice = 0;
    if (holder == p)
    {
        holder = NULL;
    }
    for (int i = 0; i < SOCKETS; ++i)
    {
        if (sockets[i].owner == p)
        {
            sockets[i].open[1] = 0;
        }
    }
}

static void stop_process(struct process* p, const char* why)
{
    if (p->life == RUNNING)
    {
        trace(why, p->pid, "", 0);
        p->life = STOPPED;
    }
}

static void pass_time(uint64_t milliseconds)
{
    time_ms += milliseconds;
    for (unsigned i = 0; milliseconds >= 50 && i < process_count; ++i)
    {
        if (processes[i].doomed)
        {
            stop_process(&processes[i], "killed");
        }
    }
}

static int model_kill(int pid, int signal)
{
    struct process* p = &processes[pid - 100];
    probed = !signal && p->doomed && p->life == RUNNING ? p : NULL;
    pause_here();
    if (p->life == REAPED)
    {
        errno = ESRCH;
        return -1;
    }
    if (signal)
    {
        for (int i = 0; i < SOCKETS; ++i)
        {
            CHECK(
                sockets[i].owner != p || !sockets[i].open[0] || !sockets[i].stale,
                "SIGKILL before its report is read"
            );
        }
        CHECK(p->granted, "a client is killed for a grant that it never got");
        trace("sigkill", pid, "", 0);
        p->doomed = 1;
        p->killed_at = seatd_ms;
    }
    return 0;
}

/* --- Sockets --- */

static struct socket* socket_of(int fd, int* end)
{
    *end = fd & 1;
    return fd >= 0 && fd < 2 * SOCKETS && sockets[fd / 2].open[*end] ? &sockets[fd / 2] : NULL;
}

int model_connect(void)
{
    pause_here();
    for (int i = 0; i < SOCKETS; ++i)
    {
        struct socket* s = &sockets[i];
        if (!s->open[0] && !s->open[1])
        {
            *s = (struct socket){.open = {1, 1}, .owner = self};
            backlog[waiting_count++] = i;
            self->standing = NOTHING;
            self->barred = self->confirmed = 0; /* To seatd it is a new client. */
            self->failed = self->id = 0;
            sought = sought == self ? NULL : sought;
            return 2 * i + 1;
        }
    }
    errno = EAGAIN;
    return -1;
}

static int model_accept(void)
{
    int fd = 2 * backlog[0];
    memmove(backlog, backlog + 1, --waiting_count * sizeof(backlog[0]));
    return fd;
}

int model_close(int fd)
{
    int end;
    struct socket* s = socket_of(fd, &end);
    CHECK(s, "a closed socket is closed");
    s->open[end] = 0;
    CHECK(end || !s->open[1] || !s->request.read || !s->request.kind || s->request.answers, "a request gets no answer");
    if (!end && s->owner == suspended)
    {
        excuse_last_words();
    }
    if (end)
    {
        /* The end of the connection is the end of the grant. */
        CHECK(holder != s->owner, "a client hangs up with the lease");
        s->owner->standing = s->owner->standing == NOTHING ? NOTHING : RELEASED;
    }
    return 0;
}

/* A client on another processor that sends as fast as seatd reads. */
static void more_nonsense(struct process* p, struct pipe* pipe)
{
    static const char line[] = "OKSEAT1 DISABLED grant=18446744073709551615\n";
    while (p->flood && p->life == RUNNING && !pipe->part && pipe->size + sizeof(line) < SOCKET_BYTES / 2)
    {
        memcpy(pipe->bytes + pipe->size, line, sizeof(line) - 1);
        pipe->size += sizeof(line) - 1;
        p->flood -= p->flood < sizeof(line) ? p->flood : sizeof(line);
    }
}

static ssize_t model_receive(int fd, void* data, size_t size)
{
    int end;
    pause_here();
    struct socket* s = socket_of(fd, &end);
    CHECK(s, "a read from a closed socket");
    if (running && !calm && !model_random(16))
    {
        errno = model_random(2) ? EINTR : EBUSY; /* The latter when the peer sent more meanwhile. */
        return -1;
    }
    struct pipe* pipe = &s->sent[!end];
    if (!pipe->size)
    {
        errno = EAGAIN;
        return s->open[!end] && (end || !s->finished) ? -1 : 0;
    }
    if (size > pipe->size)
    {
        size = pipe->size;
    }
    if (!calm && !model_random(4))
    {
        size = 1 + model_random((uint32_t)size);
    }
    memcpy(data, pipe->bytes, size);
    pipe->size -= size;
    memmove(pipe->bytes, pipe->bytes + size, pipe->size);
    if (!end)
    {
        s->stale -= size < s->stale ? size : s->stale;
        s->taken += size;
        CHECK(s->taken < PASS_BYTES, "one client keeps seatd reading");
        more_nonsense(s->owner, pipe);
        spoken = s;
        observe(&s->consumed, data, size, s->owner, seatd_read, "seatd<");
    }
    return (ssize_t)size;
}

static ssize_t model_transmit(int fd, const void* data, size_t size)
{
    int end;
    pause_here();
    struct socket* s = socket_of(fd, &end);
    CHECK(s, "a write to a closed socket");
    if (!s->open[!end])
    {
        errno = EPIPE;
        return -1;
    }
    struct pipe* pipe = &s->sent[end];
    if (running && !calm && !model_random(8))
    {
        size = 1 + model_random((uint32_t)size);
    }
    CHECK(pipe->size + size <= sizeof(pipe->bytes), "a socket is full");
    memcpy(pipe->bytes + pipe->size, data, size);
    pipe->size += size;
    spoken = s;
    if (s->request.kind == SP_STATUS && !end)
    {
        s->request.answers = 1; /* Its lines are longer; check_status() reads them. */
    }
    else
    {
        void (*tell)(struct process*, const struct sp_message*) = end               ? client_said
                                                                  : s->request.kind ? seatd_answered
                                                                                    : seatd_said;
        observe(pipe, data, size, s->owner, tell, end ? "client>" : "seatd>");
    }
    return (ssize_t)size;
}

/* --- Devices --- */

int model_readable(int fd)
{
    int end;
    if (fd == MODEL_LISTENER)
    {
        return waiting_count > 0;
    }
    if (fd == MODEL_DISPLAY)
    {
        self->due |= self->vblank && !stalled;
        return holder != self || self->notice || self->due;
    }
    struct socket* s = socket_of(fd, &end);
    CHECK(s, "a poll of a closed socket");
    return s->sent[!end].size || !s->open[!end] || (!end && s->finished);
}

int model_ioctl(int fd, unsigned long request, void* data)
{
    pause_here();
    switch (request)
    {
        case OK_DISPLAY_IOC_GET_INFO:
            ((struct ok_display_info*)data)->mode_count = 1;
            return 0;
        case OK_DISPLAY_IOC_CREATE_BUFFER:
            return 0;
        case OK_DISPLAY_IOC_PRESENT:
        {
            struct ok_display_present* present = data;
            errno = EACCES;
            if (holder != self)
            {
                return -1;
            }
            present->sequence = ++frames;
            self->vblank = present->flags & OK_DISPLAY_PRESENT_EVENT ? frames : 0;
            if (present->flags & OK_DISPLAY_PRESENT_WAIT_VBLANK)
            {
                /* As in the kernel: a sleep, which asks nobody about the lease at its end. */
                do
                {
                    pause_here();
                } while (stalled);
                self->shown = holder == self;
            }
            return 0;
        }
        case OK_SEAT_IOC_ACQUIRE:
            if (holder && holder != self)
            {
                errno = EBUSY;
                return -1;
            }
            /* An unread notice stays in some kernels and goes in others. */
            for (unsigned i = 0; model_seed % 2 && i < process_count; ++i)
            {
                processes[i].notice = 0;
            }
            holder = self;
            self->vblank = self->due = self->shown = 0;
            ((struct ok_seat_lease*)data)->generation = ++generation;
            trace("acquire", self->pid, "", 0);
            return 0;
        default:
            CHECK(fd == MODEL_SEAT && request == OK_SEAT_IOC_RELEASE, "an unknown ioctl");
            errno = EACCES;
            if (holder != self)
            {
                return -1;
            }
            holder = NULL;
            trace("release", self->pid, "", 0);
            return 0;
    }
}

static ssize_t read_display(struct ok_display_event* event)
{
    pause_here();
    if (self->notice)
    {
        self->notice = 0;
        *event = (struct ok_display_event){.type = OK_DISPLAY_EVENT_LEASE_REVOKED};
        return sizeof(*event);
    }
    errno = holder == self ? EAGAIN : EACCES;
    if (holder != self || !self->vblank || (stalled && !self->due))
    {
        CHECK(!running || errno != EAGAIN, "a blocking read of the display");
        return -1;
    }
    *event = (struct ok_display_event){.type = OK_DISPLAY_EVENT_VBLANK, .sequence = self->vblank};
    self->vblank = self->due = 0;
    self->shown = 1;
    return sizeof(*event);
}

ssize_t model_read(int fd, void* data, size_t size)
{
    if (fd == MODEL_DISPLAY)
    {
        assert(size == sizeof(struct ok_display_event));
        return read_display(data);
    }
    return model_receive(fd, data, size);
}

ssize_t model_write(int fd, const void* data, size_t size)
{
    if (fd != MODEL_READY)
    {
        return model_transmit(fd, data, size);
    }
    self->progress = time_ms;
    self->ready = *(const char*)data == 'R';
    return (ssize_t)size;
}

static ssize_t silent(int fd, const void* data, size_t size)
{
    (void)fd;
    (void)data;
    return (ssize_t)size;
}

static int model_clock(struct timespec* now)
{
    now->tv_sec = (time_t)(time_ms / 1000);
    now->tv_nsec = (long)(time_ms % 1000) * 1000000;
    if (running == &seatd_task)
    {
        seatd_ms = time_ms;
        collected = suspended && suspended->life == REAPED;
        for (int i = 0; i < SOCKETS; ++i)
        {
            sockets[i].stale = sockets[i].sent[1].size;
            sockets[i].taken = 0;
        }
    }
    return 0;
}

static int model_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    const uint64_t began = time_ms;
    int ready = 0;
    passes += running == &seatd_task;
    for (;;)
    {
        for (nfds_t i = 0; i < count; ++i)
        {
            fds[i].revents = fds[i].fd >= 0 && model_readable(fds[i].fd) ? POLLIN : 0;
            ready += !!fds[i].revents;
        }
        if (ready || running == &seatd_task)
        {
            break;
        }
        self->idle = 1;
        pause_here();
        self->idle = 0;
        if (timeout >= 0 && time_ms - began >= (uint64_t)timeout)
        {
            break;
        }
    }
    /* From here on the result is history. */
    pause_here();
    return ready;
}

/* --- The programs --- */

#define write silent
#define kill model_kill
#define poll model_poll
#define clock_gettime(clock, now) model_clock(now)
#define ok_recvmsg(fd, message, flags)                                                                                 \
    model_receive(                                                                                                     \
        fd,                                                                                                            \
        (void*)((struct ok_iovec*)(message)->vectors)->base,                                                           \
        ((struct ok_iovec*)(message)->vectors)->length                                                                 \
    )
#define ok_sendmsg(fd, message, flags)                                                                                 \
    model_transmit(                                                                                                    \
        fd,                                                                                                            \
        (const void*)((struct ok_iovec*)(message)->vectors)->base,                                                     \
        ((struct ok_iovec*)(message)->vectors)->length                                                                 \
    )
#define close(fd) model_close(fd)
#define st_clock seat_clock
#define st_socket seat_socket
#define st_listen seat_listen
#define st_listen_at seat_listen_at
#define st_connect seat_connect
#define st_connect_to seat_connect_to
#define st_receive seat_receive
#define st_send seat_send
#define st_peer seat_peer
#define st_send_all seat_send_all
#define st_read_line seat_read_line
#define st_send_message seat_send_message
#include "../apps/seat/seat_transport.c"
#undef st_listen
#undef st_connect
#undef st_peer
#define st_listen() MODEL_LISTENER
#define st_connect() model_connect()

static int st_peer(int fd, struct ok_ucred* peer)
{
    *peer = (struct ok_ucred){.pid = (uint32_t)sockets[fd / 2].owner->pid};
    return 0;
}

#define ok_accept4(fd, ...) ((void)(fd), model_accept())
#define geteuid() 0
#define getegid() 0
#define main seatd_main
#include "../apps/seatd/main.c"
#undef main

#define open(path, flags) (strcmp(path, "/dev/seat0") ? MODEL_DISPLAY : MODEL_SEAT)
#define mmap(...) NULL
#define ioctl(fd, request, data) model_ioctl(fd, request, (void*)(uintptr_t)(data))
#define read model_read
#define main seatclient_main
#include "../apps/seatclient/main.c"
#undef main
#undef close

static uint64_t newest_grant(void)
{
    return broker.next_grant;
}

static uint32_t broker_next_id(void)
{
    return broker.next_id + 1;
}

static void seatd_entry(void)
{
    seatd_main(1, NULL, NULL);
    violated("seatd ended", __LINE__);
}

static void native_entry(void)
{
    char* arguments[] = {"seatclient", "native", "008080", "--ignore-disable", NULL};
    seatclient_main(self == actors[STUBBORN] && self->pid % 2 ? 4 : 3, arguments);
    end_process(self);
    pause_here();
    assert(0);
}

/* --- The administrator --- */

static int control = -1, others[CONTROLS]; /* the one whose answer is read, and more at the same time */
static char reply[SOCKET_BYTES];
static size_t reply_size;

static void control_close(int* fd)
{
    if (*fd >= 0)
    {
        model_close(*fd);
        *fd = -1;
    }
}

static void control_send(int* fd, enum sp_kind kind, uint32_t id)
{
    char line[SP_LINE + 1];
    size_t size = sp_encode(&(struct sp_message){.kind = kind, .id = id}, line, sizeof(line));
    control_close(fd);
    self = &administrator;
    *fd = model_connect();
    if (*fd >= 0)
    {
        sockets[*fd / 2].request.kind = kind;
        assert(model_transmit(*fd, line, size) == (ssize_t)size);
        sockets[*fd / 2].finished = !model_random(4);
    }
    self = NULL;
}

/* After a long quiet time nobody is still waiting. */
static void check_others(void)
{
    for (int i = 0; i < CONTROLS; ++i)
    {
        const struct socket* s = &sockets[others[i] / 2];
        CHECK(others[i] < 0 || s->request.answers || !s->open[0], "a control peer waits for ever");
        control_close(&others[i]);
    }
}

/* --- The scheduler --- */

static struct process* spawn(enum actor actor)
{
    struct process* p = actors[actor];
    /* PID1 collects the old compositor before it starts another. */
    if (process_count == PROCESSES || (p && p->life < (actor == COMPOSITOR ? REAPED : ZOMBIE)))
    {
        return NULL;
    }
    p = &processes[process_count];
    *p = (struct process){.pid = 100 + (int)process_count++, .progress = time_ms};
    actors[actor] = p;
    trace("start", p->pid, "", 0);
    if (actor == COMPOSITOR)
    {
        self = p;
        model_compositor_start();
        self = NULL;
    }
    else
    {
        start_task(&native_tasks[actor], native_entry);
    }
    return p;
}

/* What a client that has nothing left to do must know. */
static void check_client(const struct process* p)
{
    if (p->life == RUNNING && p->idle && p->standing != NOTHING)
    {
        CHECK(
            (holder == p) == (p->standing == ENABLED || p->standing == ACQUIRED),
            holder == p ? "a client forgot its lease" : "a client did not report its lost lease"
        );
    }
}

static int run_actor(enum actor actor)
{
    struct process* p = actors[actor];
    if (!p || p->life != RUNNING)
    {
        return 0;
    }
    if (actor == COMPOSITOR)
    {
        self = p;
        p->idle = !model_compositor_step();
        self = NULL;
    }
    else
    {
        resume(&native_tasks[actor], p);
    }
    check_client(p);
    return !p->idle;
}

static void chord(void)
{
    if (holder)
    {
        trace("chord", holder->pid, "", 0);
        holder->notice = 1;
        holder = NULL;
    }
}

static struct process* any_process(void)
{
    return process_count ? &processes[process_count - 1 - model_random(process_count < 8 ? process_count : 8)] : NULL;
}

/* The narrowest race of all: a last report, the exit and its collection fall
 * between seatd's last look at the socket and its question. */
static void last_moment(void)
{
    struct process* p = probed;
    probed = NULL;
    if (!p || p->life != RUNNING || model_random(4))
    {
        return;
    }
    if (holder == p)
    {
        chord();
    }
    for (int actor = 0; actor < ACTORS; ++actor)
    {
        for (int steps = 8; actors[actor] == p && steps; --steps)
        {
            run_actor((enum actor)actor);
        }
    }
    end_process(p);
    trace("reaped", p->pid, "", 0);
    p->life = REAPED;
}

static void random_event(void)
{
    static const unsigned waits[] = {1, 20, 50, 400, 1000, 2000, 3000, 6000};
    struct process* p = any_process();
    switch (model_random(64))
    {
        case 0:
        case 1:
        case 2:
            pass_time(waits[model_random(sizeof(waits) / sizeof(waits[0]))]);
            break;
        case 3:
            chord();
            break;
        case 4:
            holder = holder == &outsider ? NULL : holder ? holder : &outsider;
            break;
        case 5:
            stalled = !stalled;
            break;
        case 6:
        case 7:
            spawn((enum actor)model_random(ACTORS));
            break;
        case 8:
            if (p && !model_random(3))
            {
                stop_process(p, "crash");
            }
            break;
        case 9:
        case 10:
            if (p && (p->life == STOPPED || (p->life == RUNNING && p->doomed)))
            {
                end_process(p);
            }
            break;
        case 11:
        case 12:
            if (p && p->life == ZOMBIE)
            {
                trace("reaped", p->pid, "", 0);
                p->life = REAPED;
            }
            break;
        case 13:
            control_send(
                &others[model_random(CONTROLS)],
                model_random(4) ? SP_SWITCH : SP_REVOKE,
                p && p->id ? p->id : 1
            );
            break;
        case 14:
            control_close(&others[model_random(CONTROLS)]);
            break;
        case 15:
            model_no_source = !model_random(4);
            if (p && !model_random(16))
            {
                p->flood = 2 * PASS_BYTES;
            }
            break;
        case 16:
        case 17:
        case 18:
        case 19:
        case 20:
        case 21:
        case 22:
        case 23:
        case 24:
        case 25:
        case 26:
        case 27:
        case 28:
        case 29:
        case 30:
        case 31:
            run_actor((enum actor)model_random(ACTORS));
            break;
        default:
            resume(&seatd_task, NULL);
            last_moment();
            break;
    }
}

/* Everybody runs until nobody has anything to do. */
static void settle_all(void)
{
    for (unsigned i = 0; i < process_count; ++i)
    {
        struct process* p = &processes[i];
        if (p->life == STOPPED || (p->life == RUNNING && p->doomed))
        {
            end_process(p);
        }
        if (p->life == ZOMBIE && collecting)
        {
            p->life = REAPED;
        }
    }
    for (int round = 0; round < 4; ++round)
    {
        unsigned pass = passes;
        while (passes < pass + 2)
        {
            resume(&seatd_task, NULL);
        }
        for (int actor = 0; actor < ACTORS; ++actor)
        {
            int budget = 1000;
            while (run_actor((enum actor)actor))
            {
                CHECK(--budget, "a client spins");
            }
        }
    }
}

static const char* ask(enum sp_kind kind, uint32_t id)
{
    control_send(&control, kind, id);
    reply_size = 0;
    for (int i = 0; i < 40; ++i)
    {
        ssize_t count;
        settle_all();
        while (control >= 0
               && (count = model_receive(control, reply + reply_size, sizeof(reply) - 1 - reply_size)) >= 0)
        {
            reply_size += (size_t)count;
            if (!count)
            {
                control_close(&control);
            }
        }
        reply[reply_size] = 0;
        if (control < 0)
        {
            trace("reply", administrator.pid, reply, reply_size);
            return reply;
        }
        pass_time(STEP_MS);
    }
    violated("a control request gets no answer", __LINE__);
    return NULL;
}

static uint32_t check_status(void)
{
    unsigned active = 0, clients = 0, entitled = 0;
    const char* line = ask(SP_STATUS, 0);
    CHECK(sscanf(line, "OKSEAT1 STATUS active=%u ", &active) == 1, "STATUS is refused");
    while ((line = strstr(line, "CLIENT ")) != NULL)
    {
        unsigned id, error;
        CHECK(sscanf(line, "CLIENT id=%u %*s %*s %*s %*s %*s error=%u", &id, &error) == 2, "a malformed STATUS");
        const struct process* p = find_client(id);
        CHECK(p, "seatd keeps an unknown client");
        entitled += !((p->asked || p->wanted) && error);
        ++clients;
        ++line;
    }
    CHECK(!holder || (active == holder->id && holder->standing == ACQUIRED), "seatd does not know who holds the lease");
    CHECK(!active || (holder && holder->id == active), "seatd names an owner without a lease");
    CHECK(active || broker.hold || !entitled, "the seat stays vacant beside a client that may have it");
    CHECK(!broker.hold || (!active && hold_cause == newest_grant()), "a hold that nobody asked for");
    for (int i = 0; i < SOCKETS; ++i)
    {
        CHECK(!sockets[i].open[0] || sockets[i].open[1], "seatd keeps a dead connection");
    }
    return active;
}

static void check_switch(struct process* p)
{
    const int shown = holder == p && p->standing == ACQUIRED;
    const char* answer = ask(SP_SWITCH, p->id);
    if (strcmp(answer, shown ? "OKSEAT1 ERROR code=already-active\n" : "OKSEAT1 OK\n"))
    {
        /* Only a client under the chord needs its grant retired first. */
        CHECK(broker.hold && p->standing == REVOKED, "a switch to a healthy client fails");
        CHECK(!strcmp(ask(SP_REVOKE, 0), "OKSEAT1 OK\n"), "a REVOKE fails");
        /* One that ignores DISABLE is killed for it. */
        CHECK(!strcmp(ask(SP_SWITCH, p->id), "OKSEAT1 OK\n") || p->life != RUNNING, "a switch after REVOKE fails");
    }
    CHECK(holder == p || p->life != RUNNING, "a switch succeeds without a picture");
}

void model_seat_calm(void)
{
    const uint64_t end = time_ms + CALM_MS;
    calm = 1;
    collecting = model_random(4) > 0;
    stalled = model_no_source = 0;
    holder = holder == &outsider ? NULL : holder;
    while (time_ms < end)
    {
        spawn(COMPOSITOR);
        settle_all();
        pass_time(STEP_MS);
    }
    settle_all();
    check_others();
    settle_all();
    check_status();
    struct process* compositor = actors[COMPOSITOR];
    CHECK(
        compositor->life != RUNNING || model_compositor_presented() || holder != compositor,
        "the compositor has the lease and no picture"
    );
    CHECK(
        compositor->life != RUNNING || compositor->ready || time_ms - compositor->progress < STARTUP_MS,
        "PID1 would end a waiting compositor"
    );
    struct process* target = actors[model_random(ACTORS)];
    if (target && target->life == RUNNING && target->id && model_random(4))
    {
        check_switch(target);
        check_status();
    }
    calm = 0;
}

void model_seat_start(uint32_t seed)
{
    memset(processes, 0, sizeof(processes));
    memset(sockets, 0, sizeof(sockets));
    memset(actors, 0, sizeof(actors));
    process_count = waiting_count = 0;
    holder = suspended = sought = probed = NULL;
    memset(others, -1, sizeof(others));
    self = NULL;
    control = -1;
    stalled = calm = report_unread = last_words = model_no_source = 0;
    hold_cause = 0;
    model_seed = seed;
    random_state = seed * 2654435761u + 1;
    random_state += !random_state;
    time_ms = 1;
    seatd_ms = 0;
    administrator = (struct process){.pid = 1};
    start_task(&seatd_task, seatd_entry);
}

int model_seat_step(uint64_t now, int kill_compositor)
{
    struct process* p = actors[COMPOSITOR];
    if (kill_compositor && p)
    {
        stop_process(p, "sessiond");
    }
    for (int i = 0; i < 24 && time_ms < now; ++i)
    {
        random_event();
    }
    pass_time(time_ms < now ? now - time_ms : 0);
    p = actors[COMPOSITOR];
    return p && p->life == RUNNING && model_compositor_presented();
}

void model_seat_run(uint32_t seed)
{
    model_seat_start(seed);
    for (int burst = 0; burst < 4; ++burst)
    {
        for (unsigned events = 200 + model_random(800); events; --events)
        {
            random_event();
        }
        model_seat_calm();
    }
}
