/* Exercise every residual row length, including changes in the last block
 * and in the tail. A stale snapshot could hide damage on the next pass. */
#include "view.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void check(int cols)
{
    vt grid;
    assert(!vt_init(&grid, cols, 2));
    grid.cursor_visible = 0;
    term_view view =
        {.cols = cols, .rows = 2, .cell_width = 8, .cell_height = 16, .width = cols * 8 + 100, .height = 160};
    term_select selection = {0};
    term_picture picture = {.cells = calloc(2 * cols, sizeof(vt_cell))};
    assert(picture.cells);
    gui_damage damage = {0};
    term_view_damage(&view, &grid, 0, &selection, &picture, &damage);
    assert(damage.count);
    for (int col = 0; col < cols; ++col)
    {
        vt_cell* cell = &grid.screen[cols + col];
        if (col % 2)
        {
            cell->codepoint = 'Z';
        }
        else
        {
            cell->reserved ^= 1;
        }
        damage.count = 0;
        term_view_damage(&view, &grid, 0, &selection, &picture, &damage);
        assert(damage.count == 1);
        assert(damage.rects[0].x == GUI_CONTENT_X + TERM_PAD + col * 8);
        assert(damage.rects[0].width == 8);
        assert(!memcmp(grid.screen, picture.cells, 2 * cols * sizeof(*cell)));
        damage.count = 0;
        term_view_damage(&view, &grid, 0, &selection, &picture, &damage);
        assert(!damage.count);
    }
    free(picture.cells);
    vt_free(&grid);
}

int main(void)
{
    for (int cols = 2; cols <= 17; ++cols)
    {
        check(cols);
    }
    check(79);
    check(80);
    check(VT_MAX_COLS);
}
