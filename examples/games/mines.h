#ifndef GAMES_MINES_H
#define GAMES_MINES_H
#include <stdbool.h>
#include <stdint.h>

enum
{
    SIDE = 9,
    CELLS = SIDE * SIDE,
    MINES = 10
};

typedef struct
{
    bool mine, open, flag;
    int adjacent;
} square;

typedef struct
{
    square board[CELLS];
    uint32_t seed;
    int flags, cleared, turns;
    bool lost;
} field;

bool sweep(field* f, int index, bool mark);
unsigned mine_score(const field* f);
#endif
