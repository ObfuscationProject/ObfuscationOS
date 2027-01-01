#include "history.h"
#include "klondike.h"
#include "mines.h"
#include "pairs.h"
#include "random.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static uint32_t rng = 73991;

static void test_mines(void)
{
    field flags = {.seed = 97};
    for (int i = 0; i < MINES; i++)
    {
        assert(sweep(&flags, i, true));
    }
    assert(!sweep(&flags, MINES, true));
    assert(!sweep(&flags, 0, false) && flags.seed == 97);
    assert(sweep(&flags, 0, true) && sweep(&flags, 0, false));
    for (int first = 0; first < CELLS; first++)
    {
        field f = {.seed = 100 + first};
        assert(sweep(&f, first, false));
        assert(!f.lost && f.board[first].open && !f.board[first].adjacent);
        int mines = 0;
        for (int i = 0; i < CELLS; i++)
        {
            int n = 0;
            for (int j = 0; j < CELLS; j++)
            {
                if (j != i && f.board[j].mine && abs(j / SIDE - i / SIDE) <= 1 && abs(j % SIDE - i % SIDE) <= 1)
                {
                    n++;
                }
            }
            assert(n == f.board[i].adjacent);
            mines += f.board[i].mine;
        }
        assert(mines == MINES);
        field random = f;
        for (int step = 0; step < 200; step++)
        {
            int i = pick(&rng, CELLS);
            sweep(&random, i, pick(&rng, 2));
            int open = 0, marks = 0, bombs = 0;
            for (int j = 0; j < CELLS; j++)
            {
                square s = random.board[j];
                assert(!(s.open && s.flag));
                open += s.open && !s.mine;
                marks += s.flag;
                bombs += s.open && s.mine;
            }
            assert(open == random.cleared && marks == random.flags && bombs == random.lost);
        }
        for (int i = 0; i < CELLS; i++)
        {
            if (!f.board[i].mine && !f.board[i].open)
            {
                assert(sweep(&f, i, false));
            }
        }
        assert(!f.lost && f.cleared == CELLS - MINES && mine_score(&f) > 100);
        assert(!sweep(&f, first, true));
    }

    field wrong = {.cleared = 1};
    wrong.board[0] = (square){.open = true, .adjacent = 1};
    wrong.board[1].mine = true;
    assert(!sweep(&wrong, 0, false));
    assert(sweep(&wrong, SIDE, true));
    assert(sweep(&wrong, 0, false) && wrong.lost);
    assert(!sweep(&wrong, SIDE, true) && !sweep(&wrong, 2, false));

    field chord = {.seed = 43};
    assert(sweep(&chord, 0, false));
    for (int i = 0; i < CELLS; i++)
    {
        if (chord.board[i].mine)
        {
            assert(sweep(&chord, i, true));
        }
    }
    int before = chord.cleared;
    for (int i = 0; i < CELLS; i++)
    {
        if (chord.board[i].open)
        {
            sweep(&chord, i, false);
        }
    }
    assert(!chord.lost && chord.cleared > before);
}

static unsigned sum(const grid* g)
{
    unsigned total = 0;
    for (int i = 0; i < 16; i++)
    {
        unsigned n = g->tile[i];
        assert(!n || (!(n & (n - 1)) && n >= 2));
        total += n;
    }
    return total;
}

static void test_pairs(void)
{
    grid g = {.tile = {2, 2, 2, 2, 4, 0, 4, 8, 1024, 1024}, .seed = 200};
    assert(slide(&g, LEFT));
    assert(g.tile[0] == 4 && g.tile[1] == 4 && g.tile[4] == 8 && g.tile[5] == 8);
    assert(g.tile[8] == 2048 && g.score == 2064);
    grid triple = {.tile = {4, 2, 2}, .seed = 123};
    assert(slide(&triple, RIGHT) && triple.tile[3] == 4 && triple.tile[2] == 4 && triple.score == 4);
    grid vertical = {.tile = {[4] = 8, [8] = 8, [12] = 8}, .seed = 53};
    assert(slide(&vertical, UP) && vertical.tile[0] == 16 && vertical.tile[4] == 8 && vertical.score == 16);
    grid full = {.tile = {2, 4, 2, 4, 4, 2, 4, 2, 2, 4, 2, 4, 4, 2, 4, 2}, .seed = 33};
    assert(stuck(&full));
    for (int d = LEFT; d <= DOWN; d++)
    {
        assert(!slide(&full, d));
    }
    assert(full.seed == 33 && full.score == 0);
    full.tile[0] = 4;
    assert(!stuck(&full) && slide(&full, DOWN) && full.tile[4] == 8);
    int ended = 0;
    for (unsigned seed = 1; seed <= 200; seed++)
    {
        g = start_pairs(seed);
        for (int step = 0; step < 1500 && !stuck(&g); step++)
        {
            grid old = g, replay = g;
            int d = pick(&rng, 4);
            if (slide(&g, d))
            {
                unsigned delta = sum(&g) - sum(&old);
                assert((delta == 2 || delta == 4) && g.score >= old.score);
                assert(slide(&replay, d) && !memcmp(&replay, &g, sizeof(g)));
            }
            else
            {
                assert(!memcmp(&old, &g, sizeof(g)));
            }
        }
        ended += stuck(&g);
    }
    assert(ended == 200);
}

