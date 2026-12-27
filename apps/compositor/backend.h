/*
 * The compositor's seat backend, chosen at link time (one per program, no
 * runtime indirection): backend_seat0.c on the kernel's seat0 UAPI (the
 * distribution), tests/compositor/backend_fake.c with an in-memory display and
 * scripted input (the hosted model test).
 *
 * backend_open opens the display and the input devices without the lease and
 * fills the output fields of the server (mode and input device names). backend_acquire takes
 * the seat lease (-1 with errno when it cannot), installs the scanout and adds the devices to the
 * server's event loop; their handlers call comp_frame_presented (a presented
 * frame's vblank started), comp_seat_input (an evdev event) and comp_revoked
 * (the kernel revoked the lease). backend_present scans out the composed
 * frame. backend_release takes the devices off the loop and gives the lease
 * back; the buffers stay valid, so the next backend_acquire can present again.
 * backend_close ends it all.
 */
#ifndef OK_COMPOSITOR_BACKEND_H
#define OK_COMPOSITOR_BACKEND_H

struct comp_server;

int backend_open(struct comp_server* server);
int backend_acquire(struct comp_server* server);
/* After a visible switch, display_unmapped prevents repeated flashes. */
int backend_mode(struct comp_server* server, unsigned index);
int backend_suggestion(struct comp_server* server);
int backend_present(struct comp_server* server);
void backend_release(struct comp_server* server);
void backend_close(struct comp_server* server);

#endif
