#pragma once
#include "protocol.h"

/* Root-only OS provider records, never read from a medium. */
struct media_info
{
    uint64_t sectors, errors, generation;
    uint32_t logical, flags, count, mounted, owner;
    char name[28], model[44];
    uint32_t reserved;
    uint64_t start[PART_MAX], length[PART_MAX], available[PART_MAX];
    uint8_t number[PART_MAX], fs[PART_MAX], readonly[PART_MAX];
};

struct media_command
{
    uint64_t generation, start, length;
    uint32_t action, part, uid, fs;
};

static inline void media_path(char* path, unsigned i)
{
    unsigned n = 0;
    while (path[n])
    {
        ++n;
    }
    path[n - 2] = (char)('0' + i / 10);
    path[n - 1] = (char)('0' + i % 10);
}
