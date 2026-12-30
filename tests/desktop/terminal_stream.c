/* PTY bytes may stop anywhere, even within a glyph, escape or CR LF. */
#include "../../apps/gui/terminal/vt.h"

#include <time.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void send_text(vt* grid, const char* text)
{
    vt_write(grid, (const uint8_t*)text, strlen(text));
}

static void compare(const vt* live, const vt* quiet)
{
    assert(live->cols == quiet->cols && live->rows == quiet->rows && live->bytes == quiet->bytes);
    assert(live->history_count == quiet->history_count && live->history_total == quiet->history_total);
    assert(live->x == quiet->x && live->y == quiet->y && live->wrap_pending == quiet->wrap_pending);
    for (int i = -quiet->history_count; i < quiet->rows; i++)
    {
        long long n = (long long)quiet->history_total + i;
        assert(!memcmp(vt_line(live, n), vt_line(quiet, n), quiet->cols * sizeof(vt_cell)));
    }
}

static void interleave(int phase)
{
    vt live, quiet;
    assert(!vt_init(&live, 11, 5) && !vt_init(&quiet, 11, 5));
    for (int i = 0; i < 18; i++)
    {
        const char* text = "a 中b e\314\201文  12界3456\r\n";
        send_text(&quiet, text);
        for (int j = 0; text[j]; j++)
        {
            vt_write(&live, (const uint8_t*)text + j, 1);
            if ((i + j + phase) % 5 == 0)
            {
                assert(!vt_resize(&live, 5 + (i + j * 7 + phase) % 13, 3 + (i + j) % 6));
            }
        }
    }
    assert(!vt_resize(&live, 12, 6) && !vt_resize(&quiet, 12, 6));
    compare(&live, &quiet);
    /* The alternate grid is coordinate based. Only compare output inside
     * the retained rectangle, including a cursor exactly at the new edge. */
    const char* enter = "\033[?1049h\033[H中文ab";
    send_text(&live, enter);
    assert(!vt_resize(&live, 6, 5));
    send_text(&live, "文");
    assert(!vt_resize(&quiet, 6, 5));
    send_text(&quiet, enter);
    send_text(&quiet, "文");
    compare(&live, &quiet);
    send_text(&live, "\033[?1049lmore");
    send_text(&quiet, "\033[?1049lmore");
    compare(&live, &quiet);
    vt_free(&live);
    vt_free(&quiet);

    /* Start a fresh ring so both grids evict the same hard lines.
     * Wrapped rows evicted at different widths have different physical counts. */
    assert(!vt_init(&live, 11, 5) && !vt_init(&quiet, 11, 5));
    for (int i = 0; i < VT_SCROLLBACK + 12; i++)
    {
        char row[32];
        snprintf(row, sizeof(row), "%03d界\r\n", i);
        send_text(&quiet, row);
        send_text(&live, row);
        assert(!vt_resize(&live, 6 + (i + phase) % 11, 5));
    }
    assert(!vt_resize(&live, 9, 5) && !vt_resize(&quiet, 9, 5));
    assert(live.history_count == VT_SCROLLBACK);
    compare(&live, &quiet);
    vt_free(&live);
    vt_free(&quiet);
}

static void stream(int binary)
{
    vt grid;
    assert(!vt_init(&grid, 80, 24));
    vt_cell *storage = grid.storage, *history = grid.history, *alternate = grid.alternate;
    uint8_t chunk[2048];
    for (unsigned i = 0; i < sizeof(chunk); i++)
    {
        chunk[i] = binary ? (uint8_t)i : 'x';
    }
    clock_t start = clock();
    for (int i = 0; i < 8192; i++)
    {
        vt_write(&grid, chunk, sizeof(chunk));
        assert(
            grid.history_count <= VT_SCROLLBACK && grid.x >= 0 && grid.x < grid.cols && grid.y >= 0
            && grid.y < grid.rows
        );
        assert(grid.storage == storage && grid.history == history && grid.alternate == alternate);
    }
    assert(grid.bytes == 16 * 1024 * 1024 && grid.history_count == VT_SCROLLBACK);
    printf(
        "terminal 16 MiB %s: %lu grid bytes, %.3f CPU seconds\n",
        binary ? "binary" : "line",
        (unsigned long)(sizeof(vt_cell) * grid.cols * (3 * grid.rows + VT_SCROLLBACK)),
        (double)(clock() - start) / CLOCKS_PER_SEC
    );
    vt_free(&grid);
}

int main(void)
{
    for (int phase = 0; phase < 13; phase++)
    {
        interleave(phase);
    }
    stream(0);
    stream(1);
}
