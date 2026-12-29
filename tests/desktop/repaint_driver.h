/*
 * The desktop programs on a window that draws nothing twice (scope=model).
 *
 * repaint_driver.c and repaint_shell.c stand in for the toolkit's window.c and
 * shell.c. A program runs from its own main(), gets random events, and paints
 * its own damage into the older of two buffers as it would on the screen;
 * after each frame both the buffer and the screen are compared with a complete
 * drawing. With the native build repaint_native.c supplies the service
 * instead and runs the backend itself. repaint_programs.py runs them.
 *
 * REPAINT_SEED, REPAINT_STEPS: the events. REPAINT_TRACE: say every step.
 * REPAINT_SHARE: the only directory outside the working directory that the
 * program may read. REPAINT_WORLD=logs|proc: what changes beside the program.
 */
#ifndef REPAINT_DRIVER_H
#define REPAINT_DRIVER_H

#include "gui.h"

#include <stddef.h>
#include <stdint.h>

#ifdef OK_GUI_SERVER_FRAME
#include <sys/types.h>
#define REPAINT_FD 30000
int repaint_open(int flags);
ssize_t repaint_read(void* data, size_t size);
void repaint_world(void);
/* Whether it is the terminal's own descriptor: that one is played, the others are real. */
int repaint_terminal(int fd);
void repaint_tick(void);
#else
struct gui_window
{
    gui_window_handlers handlers;
    void* user;
    int width, height;
    gui_damage damage;
    gui_buffer_age age[2];
    uint32_t *buffers, *screen, *full; /* two buffers; what is shown; all of it drawn at once */
    int layer;                         /* a surface of the shell, without a title bar */
    int quit, paste, focused, down, x, y;
    unsigned frames;
};

#endif

extern unsigned repaint_step, repaint_stale; /* the frames that differed */
extern char repaint_what[256];               /* the last event */

unsigned repaint_random(void);
int repaint_below(int limit);
void repaint_say(const char* format, ...) __attribute__((format(printf, 1, 2)));

void repaint_start(void);
/* The number of steps, and whether each is said. */
unsigned repaint_steps(void);
int repaint_tracing(void);
void repaint_end(unsigned frames) __attribute__((noreturn));

void repaint_window_init(
    struct gui_window* window,
    int width,
    int height,
    const gui_window_handlers* handlers,
    void* user
);
void repaint_window_free(struct gui_window* window);
/* A random event for the window. */
void repaint_event(struct gui_window* window);
/* Draws what was damaged, and compares. */
void repaint_present(struct gui_window* window);

/* The descriptors a program watches. */
int repaint_watch(int fd, short events);
void repaint_unwatch(int fd);
void repaint_poll(void (*ready)(void* user, int fd, short revents), void* user);

#endif
