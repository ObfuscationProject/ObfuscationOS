/*
 * The programs the desktop started (programs.c): start without blocking,
 * learn of a failed execve, reap, and end them with the session.
 */
#ifndef OK_DESKTOP_PROGRAMS_H
#define OK_DESKTOP_PROGRAMS_H

#include <sys/types.h>

#define PG_MAX 64

typedef struct pg_child {
    pid_t pid;
    int entry;     /* the caller's index */
    int status_fd; /* the read end of the exec pipe, -1 after it closed */
} pg_child;

typedef struct pg_table {
    pg_child children[PG_MAX];
    int count;
} pg_table;

/* Start argv in `directory`; the child, or NULL with errno. Its status_fd
 * becomes readable when execve worked (end of file) or failed. */
pg_child *pg_start(pg_table *table, int entry, char **argv, const char *directory);
/* The exec result from a child's status_fd, which is closed: 0 it ran, else
 * the errno of execve. */
int pg_exec_result(int status_fd);
/* One child that ended: 1 and its entry (-1: a stranger, for example an
 * orphan), wait status and exec pipe, still open when nobody read it. */
int pg_reap(pg_table *table, pid_t *pid, int *entry, int *status, int *status_fd);
/* SIGTERM to every child, up to `grace_ms` for them to end, then SIGKILL. */
void pg_stop_all(pg_table *table, int grace_ms);

#endif
