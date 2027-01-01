#include "pairs.h"

#include "random.h"

#include <string.h>

static void spawn(grid* g)
{
    int empty[16], n = 0;
    for (int i = 0; i < 16; i++)
    {
        if (!g->tile[i])
        {
            empty[n++] = i;
        }
    }
    int slot = empty[pick(&g->seed, n)];
    g->tile[slot] = pick(&g->seed, 10) ? 2 : 4;
}

grid start_pairs(uint32_t seed)
{
    grid g = {.seed = seed};
    spawn(&g);
    spawn(&g);
    return g;
}

static int cell(enum direction d, int line, int offset)
{
    if (d == RIGHT || d == DOWN)
    {
        offset = 3 - offset;
    }
    return d == LEFT || d == RIGHT ? line * 4 + offset : offset * 4 + line;
}

bool slide(grid* g, enum direction d)
{
    grid next = {.score = g->score, .seed = g->seed};
    for (int line = 0; line < 4; line++)
    {
        int written = 0;
        unsigned pending = 0;
        for (int i = 0; i < 4; i++)
        {
            unsigned v = g->tile[cell(d, line, i)];
            if (!v)
            {
                continue;
            }
            if (pending == v)
            {
                next.tile[cell(d, line, written++)] = v * 2;
                next.score += v * 2;
                pending = 0;
            }
            else
            {
                if (pending)
                {
                    next.tile[cell(d, line, written++)] = pending;
                }
                pending = v;
            }
        }
        if (pending)
        {
            next.tile[cell(d, line, written)] = pending;
        }
    }
    if (!memcmp(g->tile, next.tile, sizeof(g->tile)))
    {
        return false;
    }
    spawn(&next);
    *g = next;
    return true;
}

bool stuck(const grid* g)
{
    for (int i = 0; i < 16; i++)
    {
        unsigned v = g->tile[i];
        if (!v || (i % 4 && v == g->tile[i - 1]) || (i >= 4 && v == g->tile[i - 4]))
        {
            return false;
        }
    }
    return true;
}
