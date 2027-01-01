/* okgui UTF-8 and terminal cell widths. */
#define _XOPEN_SOURCE 700
#include "grapheme_data.h"
#include "gui.h"

#include <locale.h>
#include <wchar.h>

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

int gui_wcwidth(uint32_t codepoint)
{
    int width = wcwidth((wchar_t)codepoint);
#ifdef __GLIBC__
    /* Hosted renderers start in glibc's ASCII-only C locale. */
    if (width < 0 && codepoint >= 0xa0)
    {
        static _Thread_local locale_t utf8;
        if (!utf8)
        {
            utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", 0);
        }
        if (utf8)
        {
            locale_t previous = uselocale(utf8);
            width = wcwidth((wchar_t)codepoint);
            uselocale(previous);
        }
    }
#endif
    return width;
}

static unsigned properties(uint32_t cp)
{
    if (cp >= 32 && cp < 127)
    {
        return GCB_OTHER;
    }
    if (cp >= 0xac00 && cp <= 0xd7a3)
    {
        return (cp - 0xac00) % 28 ? GCB_LVT : GCB_LV;
    }
    size_t low = 0, high = sizeof(grapheme_ranges) / sizeof(*grapheme_ranges);
    while (low + 1 < high)
    {
        size_t mid = (low + high) / 2;
        if (cp < (grapheme_ranges[mid] >> 8))
        {
            high = mid;
        }
        else
        {
            low = mid;
        }
    }
    return grapheme_ranges[low] & 255;
}

enum
{
    PICTURE = 64,
    STARTED = 128,
    AFTER_PICTURE = 256,
    JOIN_PICTURE = 512,
    AFTER_LINKER = 2048,
    ODD_FLAG = 4096
};

int gui_pictographic(uint32_t cp)
{
    return (properties(cp) & PICTURE) != 0;
}

/* UAX #29, extended grapheme clusters. Only GB9c, GB11 and GB12/13
 * need more context than the immediately preceding scalar. */
static int joins(unsigned state, unsigned props)
{
    unsigned a = state & 15, b = props & 15;
    if (a == GCB_CR && b == GCB_LF)
    {
        return 1;
    }
    if ((a >= GCB_CR && a <= GCB_CONTROL) || (b >= GCB_CR && b <= GCB_CONTROL))
    {
        return 0;
    }
    if (a == GCB_L && (b == GCB_L || b == GCB_V || b == GCB_LV || b == GCB_LVT))
    {
        return 1;
    }
    if ((a == GCB_LV || a == GCB_V) && (b == GCB_V || b == GCB_T))
    {
        return 1;
    }
    return ((a == GCB_LVT || a == GCB_T) && b == GCB_T) || b == GCB_EXTEND || b == GCB_ZWJ || b == GCB_SPACINGMARK
           || a == GCB_PREPEND || ((state & AFTER_LINKER) && ((props >> 4) & 3) == INCB_CONSONANT)
           || ((state & JOIN_PICTURE) && (props & PICTURE)) || ((state & ODD_FLAG) && b == GCB_REGIONAL_INDICATOR);
}

int gui_grapheme_feed(uint16_t* state, uint32_t cp)
{
    unsigned props = properties(cp), gcb = props & 15, incb = (props >> 4) & 3;
    int split = !*state || !joins(*state, props);
    unsigned prev = split ? 0 : *state;
    unsigned next = STARTED | gcb;
    if ((props & PICTURE) || (gcb == GCB_EXTEND && (prev & AFTER_PICTURE)))
    {
        next |= AFTER_PICTURE;
    }
    if (gcb == GCB_ZWJ && (prev & AFTER_PICTURE))
    {
        next |= JOIN_PICTURE;
    }
    if (incb == INCB_LINKER || (incb == INCB_EXTEND && (prev & AFTER_LINKER)))
    {
        next |= AFTER_LINKER;
    }
    if (gcb == GCB_REGIONAL_INDICATOR && !(prev & ODD_FLAG))
    {
        next |= ODD_FLAG;
    }
    *state = (uint16_t)next;
    return split;
}

size_t gui_cluster_next(const char* text, size_t length, size_t offset)
{
    if (offset >= length)
    {
        return length;
    }
    if ((unsigned char)text[offset] < 128 && offset + 1 < length && (unsigned char)text[offset + 1] < 128)
    {
        return offset + 1 + (text[offset] == '\r' && text[offset + 1] == '\n');
    }
    uint16_t state = 0;
    while (offset < length)
    {
        uint32_t cp;
        size_t used = gui_utf8_next(text + offset, length - offset, &cp);
        int first = !state;
        if (gui_grapheme_feed(&state, cp) && !first)
        {
            break;
        }
        offset += used;
    }
    return offset;
}

/* Reconstruct the same maximal subparts as the forward decoder even when
 * offset points into a malformed sequence. */
static size_t scalar_start(const char* text, size_t length, size_t offset, unsigned* props)
{
    size_t start = offset;
    while (start && offset - start < 3 && ((unsigned char)text[start] & 0xc0) == 0x80)
    {
        --start;
    }
    uint32_t cp;
    if (start + gui_utf8_next(text + start, length - start, &cp) <= offset)
    {
        start = offset;
        cp = GUI_REPLACEMENT;
    }
    *props = properties(cp);
    return start;
}

size_t gui_cluster_floor(const char* text, size_t length, size_t offset)
{
    if (offset >= length)
    {
        return length;
    }
    unsigned right;
    size_t start = scalar_start(text, length, offset, &right);
    /* Stop at a definite break, then replay with exact context. A fixed
     * lookbehind can lose a base, a linker or the parity of a flag run. */
    while (start)
    {
        unsigned left;
        size_t before = scalar_start(text, length, start - 1, &left);
        unsigned possible = left & 15;
        if ((left & 15) == GCB_ZWJ)
        {
            possible |= JOIN_PICTURE;
        }
        if ((left & 15) == GCB_REGIONAL_INDICATOR)
        {
            possible |= ODD_FLAG;
        }
        if (((left >> 4) & 3) == INCB_LINKER || ((left >> 4) & 3) == INCB_EXTEND)
        {
            possible |= AFTER_LINKER;
        }
        if (!joins(possible, right))
        {
            break;
        }
        start = before;
        right = left;
    }
    while (start < offset)
    {
        size_t next = gui_cluster_next(text, length, start);
        if (next > offset)
        {
            break;
        }
        start = next;
    }
    return start;
}

size_t gui_cluster_previous(const char* text, size_t length, size_t offset)
{
    offset = offset > length ? length : offset;
    return offset ? gui_cluster_floor(text, length, offset - 1) : 0;
}

size_t gui_cluster_ceil(const char* text, size_t length, size_t offset)
{
    size_t start = gui_cluster_floor(text, length, offset);
    return start < offset ? gui_cluster_next(text, length, start) : start;
}
