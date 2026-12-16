/*
 * Hosted unit test of lib/epoll-shim (scope=model). Linked with the shim, so
 * the calls below reach the emulation, not the host kernel's epoll.
 * Prints "epoll_shim_test: N checks passed" and exits 0, or names the failed
 * check and exits 1.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <unistd.h>

extern const char ok_epoll_shim[];

static int checks;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++checks;                                                                                              \
        if (!(condition)) {                                                                                    \
            fprintf(stderr, "epoll_shim_test: check failed at line %d: %s (errno %d)\n", __LINE__, #condition, \
                    errno);                                                                                    \
            exit(1);                                                                                           \
        }                                                                                                      \
    } while (0)

int main(void)
{
    CHECK(!strcmp(ok_epoll_shim, "epoll,eventfd,flock"));
    int ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK(ep >= 0);
    CHECK((fcntl(ep, F_GETFD) & FD_CLOEXEC) != 0);
    CHECK(epoll_create(0) == -1 && errno == EINVAL);
    CHECK(epoll_create1(0x1234) == -1 && errno == EINVAL);

    int a[2], b[2];
    CHECK(pipe(a) == 0 && pipe(b) == 0);
    struct epoll_event event = {.events = EPOLLIN, .data.u32 = 7};
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, a[0], &event) == 0);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, a[0], &event) == -1 && errno == EEXIST);
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, b[0], &event) == -1 && errno == ENOENT);
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, b[0], NULL) == -1 && errno == ENOENT);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, ep, &event) == -1 && errno == EINVAL);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, 9999, &event) == -1 && errno == EBADF);
    CHECK(epoll_ctl(a[0], EPOLL_CTL_ADD, b[0], &event) == -1 && errno == EINVAL);
    struct epoll_event edge = {.events = EPOLLIN | EPOLLET};
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, b[0], &edge) == -1 && errno == EINVAL);
    event.data.u32 = 8;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, b[0], &event) == 0);

    struct epoll_event out[4];
    CHECK(epoll_wait(ep, out, 4, 0) == 0); /* nothing readable */
    CHECK(epoll_wait(ep, out, 0, 0) == -1 && errno == EINVAL);
    CHECK(write(b[1], "x", 1) == 1);
    CHECK(epoll_wait(ep, out, 4, 1000) == 1 && out[0].data.u32 == 8 && (out[0].events & EPOLLIN));
    /* Level-triggered: still readable until read. */
    CHECK(epoll_wait(ep, out, 4, 0) == 1);
    CHECK(write(a[1], "y", 1) == 1);
    CHECK(epoll_wait(ep, out, 4, 0) == 2);
    CHECK(epoll_wait(ep, out, 1, 0) == 1); /* capacity honoured */
    /* MOD to EPOLLOUT on a read end: no longer reported. */
    event.events = EPOLLOUT;
    event.data.u32 = 9;
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, a[0], &event) == 0);
    CHECK(epoll_wait(ep, out, 4, 0) == 1 && out[0].data.u32 == 8);
    /* A closed write end reports EPOLLHUP on the read end. */
    char byte;
    CHECK(read(b[0], &byte, 1) == 1);
    close(b[1]);
    CHECK(epoll_wait(ep, out, 4, 0) == 1 && out[0].data.u32 == 8 && (out[0].events & EPOLLHUP));
    /* A watched descriptor closed without DEL leaves the set silently. */
    close(b[0]);
    CHECK(epoll_wait(ep, out, 4, 0) == 0);
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, a[0], NULL) == 0);
    CHECK(epoll_wait(ep, out, 4, 0) == 0);
    /* epoll_pwait with a signal mask uses ppoll. */
    sigset_t mask;
    sigemptyset(&mask);
    event.events = EPOLLIN;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, a[0], &event) == 0);
    CHECK(epoll_pwait(ep, out, 4, 10, &mask) == 1);

    /* eventfd: readiness and eventfd_write through the paired end. */
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    CHECK(efd >= 0);
    eventfd_t value = 0;
    CHECK(eventfd_read(efd, &value) == -1 && errno == EAGAIN);
    event.data.u32 = 10;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, efd, &event) == 0);
    CHECK(eventfd_write(efd, 5) == 0);
    CHECK(epoll_wait(ep, out, 4, 0) >= 1);
    CHECK(eventfd_read(efd, &value) == 0 && value == 5);
    CHECK(eventfd(0, EFD_SEMAPHORE) == -1 && errno == EINVAL);
    int initial = eventfd(3, 0);
    CHECK(initial >= 0 && eventfd_read(initial, &value) == 0 && value == 3);

    /* flock validates and succeeds. */
    CHECK(flock(a[0], LOCK_EX | LOCK_NB) == 0);
    CHECK(flock(a[0], LOCK_UN) == 0);
    CHECK(flock(a[0], 0) == -1 && errno == EINVAL);
    CHECK(flock(9999, LOCK_SH) == -1 && errno == EBADF);

    /* A closed epoll descriptor number is reusable. */
    close(ep);
    int again = epoll_create1(0);
    CHECK(again >= 0 && epoll_wait(again, out, 4, 0) == 0);
    printf("epoll_shim_test: %d checks passed\n", checks);
    return 0;
}
