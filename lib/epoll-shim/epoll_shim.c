/*
 * epoll, eventfd and flock for static musl programs on the ObfuscationKernel
 * Linux personality, which does not implement epoll_create1/epoll_ctl/
 * epoll_pwait, eventfd2 or flock yet (docs/COMPOSITOR.md, "Kernel gaps").
 *
 * libwayland-server's event loop is built on epoll and its wl_display keeps
 * an eventfd. This file defines every function of musl's src/linux/epoll.c,
 * src/linux/eventfd.c and src/linux/flock.c (so the static link never pulls
 * those members), emulating them in user space:
 *
 *  - An epoll instance is a pipe whose read end is the descriptor returned to
 *    the caller (it never becomes readable). Its interest list lives in this
 *    process; epoll_pwait polls the interest list with poll/ppoll.
 *  - Level-triggered only: EPOLLET, EPOLLONESHOT, EPOLLEXCLUSIVE and
 *    EPOLLWAKEUP are refused with EINVAL. libwayland uses none of them.
 *  - A watched descriptor that was closed without EPOLL_CTL_DEL (poll reports
 *    POLLNVAL) leaves the interest list silently, as Linux drops a closed file
 *    from its epoll sets. Waiting on the epoll descriptor itself (nesting, or
 *    polling wl_event_loop_get_fd) is not supported.
 *  - Instances are per process: a child created by fork keeps a copy of the
 *    interest lists, not a shared one.
 *  - eventfd: a pipe; the descriptor returned is its read end, so reads and
 *    readiness work, and eventfd_write writes the paired end. A plain write()
 *    on the descriptor fails with EBADF and values written are delivered one
 *    per write instead of being summed. libwayland writes its eventfd only in
 *    wl_display_terminate, which the compositor does not call.
 *  - flock: advisory locks are not implemented by the kernel; the emulation
 *    validates the descriptor and operation and succeeds without excluding
 *    other processes. libwayland takes one only to detect a second compositor
 *    on the same socket name; the distribution starts one compositor per
 *    runtime directory.
 *
 * When the kernel implements these calls this file is removed; nothing else
 * depends on it. The host model test links it into the hosted compositor too,
 * where it interposes the C library's functions.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <unistd.h>

#define SHIM_INSTANCES 16
#define SHIM_ENTRIES 128
#define SHIM_SUPPORTED (EPOLLIN | EPOLLPRI | EPOLLOUT | EPOLLERR | EPOLLHUP | EPOLLRDHUP | EPOLLRDNORM | \
                        EPOLLRDBAND | EPOLLWRNORM | EPOLLWRBAND)

struct shim_entry {
    int fd;
    uint32_t events;
    epoll_data_t data;
};

struct shim_instance {
    int used;
    int fd;   /* read end, returned to the caller */
    int peer; /* write end, kept open so the read end never reports EOF */
    unsigned count;
    unsigned rotate;
    struct shim_entry entries[SHIM_ENTRIES];
};

static struct shim_instance instances[SHIM_INSTANCES];

/* Referenced by programs that rely on the emulation, so the static link pulls
 * this object (and with it every definition below) ahead of libc's. */
const char ok_epoll_shim[] = "epoll,eventfd,flock";

static int fail(int error)
{
    errno = error;
    return -1;
}

static struct shim_instance *find(int fd)
{
    for (unsigned index = 0; index < SHIM_INSTANCES; ++index)
        if (instances[index].used && instances[index].fd == fd)
            return &instances[index];
    return NULL;
}

static int valid_fd(int fd)
{
    return fd >= 0 && fcntl(fd, F_GETFD) >= 0;
}

int epoll_create1(int flags)
{
    if (flags & ~EPOLL_CLOEXEC)
        return fail(EINVAL);
    /* A descriptor number the caller closed may come back: drop its stale state. */
    for (unsigned index = 0; index < SHIM_INSTANCES; ++index) {
        struct shim_instance *instance = &instances[index];
        if (instance->used && !valid_fd(instance->fd)) {
            if (valid_fd(instance->peer))
                close(instance->peer);
            instance->used = 0;
        }
    }
    struct shim_instance *instance = NULL;
    for (unsigned index = 0; index < SHIM_INSTANCES && !instance; ++index)
        if (!instances[index].used)
            instance = &instances[index];
    if (!instance)
        return fail(EMFILE);
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0)
        return -1;
    if (!(flags & EPOLL_CLOEXEC) && fcntl(ends[0], F_SETFD, 0) != 0) {
        int error = errno;
        close(ends[0]);
        close(ends[1]);
        return fail(error);
    }
    memset(instance, 0, sizeof(*instance));
    instance->used = 1;
    instance->fd = ends[0];
    instance->peer = ends[1];
    return instance->fd;
}

