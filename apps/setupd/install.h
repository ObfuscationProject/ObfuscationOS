#pragma once
#include "media.h"
#include "protocol.h"

typedef void (*setup_progress)(unsigned event, unsigned percent);
int setup_read(int fd, void* data, size_t bytes, uint64_t offset);
int setup_scan(int fd, struct setup_disk* disk);
int setup_capacity(int fd, const struct setup_disk* disk);
int setup_inspect(int fd, const struct setup_disk* disk, unsigned index, struct setup_reply* row);
int setup_write(
    int image,
    int target,
    const struct setup_disk* disk,
    unsigned index,
    const struct setup_reply* reviewed,
    setup_progress progress
);
