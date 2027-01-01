/* Force-included into the actual sessiond sources by test_sessiond.py: the
 * guest's paths live under $SESSIOND_HOST, credentials are records in it, and
 * okcrt's socket calls are the host's. Hosted boundaries, never guest evidence. */
#ifndef SESSIOND_HOST_H
#define SESSIOND_HOST_H
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define dirent dirent64
int host_open(const char* path, int flags, ...);
int host_mkdir(const char* path, mode_t mode);
int host_rmdir(const char* path);
int host_unlink(const char* path);
int host_renameat(int from, const char* path, int to, const char* name);
int host_chdir(const char* path);
int host_chmod(const char* path, mode_t mode);
int host_chown(const char* path, uid_t uid, gid_t gid);
int host_fstat(int fd, struct stat* st);
int host_stat(const char* path, struct stat* st);
int host_lstat(const char* path, struct stat* st);
int host_execve(const char* path, char* const arguments[], char* const environment[]);
int host_setresuid(uid_t r, uid_t e, uid_t s);
int host_setresgid(gid_t r, gid_t e, gid_t s);
int host_getresuid(uid_t* r, uid_t* e, uid_t* s);
int host_getresgid(gid_t* r, gid_t* e, gid_t* s);
ssize_t host_getdents64(int fd, void* buffer, size_t size);
_Noreturn void host_exit(int status);

#ifndef SESSIOND_HOST_IMPLEMENTATION
int host_poll(struct pollfd* fds, nfds_t count, int timeout);
#define poll host_poll
#define open host_open
#define mkdir host_mkdir
#define rmdir host_rmdir
#define unlink host_unlink
#define renameat host_renameat
#define chdir host_chdir
#define chmod host_chmod
#define chown host_chown
#define stat(path, st) host_stat(path, st)
#define fstat host_fstat
#define lstat host_lstat
#define execve host_execve
#define setresuid host_setresuid
#define setresgid host_setresgid
#define getresuid host_getresuid
#define getresgid host_getresgid
#define getdents64 host_getdents64
#define _Exit host_exit
#define geteuid() 0u
#define getegid() 0u
#endif
#endif
