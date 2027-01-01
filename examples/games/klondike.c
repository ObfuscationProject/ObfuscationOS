#include "klondike.h"

#include "random.h"

#include <string.h>

table deal(uint32_t seed)
{
    table t = {0};
    uint8_t deck[52];
    for (int i = 0; i < 52; i++)
    {
        int j = pick(&seed, i + 1);
        if (j != i)
        {
            deck[i] = deck[j];
        }
        deck[j] = i;
    }
    int n = 52;
    for (int row = 0; row < 7; row++)
    {
        for (int col = row; col < 7; col++)
        {
            pile* p = &t.piles[COLUMN + col];
            p->cards[p->size++] = deck[--n];
            p->hidden = col;
        }
    }
    memcpy(t.piles[STOCK].cards, deck, n);
    t.piles[STOCK].size = n;
    return t;
}

int collected(const table* t)
{
    int n = 0;
    for (int i = BASE; i < COLUMN; i++)
    {
        n += t->piles[i].size;
    }
    return n;
}

unsigned card_score(const table* t)
{
    int n = collected(t);
    return n * 10 + (n == 52 && t->moves < 500 ? 500 - t->moves : 0);
}

bool draw_stock(table* t)
{
    pile *stock = &t->piles[STOCK], *waste = &t->piles[WASTE];
    if (stock->size)
    {
        waste->cards[waste->size++] = stock->cards[--stock->size];
    }
    else if (waste->size)
    {
        while (waste->size)
        {
            stock->cards[stock->size++] = waste->cards[--waste->size];
        }
    }
    else
    {
        return false;
    }
    t->moves++;
    return true;
}

bool transfer(table* t, int from, int count, int to)
{
    if (from < WASTE || from >= PILES || to < BASE || to >= PILES || from == to || count < 1 || collected(t) == 52)
    {
        return false;
    }
    pile *a = &t->piles[from], *b = &t->piles[to];
    /* Only the tableau builds runs. Its entire exposed suffix is in order. */
    if (count > a->size - a->hidden || (from < COLUMN && count != 1))
    {
        return false;
    }
    int first = a->cards[a->size - count];
    if (to < COLUMN)
    {
        if (count != 1 || suit(first) != to - BASE || rank(first) != b->size + 1)
        {
            return false;
        }
    }
    else if (b->size)
    {
        int last = top(b);
        if (rank(first) + 1 != rank(last) || suit(first) % 2 == suit(last) % 2)
        {
            return false;
        }
    }
    else if (rank(first) != 13)
    {
        return false;
    }
    a->size -= count;
    memcpy(b->cards + b->size, a->cards + a->size, count);
    b->size += count;
    if (a->size && a->size == a->hidden)
    {
        a->hidden--;
    }
    t->moves++;
    return true;
}

/* The hosted player finishes each shuffle with ordinary moves. */
const uint16_t deals[DEALS] = {
    2,   4,   6,   13,  17,  20,  25,  26,  28,  37,  38,  39,  50,  58,  62,  63,  66,  71,  72,  75,  78,  84,
    85,  88,  89,  93,  95,  100, 102, 105, 109, 111, 112, 116, 122, 124, 125, 126, 127, 130, 131, 135, 138, 141,
    142, 146, 148, 163, 165, 169, 171, 178, 180, 186, 194, 198, 209, 210, 213, 214, 223, 225, 233, 234, 237, 238,
    240, 241, 243, 247, 249, 251, 258, 260, 265, 269, 273, 279, 282, 290, 297, 298, 300, 301, 306, 308, 311, 317,
    320, 323, 324, 328, 341, 342, 357, 358, 361, 367, 375, 394, 396, 397, 415, 419, 420, 421, 422, 423, 425, 426,
    429, 432, 435, 439, 443, 446, 447, 449, 452, 456, 461, 463, 464, 466, 467, 474, 475, 476,
};
