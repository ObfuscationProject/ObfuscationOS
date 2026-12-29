#pragma once
#include <stdint.h>

#define SETUP_LIVE "OK-LIVE-1"
#define SETUP_PENDING "OK-WRITING-1"
#define SETUP_SYSTEM "OK-SYSTEM-1"
#define SETUP_ORDER "OK-ORDER"
#define SETUP_SESSION "/run/setup-live"
#define SETUP_DISKS 38
#define SETUP_PARTS 128

/* Same-machine records in root-owned RAM, never supplied by a client. */
struct setup_extent
{
    uint64_t first, sectors;
    uint32_t number, usable;
};

struct setup_disk
{
    uint64_t sectors, order;
    uint32_t count, mounted, writable, invalid;
    char name[25], model[41];
    uint8_t boot[512], gpt[92];
    uint32_t logical;
    struct setup_extent gap;
    struct setup_extent parts[SETUP_PARTS];
};

static inline void setup_inventory_path(char path[16], unsigned index)
{
    const char base[] = "/run/setup-00";
    for (unsigned i = 0; i < sizeof(base); ++i)
    {
        path[i] = base[i];
    }
    path[11] = '0' + index / 10;
    path[12] = '0' + index % 10;
}