int epoll_create(int size)
{
    if (size <= 0)
        return fail(EINVAL);
    return epoll_create1(0);
}

static struct shim_entry *entry_for(struct shim_instance *instance, int fd)
{
    for (unsigned index = 0; index < instance->count; ++index)
        if (instance->entries[index].fd == fd)
            return &instance->entries[index];
    return NULL;
}

static void remove_entry(struct shim_instance *instance, struct shim_entry *entry)
{
    size_t index = (size_t)(entry - instance->entries);
    memmove(entry, entry + 1, (instance->count - index - 1) * sizeof(*entry));
    --instance->count;
}

int epoll_ctl(int epfd, int op, int fd, struct epoll_event *event)
{
    struct shim_instance *instance = find(epfd);
    if (!instance)
        return fail(valid_fd(epfd) ? EINVAL : EBADF);
    if (!valid_fd(fd))
        return fail(EBADF);
    if (fd == epfd || find(fd))
        return fail(EINVAL); /* nesting is not supported */
    struct shim_entry *entry = entry_for(instance, fd);
    if (op == EPOLL_CTL_DEL) {
        if (!entry)
            return fail(ENOENT);
        remove_entry(instance, entry);
        return 0;
    }
    if (op != EPOLL_CTL_ADD && op != EPOLL_CTL_MOD)
        return fail(EINVAL);
    if (!event)
        return fail(EFAULT);
    if (event->events & ~(uint32_t)SHIM_SUPPORTED)
        return fail(EINVAL);
    if (op == EPOLL_CTL_ADD) {
        if (entry)
            return fail(EEXIST);
        if (instance->count == SHIM_ENTRIES)
            return fail(ENOSPC);
        entry = &instance->entries[instance->count++];
        entry->fd = fd;
    } else if (!entry) {
        return fail(ENOENT);
    }
    entry->events = event->events;
    entry->data = event->data;
    return 0;
}

static short poll_events(uint32_t events)
{
    short result = 0;
    if (events & (EPOLLIN | EPOLLRDNORM | EPOLLRDHUP))
        result |= POLLIN;
    if (events & (EPOLLPRI | EPOLLRDBAND))
        result |= POLLPRI;
    if (events & (EPOLLOUT | EPOLLWRNORM | EPOLLWRBAND))
        result |= POLLOUT;
    return result;
}

static uint32_t epoll_events(short revents, uint32_t wanted)
{
    uint32_t result = 0;
    if (revents & POLLIN)
        result |= wanted & (EPOLLIN | EPOLLRDNORM);
    if (revents & POLLPRI)
        result |= wanted & (EPOLLPRI | EPOLLRDBAND);
    if (revents & POLLOUT)
        result |= wanted & (EPOLLOUT | EPOLLWRNORM | EPOLLWRBAND);
    if (revents & POLLHUP)
        result |= EPOLLHUP | (wanted & EPOLLRDHUP);
    if (revents & POLLERR)
        result |= EPOLLERR; /* always reported, as by Linux */
    return result;
}

