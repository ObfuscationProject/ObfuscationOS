#ifndef OK_SEAT_TRANSPORT_H
#define OK_SEAT_TRANSPORT_H

/* Native UNIX-socket helpers shared by seatd, seatctl and seat clients. */

#include <ok/socket.h>
#include "seat_protocol.h"

#include <sys/types.h>

#include <stddef.h>
#include <stdint.h>

int st_clock(uint64_t* milliseconds);
/* Nonblocking, close-on-exec stream socket. */
int st_socket(void);
/* Bind and listen on SP_PATH (mode 0666 in a root-owned, protected /run);
 * reclaims a stale name only after ECONNREFUSED. */
int st_listen(void);
int st_listen_at(const char* path);
/* Connect to SP_PATH and require a root server (SO_PEERCRED). */
int st_connect(void);
int st_connect_to(const char* path);
ssize_t st_receive(int fd, void* bytes, size_t size);
ssize_t st_send(int fd, const void* bytes, size_t size);
int st_peer(int fd, struct ok_ucred* peer);
/* Blocking helpers with a fixed deadline for one-shot exchanges. */
int st_send_all(int fd, const char* bytes, size_t size, uint64_t deadline);
/* Read one line into line[SP_LINE]; returns its length, 0 at EOF, -1 on error/deadline. */
int st_read_line(int fd, char* buffer, size_t* used, char* line, uint64_t deadline);
int st_send_message(int fd, const struct sp_message* message, uint64_t deadline);

#endif
