/* okgui UTF-8 and terminal cell widths. */
#define _XOPEN_SOURCE 700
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
