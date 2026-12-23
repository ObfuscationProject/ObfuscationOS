/* okgui UTF-8 and terminal cell widths. */
#include "gui.h"

void gui_utf8_reset(gui_utf8* state)
{
    state->value = 0;
    state->need = 0;
    state->seen = 0;
    state->lower = 0x80;
    state->upper = 0xbf;
}

/* Unicode 15, table 3-7: the second byte's range depends on the lead. */
static int start(gui_utf8* state, uint8_t byte, uint32_t* out)
{
    state->lower = 0x80;
    state->upper = 0xbf;
    if (byte < 0x80)
    {
        *out = byte;
        return 1;
    }
    if (byte >= 0xc2 && byte <= 0xdf)
    {
        state->need = 1;
        state->value = byte & 0x1fu;
    }
    else if (byte >= 0xe0 && byte <= 0xef)
    {
        state->need = 2;
        state->value = byte & 0x0fu;
        if (byte == 0xe0)
        {
            state->lower = 0xa0;
        }
        else if (byte == 0xed)
        {
            state->upper = 0x9f;
        }
    }
    else if (byte >= 0xf0 && byte <= 0xf4)
    {
        state->need = 3;
        state->value = byte & 0x07u;
        if (byte == 0xf0)
        {
            state->lower = 0x90;
        }
        else if (byte == 0xf4)
        {
            state->upper = 0x8f;
        }
    }
    else
    {
        *out = GUI_REPLACEMENT;
        return 1;
    }
    state->seen = 0;
    return 0;
}

int gui_utf8_feed(gui_utf8* state, uint8_t byte, uint32_t out[2])
{
    if (!state->need)
    {
        return start(state, byte, &out[0]);
    }
    if (byte < state->lower || byte > state->upper)
    {
        /* The maximal subpart so far is one U+FFFD; reconsider the byte. */
        state->need = 0;
        out[0] = GUI_REPLACEMENT;
        return 1 + start(state, byte, &out[1]);
    }
    state->lower = 0x80;
    state->upper = 0xbf;
    state->value = (state->value << 6) | (byte & 0x3fu);
    if (++state->seen < state->need)
    {
        return 0;
    }
    state->need = 0;
    out[0] = state->value;
    return 1;
}

size_t gui_utf8_next(const char* s, size_t length, uint32_t* codepoint)
{
    gui_utf8 state;
    gui_utf8_reset(&state);
    uint32_t out[2];
    for (size_t index = 0; index < length; ++index)
    {
        int produced = gui_utf8_feed(&state, (uint8_t)s[index], out);
        if (produced == 1 && !state.need)
        {
            *codepoint = out[0];
            return index + 1;
        }
        if (produced >= 1)
        {
            /* A malformed prefix ended before this byte. */
            *codepoint = GUI_REPLACEMENT;
            return index ? index : 1;
        }
    }
    *codepoint = GUI_REPLACEMENT; /* truncated sequence */
    return length ? length : 1;
}

int gui_utf8_encode(uint32_t codepoint, char out[4])
{
    if (codepoint > 0x10ffffu || (codepoint >= 0xd800u && codepoint <= 0xdfffu))
    {
        codepoint = GUI_REPLACEMENT;
    }
    if (codepoint < 0x80u)
    {
        out[0] = (char)codepoint;
        return 1;
    }
    if (codepoint < 0x800u)
    {
        out[0] = (char)(0xc0u | (codepoint >> 6));
        out[1] = (char)(0x80u | (codepoint & 0x3fu));
        return 2;
    }
    if (codepoint < 0x10000u)
    {
        out[0] = (char)(0xe0u | (codepoint >> 12));
        out[1] = (char)(0x80u | ((codepoint >> 6) & 0x3fu));
        out[2] = (char)(0x80u | (codepoint & 0x3fu));
        return 3;
    }
    out[0] = (char)(0xf0u | (codepoint >> 18));
    out[1] = (char)(0x80u | ((codepoint >> 12) & 0x3fu));
    out[2] = (char)(0x80u | ((codepoint >> 6) & 0x3fu));
    out[3] = (char)(0x80u | (codepoint & 0x3fu));
    return 4;
}

struct range
{
    uint32_t first, last;
};

/* Zero width: combining marks (general categories Mn, Me), Hangul medial
 * and final jamo, format controls and variation selectors. */
static const struct range zero_width[] = {
    {0x0300, 0x036f},   {0x0483, 0x0489},   {0x0591, 0x05bd},   {0x05bf, 0x05bf},   {0x05c1, 0x05c2},
    {0x05c4, 0x05c5},   {0x05c7, 0x05c7},   {0x0610, 0x061a},   {0x064b, 0x065f},   {0x0670, 0x0670},
    {0x06d6, 0x06dc},   {0x06df, 0x06e4},   {0x06e7, 0x06e8},   {0x06ea, 0x06ed},   {0x0900, 0x0902},
    {0x093a, 0x093a},   {0x093c, 0x093c},   {0x0941, 0x0948},   {0x094d, 0x094d},   {0x0951, 0x0957},
    {0x0e31, 0x0e31},   {0x0e34, 0x0e3a},   {0x0e47, 0x0e4e},   {0x1160, 0x11ff},   {0x1ab0, 0x1aff},
    {0x1dc0, 0x1dff},   {0x200b, 0x200f},   {0x202a, 0x202e},   {0x2060, 0x2064},   {0x20d0, 0x20ff},
    {0x302a, 0x302d},   {0x3099, 0x309a},   {0xd7b0, 0xd7ff},   {0xfe00, 0xfe0f},   {0xfe20, 0xfe2f},
    {0xfeff, 0xfeff},   {0x1d167, 0x1d169}, {0x1d17b, 0x1d182}, {0xe0001, 0xe0001}, {0xe0020, 0xe007f},
    {0xe0100, 0xe01ef},
};