int epoll_pwait(int epfd, struct epoll_event *events, int capacity, int timeout, const sigset_t *mask)
{
    struct shim_instance *instance = find(epfd);
    if (!instance)
        return fail(valid_fd(epfd) ? EINVAL : EBADF);
    if (capacity <= 0)
        return fail(EINVAL);
    struct pollfd fds[SHIM_ENTRIES];
    unsigned count = instance->count;
    for (unsigned index = 0; index < count; ++index) {
        fds[index].fd = instance->entries[index].fd;
        fds[index].events = poll_events(instance->entries[index].events);
        fds[index].revents = 0;
    }
    int ready;
    if (mask) {
        struct timespec delay, *pointer = NULL;
        if (timeout >= 0) {
            delay.tv_sec = timeout / 1000;
            delay.tv_nsec = (long)(timeout % 1000) * 1000000L;
            pointer = &delay;
        }
        ready = ppoll(fds, count, pointer, mask);
    } else {
        ready = poll(fds, count, timeout);
    }
    if (ready <= 0)
        return ready;
    /* Drop closed descriptors first (indices shift), then report fairly by
     * starting after the descriptor reported first last time. */
    for (unsigned index = count; index-- > 0;) {
        if (fds[index].revents & POLLNVAL) {
            struct shim_entry *entry = entry_for(instance, fds[index].fd);
            if (entry)
                remove_entry(instance, entry);
            memmove(&fds[index], &fds[index + 1], (count - index - 1) * sizeof(fds[0]));
            --count;
        }
    }
    int reported = 0;
    unsigned start = count ? instance->rotate % count : 0;
    for (unsigned step = 0; step < count && reported < capacity; ++step) {
        unsigned index = (start + step) % count;
        if (!fds[index].revents)
            continue;
        const struct shim_entry *entry = entry_for(instance, fds[index].fd);
        uint32_t bits = entry ? epoll_events(fds[index].revents, entry->events) : 0;
        if (!bits)
            continue;
        events[reported].events = bits;
        events[reported].data = entry->data;
        ++reported;
    }
    instance->rotate = start + 1;
    return reported;
}

int epoll_wait(int epfd, struct epoll_event *events, int capacity, int timeout)
{
    return epoll_pwait(epfd, events, capacity, timeout, NULL);
}

int flock(int fd, int operation)
{
    int kind = operation & ~LOCK_NB;
    if (kind != LOCK_SH && kind != LOCK_EX && kind != LOCK_UN)
        return fail(EINVAL);
    if (!valid_fd(fd))
        return fail(EBADF);
    return 0;
}

#define SHIM_EVENTFDS 16

static struct {
    int used;
    int fd;   /* read end, returned to the caller */
    int peer; /* write end */
} eventfds[SHIM_EVENTFDS];

int eventfd(unsigned int count, int flags)
{
    if (flags & ~(EFD_CLOEXEC | EFD_NONBLOCK | EFD_SEMAPHORE))
        return fail(EINVAL);
    if (flags & EFD_SEMAPHORE)
        return fail(EINVAL); /* semaphore semantics need a kernel counter */
    for (unsigned index = 0; index < SHIM_EVENTFDS; ++index)
        if (eventfds[index].used && !valid_fd(eventfds[index].fd)) {
            if (valid_fd(eventfds[index].peer))
                close(eventfds[index].peer);
            eventfds[index].used = 0;
        }
    unsigned slot = 0;
    while (slot < SHIM_EVENTFDS && eventfds[slot].used)
        ++slot;
    if (slot == SHIM_EVENTFDS)
        return fail(EMFILE);
    int ends[2];
    if (pipe2(ends, O_CLOEXEC | ((flags & EFD_NONBLOCK) ? O_NONBLOCK : 0)) != 0)
        return -1;
    if (!(flags & EFD_CLOEXEC) && fcntl(ends[0], F_SETFD, 0) != 0) {
        int error = errno;
        close(ends[0]);
        close(ends[1]);
        return fail(error);
    }
    eventfds[slot].used = 1;
    eventfds[slot].fd = ends[0];
    eventfds[slot].peer = ends[1];
    if (count) {
        uint64_t value = count;
        if (write(ends[1], &value, sizeof(value)) != (ssize_t)sizeof(value)) {
            int error = errno;
            close(ends[0]);
            close(ends[1]);
            eventfds[slot].used = 0;
            return fail(error);
        }
    }
    return ends[0];
}

int eventfd_read(int fd, eventfd_t *value)
{
    return read(fd, value, sizeof(*value)) == (ssize_t)sizeof(*value) ? 0 : -1;
}

int eventfd_write(int fd, eventfd_t value)
{
    for (unsigned index = 0; index < SHIM_EVENTFDS; ++index)
        if (eventfds[index].used && eventfds[index].fd == fd)
            return write(eventfds[index].peer, &value, sizeof(value)) == (ssize_t)sizeof(value) ? 0 : -1;
    return write(fd, &value, sizeof(value)) == (ssize_t)sizeof(value) ? 0 : -1;
}
