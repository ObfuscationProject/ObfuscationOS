/*
 * The compositor's seat backend, chosen at link time (one per program, no
 * runtime indirection): backend_seat0.c on the kernel's seat0 UAPI (the
 * distribution), tests/compositor/backend_fake.c with an in-memory display and
 * scripted input (the hosted model test).
 *
 * backend_open takes the seat, fills the output fields of the server (mode,
 * pitch, the scanout pixels the compositor composes into, the input device
 * names) and adds its descriptors to the server's event loop; its handlers
 * call comp_frame_presented (a presented frame's vblank started),
 * comp_seat_input (an evdev event) and comp_revoked (the kernel revoked the
 * lease). backend_present scans out the composed frame; backend_close
 * releases the seat.
 */
#ifndef OK_COMPOSITOR_BACKEND_H
#define OK_COMPOSITOR_BACKEND_H

struct comp_server;

int backend_open(struct comp_server *server);
int backend_present(struct comp_server *server);
void backend_close(struct comp_server *server);

#endif
