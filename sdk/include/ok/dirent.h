#ifndef OK_DIRENT_H
#define OK_DIRENT_H

#include <ok/uapi/syscall.h>

#include <sys/types.h>

#include <stddef.h>

#define DT_UNKNOWN 0
#define DT_DIR 4
#define DT_REG 8

struct dirent
{
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[256];
};

ssize_t getdents64(int fd, void* buf, size_t count);

#endif
