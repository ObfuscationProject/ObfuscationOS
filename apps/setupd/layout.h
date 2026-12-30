#pragma once
#include "../../modules/boot/partition_table.h"
#include "install.h"

#define SETUP_MIN_SECTORS (128u * 2048)
#define SETUP_MAX_SECTORS (128u * 1024 * 2048)
#define SETUP_ALIGN 2048u

static inline void store16(uint8_t* p, uint32_t value)
{
    p[0] = value;
    p[1] = value >> 8;
}

static inline void store32(uint8_t* p, uint32_t value)
{
    store16(p, value);
    store16(p + 2, value >> 16);
}

static inline void store64(uint8_t* p, uint64_t value)
{
    store32(p, value);
    store32(p + 4, value >> 32);
}

int setup_replace(int fd, const uint8_t* bytes, size_t length, uint64_t offset);
struct setup_extent setup_extent_at(const struct setup_disk* disk, unsigned index);
int setup_begin(int fd, const struct setup_disk* disk, unsigned index);
int setup_check_layout(int fd, const struct setup_disk* disk);
int setup_prepare(int image, uint64_t sectors, setup_progress progress);
int setup_volume(
    int image,
    int target,
    uint64_t base,
    const struct setup_disk* disk,
    uint64_t order,
    setup_progress progress
);
