#include "mines.h"

#include "random.h"

#include <stdlib.h>

static bool near_cell(int a, int b)
{
    return abs(a % SIDE - b % SIDE) <= 1 && abs(a / SIDE - b / SIDE) <= 1;
}

static void plant(field* f, int first)
{
    int pool[CELLS], n = 0;
    for (int i = 0; i < CELLS; i++)
    {
        if (!near_cell(first, i))
        {
            pool[n++] = i;
        }
    }
    for (int i = 0; i < MINES; i++)
    {
        int slot = pick(&f->seed, n);
        int mine = pool[slot];
        pool[slot] = pool[--n];
        f->board[mine].mine = true;
        for (int j = 0; j < CELLS; j++)
        {
            if (j != mine && near_cell(mine, j))
            {
                f->board[j].adjacent++;
            }
        }
    }
}

static void reveal(field* f, int i)
{
    square* s = &f->board[i];
    if (s->open || s->flag || f->lost)
    {
        return;
    }
    s->open = true;
    if (s->mine)
    {
        f->lost = true;
        return;
    }
    f->cleared++;
    if (!s->adjacent)
    {
        for (int j = 0; j < CELLS; j++)
        {
            if (near_cell(i, j))
            {
                reveal(f, j);
            }
        }
    }
}

bool sweep(field* f, int i, bool mark)
{
    if (i < 0 || i >= CELLS || f->lost || f->cleared == CELLS - MINES)
    {
        return false;
    }
    square* s = &f->board[i];
    if (mark)
    {
        if (s->open || (!s->flag && f->flags == MINES))
        {
            return false;
        }
        s->flag = !s->flag;
        f->flags += s->flag ? 1 : -1;
        return true;
    }
    int before = f->cleared;
    if (s->flag)
    {
        return false;
    }
    if (!before)
    {
        plant(f, i);
    }
    if (s->open)
    {
        int marked = 0;
        for (int j = 0; j < CELLS; j++)
        {
            if (f->board[j].flag && near_cell(i, j))
            {
                marked++;
            }
        }
        if (marked != s->adjacent)
        {
            return false;
        }
        for (int j = 0; j < CELLS; j++)
        {
            if (near_cell(i, j))
            {
                reveal(f, j);
            }
        }
    }
    else
    {
        reveal(f, i);
    }
    if (f->cleared == before && !f->lost)
    {
        return false;
    }
    f->turns++;
    return true;
}

unsigned mine_score(const field* f)
{
    return f->cleared == CELLS - MINES ? 200 - f->turns : f->cleared;
}
