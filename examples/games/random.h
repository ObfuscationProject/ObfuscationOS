#ifndef GAMES_RANDOM_H
#define GAMES_RANDOM_H

#include <stdint.h>

/* A deal and an undo must replay identically on every target. */
static inline unsigned pick(uint32_t* seed, unsigned count)
{
    uint32_t x = *seed ? *seed : 1;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *seed = x;
    return x % count;
}
#endif
