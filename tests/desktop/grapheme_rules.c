/* Independent hosted check against the Unicode 18.0.0 implementation in
 * the pinned utf8proc port. See docs/DESKTOP_APPS.md for the build. */
#include "gui.h"
#include "utf8proc.h"

#include <stdio.h>
#include <string.h>

int main(void)
{
    if (strcmp(utf8proc_version(), "2.12.0") || strcmp(utf8proc_unicode_version(), "18.0.0"))
    {
        return 2;
    }
    /* Every four-scalar sequence over representatives of the UAX #29
     * classes, including overlapping InCB, GCB and emoji properties. */
    static const uint32_t sample[] = {'x',     '\r',    '\n',    0,      0x300,  0x600,   0x0903, 0x200c, 0x200d,
                                      0x1100,  0x1161,  0x11a8,  0xac00, 0xac01, 0x915,   0x94d,  0x93c,  0x200b,
                                      0x1f1e6, 0x1f600, 0x1f3fb, 0xfe0f, 0x2067, 0xe0100, 0x1fae8};
    const unsigned n = sizeof(sample) / sizeof(*sample);
    unsigned checks = 0;
    for (unsigned i = 0; i < n * n * n * n; i++)
    {
        uint16_t state = 0;
        int32_t ref = 0;
        uint32_t prev = 0;
        char text[16];
        size_t length = 0, boundaries[5] = {0}, count = 1;
        for (unsigned a = i, j = 0; j < 4; j++, a /= n)
        {
            uint32_t cp = sample[a % n];
            int split = gui_grapheme_feed(&state, cp);
            if (j)
            {
                if (split != utf8proc_grapheme_break_stateful(prev, cp, &ref))
                {
                    fprintf(stderr, "Sequence %u disagrees before scalar %u\n", i, j);
                    return 1;
                }
                if (split)
                {
                    boundaries[count++] = length;
                }
                ++checks;
            }
            length += (size_t)gui_utf8_encode(cp, text + length);
            prev = cp;
        }
        boundaries[count] = length;
        for (size_t k = 0; k < count; k++)
        {
            size_t start = boundaries[k], end = boundaries[k + 1];
            if (gui_cluster_next(text, length, start) != end || gui_cluster_previous(text, length, end) != start)
            {
                fprintf(stderr, "Sequence %u disagrees at bytes %zu..%zu\n", i, start, end);
                return 1;
            }
        }
    }
    printf("Unicode %s: %u boundaries agree\n", utf8proc_unicode_version(), checks);
    return 0;
}
