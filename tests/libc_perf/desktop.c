/* Load the shell's actual entries and invalidate an 80x24 terminal after keystrokes. */
#include "desktop.h"

#include "view.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv)
{
    assert(argc == 2);
    if (strcmp(argv[1], "typing"))
    {
        dk_entry* entries;
        int skipped;
        int count = dk_entries_read(argv[1], &entries, &skipped, NULL);
        assert(count > 0 && !skipped);
        for (int i = 1; i < count; i++)
        {
            assert(dk_entry_order(entries + i - 1, entries + i) < 0);
        }
        dk_entries_free(entries, count);
        free(entries);
        return 0;
    }
    vt grid;
    assert(!vt_init(&grid, 80, 24));
    term_view view = {.cols = 80, .rows = 24, .cell_width = 8, .cell_height = 16, .width = 700, .height = 480};
    term_picture picture = {.cells = calloc(80 * 24, sizeof(vt_cell))};
    assert(picture.cells);
    term_select selection = {0};
    gui_damage damage = {0};
    term_view_damage(&view, &grid, 0, &selection, &picture, &damage);
    for (int i = 0; i < 16; i++)
    {
        vt_write(&grid, (const uint8_t*)"a", 1);
        damage = (gui_damage){0};
        term_view_damage(&view, &grid, 0, &selection, &picture, &damage);
        assert(picture.cells[i].codepoint == 'a' && damage.count);
    }
    free(picture.cells);
    vt_free(&grid);
}
