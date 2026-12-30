#pragma once
#include "protocol.h"

#include <stddef.h>

struct disk_client
{
    int fd;
    size_t used;
    uint64_t deadline;
    struct disk_request request;
    struct disk_reply reply;
};

int disk_connect(const char* path);
int disk_transfer(int fd, void* data, size_t length, int writing, uint64_t deadline);
uint64_t disk_now(void);
int disk_start(struct disk_client* c, const struct disk_request* request);
int disk_next(struct disk_client* c);
int disk_commit(struct disk_client* c);
void disk_close(struct disk_client* c);
