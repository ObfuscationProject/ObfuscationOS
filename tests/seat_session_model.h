#ifndef OK_SEAT_SESSION_MODEL_H
#define OK_SEAT_SESSION_MODEL_H

#include <sys/types.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The hosted model of the seat (tests/seat_loop_model.c) and its two callers.
 * It owns the clock, the kernel lease, the sockets and the processes. seatd
 * and seatclient run their real main loops on it, the compositor its real seat
 * client and seat0 backend (tests/compositor/seat_client_tests.c).
 */

/* A whole run of its own: bursts of random events, each followed by a calm. */
void model_seat_run(uint32_t seed);
/* The seat below the session model (tests/sessiond_loop_tests.c). */
void model_seat_start(uint32_t seed);
/* Random events up to `now`. Returns whether the compositor shows a picture. */
int model_seat_step(uint64_t now, int kill_compositor);
/* Faults stop, everybody runs, and the seat must reach a justified state. */
void model_seat_calm(void);

/* The machine as the compositor sees it. */
enum
{
    MODEL_SEAT = 1000,
    MODEL_DISPLAY,
    MODEL_LISTENER,
    MODEL_READY,
};

uint64_t model_now(void);
uint32_t model_random(uint32_t bound);
int model_ioctl(int fd, unsigned long request, void* data);
ssize_t model_read(int fd, void* data, size_t size);
ssize_t model_write(int fd, const void* data, size_t size);
int model_readable(int fd);
int model_connect(void);
void model_close(int fd);

/* The compositor as the model runs it. */
void model_compositor_start(void);
int model_compositor_step(void); /* 0: nothing to do */
int model_compositor_presented(void);
extern int model_no_source; /* its event loop refuses new sources */

#endif