static void check_cards(const table* t)
{
    bool seen[52] = {0};
    int total = 0;
    for (int i = 0; i < PILES; i++)
    {
        const pile* p = &t->piles[i];
        assert(p->size >= 0 && p->size <= 24 && p->hidden >= 0 && p->hidden <= 6);
        assert(!p->hidden || (i >= COLUMN && p->hidden < p->size));
        for (int j = 0; j < p->size; j++)
        {
            int c = p->cards[j];
            assert(c < 52 && !seen[c]);
            seen[c] = true;
            total++;
            if (i >= BASE && i < COLUMN)
            {
                assert(suit(c) == i - BASE && rank(c) == j + 1);
            }
            if (i >= COLUMN && j > p->hidden)
            {
                int prev = p->cards[j - 1];
                assert(rank(c) + 1 == rank(prev) && suit(c) % 2 != suit(prev) % 2);
            }
        }
    }
    assert(total == 52);
}

/* Try exposed cards on their foundations, then whole runs and the waste.
 * A successful replay is a witness, a failed replay would be inconclusive. */
static bool advance(table* t)
{
    for (int i = WASTE; i < PILES; i++)
    {
        if (i >= BASE && i < COLUMN)
        {
            continue;
        }
        int c = top(&t->piles[i]);
        if (c >= 0 && transfer(t, i, 1, BASE + suit(c)))
        {
            return true;
        }
    }
    for (int i = COLUMN; i < PILES; i++)
    {
        pile* p = &t->piles[i];
        int n = p->size - p->hidden;
        for (int j = COLUMN; j < PILES; j++)
        {
            if ((p->hidden || t->piles[j].size) && transfer(t, i, n, j))
            {
                return true;
            }
        }
    }
    for (int j = COLUMN; j < PILES; j++)
    {
        if (transfer(t, WASTE, 1, j))
        {
            return true;
        }
    }
    return false;
}

static void test_cards(void)
{
    for (int i = 0; i < DEALS; i++)
    {
        assert(deals[i] && (!i || deals[i] > deals[i - 1]));
        table t = deal(deals[i]);
        check_cards(&t);
        assert(t.piles[STOCK].size == 24);
        for (int j = COLUMN; j < PILES; j++)
        {
            assert(t.piles[j].hidden == j - COLUMN && t.piles[j].size == j - COLUMN + 1);
        }
        while (t.moves < 400 && collected(&t) < 52)
        {
            assert(advance(&t) || draw_stock(&t));
            check_cards(&t);
        }
        assert(collected(&t) == 52 && card_score(&t) > 520);
    }
    table t = deal(2);
    int first = top(&t.piles[STOCK]);
    for (int i = 0; i < 25; i++)
    {
        assert(draw_stock(&t));
    }
    assert(top(&t.piles[STOCK]) == first && !t.piles[WASTE].size);
    assert(!transfer(&t, STOCK, 1, COLUMN));
    assert(!transfer(&t, COLUMN + 6, 2, COLUMN));
    table sample = {0};
    sample.piles[COLUMN] = (pile){.cards = {0, 12, 24}, .size = 3, .hidden = 1};
    assert(transfer(&sample, COLUMN, 2, COLUMN + 1));
    assert(!sample.piles[COLUMN].hidden);
    assert(!transfer(&sample, COLUMN, 1, BASE + 1));
    assert(transfer(&sample, COLUMN, 1, BASE));
    assert(!transfer(&sample, BASE, 1, COLUMN));
    sample.piles[COLUMN] = (pile){.cards = {14}, .size = 1};
    assert(transfer(&sample, BASE, 1, COLUMN));
    for (int i = 0; i < 100; i++)
    {
        t = deal(pick(&rng, 100000));
        for (int step = 0; step < 2000; step++)
        {
            table old = t;
            int from = pick(&rng, PILES), to = pick(&rng, PILES), n = 1 + pick(&rng, 3);
            if (pick(&rng, 6) == 0)
            {
                draw_stock(&t);
            }
            else if (!transfer(&t, from, n, to))
            {
                assert(!memcmp(&old, &t, sizeof(t)));
            }
            check_cards(&t);
        }
    }
}

static void test_history(void)
{
    history h = {0};
    grid past[DEPTH], g = {0};
    for (unsigned seed = 1; seed <= DEPTH + 5; seed++)
    {
        g = start_pairs(seed);
        remember(&h, past, &g, sizeof(g));
    }
    for (unsigned seed = DEPTH + 5; seed > 5; seed--)
    {
        grid expected = start_pairs(seed);
        assert(restore(&h, past, &g, sizeof(g)));
        assert(!memcmp(&expected, &g, sizeof(g)));
    }
    assert(!restore(&h, past, &g, sizeof(g)));

    static table saved[DEPTH];
    table t = deal(2), initial = t;
    for (int i = 0; i < 25; i++)
    {
        remember(&h, saved, &t, sizeof(t));
        assert(draw_stock(&t));
    }
    assert(restore(&h, saved, &t, sizeof(t)) && t.piles[WASTE].size == 24);
    while (restore(&h, saved, &t, sizeof(t)))
    {
        check_cards(&t);
    }
    assert(!memcmp(&initial, &t, sizeof(t)));
}

int main(void)
{
    test_mines();
    test_pairs();
    test_cards();
    test_history();
    printf("Games passed, including %d complete Klondike deals\n", DEALS);
}
