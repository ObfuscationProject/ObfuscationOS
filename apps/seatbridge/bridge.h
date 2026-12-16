/*
 * seatbridge core: the lease holder's loop, independent of how the seat is
 * reached. The native program links seat_native.c (the kernel seat0 UAPI); the
 * hosted model test links tests/compositor/seat_fake.c (an in-memory display
 * and scripted input). The backend is chosen at link time: there is one seat
 * per process and no runtime indirection.
 */
#ifndef OK_SEATBRIDGE_BRIDGE_H
#define OK_SEATBRIDGE_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#include "protocol.h"

#define SEAT_MAX_INPUTS 8u
#define SEAT_NAME_CAPACITY 32u

struct seat_input_event {
    uint64_t timestamp_ns;
    uint16_t type;
    uint16_t code;
    int32_t value;
};

struct seat_display {
    int fd; /* pollable for display events (vblank, revocation) */
    char name[SEAT_NAME_CAPACITY];
    char node[24];
    uint32_t width, height, pitch, refresh_mhz;
    uint32_t *pixels; /* the scanout buffer the bridge copies frames into */
    uint64_t generation;
};

struct seat_input {
    int fd; /* pollable for input events */
    char name[SEAT_NAME_CAPACITY];
    char node[24];
    uint32_t capabilities;
};

struct seat {
    struct seat_display display;
    struct seat_input inputs[SEAT_MAX_INPUTS];
    unsigned input_count;
};

struct bridge_options {
    const char *display_name; /* NULL: the first display */
    uint32_t mode_width, mode_height; /* 0: keep the active mode */
    char *const *child_argv;
    char *const *child_envp;
};

enum seat_display_event { SEAT_EVENT_NONE, SEAT_EVENT_VBLANK, SEAT_EVENT_REVOKED, SEAT_EVENT_OTHER };

/* Backend (seat_native.c or tests/compositor/seat_fake.c). Calls return 0 or a
 * negative errno; seat_failure() names the step that failed. */
int seat_open(struct seat *seat, const struct bridge_options *options);
const char *seat_failure(void);
int seat_present(struct seat *seat, uint64_t *sequence);
/* One pending display event, or SEAT_EVENT_NONE when there is none. */
int seat_read_display(struct seat *seat, uint64_t *sequence, uint64_t *timestamp_ns);
/* Up to `capacity` queued events of one input device; 0 when none. */
int seat_read_input(struct seat *seat, unsigned index, struct seat_input_event *events, unsigned capacity);
int seat_release(struct seat *seat);
/* Platform calls whose C library spelling differs (okcrt's ok_* socket API). */
int bridge_socketpair(int descriptors[2]);
int bridge_send(int fd, const struct oksb_record *record, int pass_fd);
int bridge_frame_memfd(size_t length);

/* Marker lines, written with one write() each so lines from the bridge, the
 * compositor and its clients do not interleave on the console. */
struct bridge_line {
    char text[256];
    size_t length;
};
void line_begin(struct bridge_line *line, const char *prefix);
void line_text(struct bridge_line *line, const char *text);
void line_unsigned(struct bridge_line *line, uint64_t value);
void line_hex(struct bridge_line *line, uint32_t value);
void line_emit(struct bridge_line *line);

/* Runs the bridge; returns the process exit status. */
int bridge_run(const struct bridge_options *options);
/* argv parsing shared by the native and hosted entry points:
 *   seatbridge [--display NAME] [--mode WxH] -- PROGRAM [ARGS...]
 * Returns 0, or -1 after printing usage. */
int bridge_parse(int argc, char **argv, struct bridge_options *options);

#endif
