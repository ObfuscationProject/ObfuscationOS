#ifndef OK_SESSIOND_DESKTOP_H
#define OK_SESSIOND_DESKTOP_H

/*
 * The kernel's desktops, as their one manager (docs/SEAT_SESSION.md, "Native
 * windows"). This takes the compositor's place behind the OKCOMP1 messages:
 * sessiond's state machine is the same for both. The shell, the input method
 * and the user's programs are members of the session's job. A shell or an
 * input method that ends is started again; the windows of programs stay.
 */
#include <ok/uapi/window.h>
#include "../session/compositor_protocol.h"
#include "sessiond.h"

#include <poll.h>

enum
{
    DT_POLLS = 7
};

/* Become the manager. Desktops of an earlier sessiond are closed: its
 * sessions ended with it. Returns -1 when the kernel refuses. */
int dt_open(void);

/* After the runtime directory is ready, before the first shell. */
void dt_listen(void);
const char* dt_wayland(void);

/* One request of the session machine. 1: `answer` is complete. 0: not yet,
 * ask again. An answer's display is the desktop's number. */
int dt_request(enum cp_request request, uint32_t id, uint32_t uid, uint64_t now, struct cp_message* answer);
/* 1: an event for the session machine (READY or IDLE). */
int dt_event(uint64_t now, uint32_t idle_seconds, struct cp_message* event);

/* Give the first program of a session or of the login screen its role. The
 * channel is taken over. The shell gets its permission here, after 'R' was
 * read; the login screen has yet to say it. */
void dt_shell_started(pid_t pid, int channel, uint64_t now);
void dt_greeter_started(pid_t pid, int channel, uint64_t now);

/* Once per pass. `session` starts what is missing; 0 while the session is
 * locked, ending or not there. -1: the manager's role is lost. */
int dt_step(uint64_t now, const struct pr_launch* session);
unsigned dt_poll(struct pollfd out[DT_POLLS]);
int dt_timeout(int timeout, uint64_t now);
/* 1: it was one of these programs. */
int dt_exited(pid_t pid, int status, uint64_t now);
/* The shell has said hello and is not being stopped. */
int dt_serving(void);
/* The shell now running, 0 between two. */
pid_t dt_shell(void);
/* The session's desktop, 0 without one. */
uint32_t dt_desktop(void);

/* What the shell asks of the session machine: a native_command action, 0 for
 * nothing. It waits for dt_reply(). */
unsigned dt_command(void);
void dt_reply(int accepted);

#endif
