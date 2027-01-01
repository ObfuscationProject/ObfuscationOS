#ifndef GAMES_PAIRS_H
#define GAMES_PAIRS_H
#include <stdbool.h>
#include <stdint.h>

enum direction
{
    LEFT,
    RIGHT,
    UP,
    DOWN
};

typedef struct
{
    unsigned tile[16], score;
    uint32_t seed;
} grid;

grid start_pairs(uint32_t seed);
bool slide(grid* g, enum direction d);
bool stuck(const grid* g);
#endif
