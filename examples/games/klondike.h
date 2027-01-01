#ifndef GAMES_KLONDIKE_H
#define GAMES_KLONDIKE_H
#include <stdbool.h>
#include <stdint.h>

enum
{
    STOCK,
    WASTE,
    BASE,
    COLUMN = BASE + 4,
    PILES = COLUMN + 7
};

typedef struct
{
    uint8_t cards[24];
    int size, hidden;
} pile;

typedef struct
{
    pile piles[PILES];
    unsigned moves;
} table;

static inline int suit(int card)
{
    return card / 13;
}

static inline int rank(int card)
{
    return card % 13 + 1;
}

static inline int top(const pile* p)
{
    return p->size ? p->cards[p->size - 1] : -1;
}

table deal(uint32_t seed);
bool draw_stock(table* t);
bool transfer(table* t, int from, int count, int to);
int collected(const table* t);
unsigned card_score(const table* t);

enum
{
    DEALS = 128
};

extern const uint16_t deals[DEALS];
#endif