/* East Asian Wide (W) and Fullwidth (F), Unicode 15.1 EastAsianWidth.txt,
 * merged into ranges; unassigned code points inside the CJK blocks count as
 * wide, as the file's @missing lines specify. */
static const struct range wide[] = {
    {0x1100, 0x115f},   {0x231a, 0x231b},   {0x2329, 0x232a},   {0x23e9, 0x23ec},   {0x23f0, 0x23f0},
    {0x23f3, 0x23f3},   {0x25fd, 0x25fe},   {0x2614, 0x2615},   {0x2648, 0x2653},   {0x267f, 0x267f},
    {0x2693, 0x2693},   {0x26a1, 0x26a1},   {0x26aa, 0x26ab},   {0x26bd, 0x26be},   {0x26c4, 0x26c5},
    {0x26ce, 0x26ce},   {0x26d4, 0x26d4},   {0x26ea, 0x26ea},   {0x26f2, 0x26f3},   {0x26f5, 0x26f5},
    {0x26fa, 0x26fa},   {0x26fd, 0x26fd},   {0x2705, 0x2705},   {0x270a, 0x270b},   {0x2728, 0x2728},
    {0x274c, 0x274c},   {0x274e, 0x274e},   {0x2753, 0x2755},   {0x2757, 0x2757},   {0x2795, 0x2797},
    {0x27b0, 0x27b0},   {0x27bf, 0x27bf},   {0x2b1b, 0x2b1c},   {0x2b50, 0x2b50},   {0x2b55, 0x2b55},
    {0x2e80, 0x303e},   {0x3041, 0x33ff},   {0x3400, 0x4dbf},   {0x4e00, 0x9fff},   {0xa000, 0xa4cf},
    {0xa960, 0xa97f},   {0xac00, 0xd7a3},   {0xf900, 0xfaff},   {0xfe10, 0xfe19},   {0xfe30, 0xfe6f},
    {0xff00, 0xff60},   {0xffe0, 0xffe6},   {0x16fe0, 0x16fe4}, {0x16ff0, 0x16ff1}, {0x17000, 0x18cff},
    {0x18d00, 0x18d08}, {0x1aff0, 0x1b2ff}, {0x1f004, 0x1f004}, {0x1f0cf, 0x1f0cf}, {0x1f18e, 0x1f18e},
    {0x1f191, 0x1f19a}, {0x1f200, 0x1f202}, {0x1f210, 0x1f23b}, {0x1f240, 0x1f248}, {0x1f250, 0x1f251},
    {0x1f260, 0x1f265}, {0x1f300, 0x1f320}, {0x1f32d, 0x1f335}, {0x1f337, 0x1f37c}, {0x1f37e, 0x1f393},
    {0x1f3a0, 0x1f3ca}, {0x1f3cf, 0x1f3d3}, {0x1f3e0, 0x1f3f0}, {0x1f3f4, 0x1f3f4}, {0x1f3f8, 0x1f43e},
    {0x1f440, 0x1f440}, {0x1f442, 0x1f4fc}, {0x1f4ff, 0x1f53d}, {0x1f54b, 0x1f54e}, {0x1f550, 0x1f567},
    {0x1f57a, 0x1f57a}, {0x1f595, 0x1f596}, {0x1f5a4, 0x1f5a4}, {0x1f5fb, 0x1f64f}, {0x1f680, 0x1f6c5},
    {0x1f6cc, 0x1f6cc}, {0x1f6d0, 0x1f6d2}, {0x1f6d5, 0x1f6d7}, {0x1f6dc, 0x1f6df}, {0x1f6eb, 0x1f6ec},
    {0x1f6f4, 0x1f6fc}, {0x1f7e0, 0x1f7eb}, {0x1f7f0, 0x1f7f0}, {0x1f90c, 0x1f93a}, {0x1f93c, 0x1f945},
    {0x1f947, 0x1f9ff}, {0x1fa70, 0x1fa7c}, {0x1fa80, 0x1fa88}, {0x1fa90, 0x1fabd}, {0x1fabf, 0x1fac5},
    {0x1face, 0x1fadb}, {0x1fae0, 0x1fae8}, {0x1faf0, 0x1faf8}, {0x20000, 0x2fffd}, {0x30000, 0x3fffd},
};

static int in_table(uint32_t codepoint, const struct range* table, size_t count)
{
    size_t low = 0, high = count;
    while (low < high)
    {
        size_t middle = (low + high) / 2;
        if (codepoint < table[middle].first)
        {
            high = middle;
        }
        else if (codepoint > table[middle].last)
        {
            low = middle + 1;
        }
        else
        {
            return 1;
        }
    }
    return 0;
}

int gui_wcwidth(uint32_t codepoint)
{
    if (codepoint == 0)
    {
        return 0;
    }
    if (codepoint < 0x20u || (codepoint >= 0x7fu && codepoint < 0xa0u))
    {
        return -1;
    }
    if (in_table(codepoint, zero_width, sizeof(zero_width) / sizeof(zero_width[0])))
    {
        return 0;
    }
    if (in_table(codepoint, wide, sizeof(wide) / sizeof(wide[0])))
    {
        return 2;
    }
    return 1;
}
