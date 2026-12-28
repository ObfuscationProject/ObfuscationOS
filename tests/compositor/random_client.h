/* A client of repaint_tests.c that does something else at every step. */
#ifndef RANDOM_CLIENT_H
#define RANDOM_CLIENT_H

#include <stddef.h>

typedef unsigned random_source(void);
/* Lets the compositor and every client answer each other. */
typedef void random_exchange(void);

struct random_client;

/* A client on a connected socket, once it has the globals. The greeter's has
 * layer surfaces only. */
struct random_client* random_client_open(int fd, int greeter, random_exchange* exchange);
/* Handles what has arrived and sends what is waiting. */
void random_client_dispatch(struct random_client* client);
/* The error that ended the connection, or 0. */
int random_client_error(const struct random_client* client);
void random_client_check_output(struct random_client* client, int width, int height);
struct ok_display_v1* random_client_modes(struct random_client* client);
unsigned random_client_seconds(struct random_client* client);
/* One request sequence chosen by `next`; `what` says which. */
void random_client_step(struct random_client* client, random_source* next, char* what, size_t size);

#endif
