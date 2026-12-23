/*
 * okgui text editing helpers (gui.h): cluster and word boundaries over
 * UTF-8, the shortcuts of the text fields, and the cleaning of pasted text.
 * Pure, so the hosted tests and the reference renderer run the same code.
 */
#include "gui.h"

#include <stdlib.h>
#include <string.h>

/* ---- clusters ------------------------------------------------------------ */

static int regional(uint32_t codepoint)
{
    return codepoint >= 0x1f1e6u && codepoint <= 0x1f1ffu;
}

/* Joins the cluster before it: marks, joiners, variation selectors, medial
 * and final jamo (all zero width) and the emoji skin tones. */
static int extends(uint32_t codepoint)
{
    return (codepoint && gui_wcwidth(codepoint) == 0) || (codepoint >= 0x1f3fbu && codepoint <= 0x1f3ffu);
}

size_t gui_cluster_next(const char* text, size_t length, size_t offset)
{
    uint32_t codepoint, next;
    if (offset >= length)
    {
        return length;
    }
    offset += gui_utf8_next(text + offset, length - offset, &codepoint);
    if (codepoint < 0x20u)
    {
        return offset; /* a newline or tab takes no mark */
    }
    if (regional(codepoint) && offset < length)
    {
        size_t used = gui_utf8_next(text + offset, length - offset, &next);
        if (regional(next))
        {
            offset += used; /* a flag is a pair */
        }
    }
    while (offset < length)
    {
        size_t used = gui_utf8_next(text + offset, length - offset, &next);
        if (!extends(next))
        {
            break;
        }
        offset += used;
        if (next == 0x200du && offset < length)
        {
            /* A joined emoji sequence continues with its next picture. */
            used = gui_utf8_next(text + offset, length - offset, &next);
            if (next >= 0x2190u && gui_wcwidth(next) > 0)
            {
                offset += used;
            }
        }
    }
    return offset;
}

size_t gui_cluster_floor(const char* text, size_t length, size_t offset)
{
    if (offset >= length)
    {
        return length;
    }
    /* An ASCII byte always starts a cluster; without one nearby, start 64
     * characters back, where the scan has resynchronised by the offset. */
    size_t start = offset;
    for (int steps = 0; start > 0 && steps < 64; ++steps)
    {
        if ((unsigned char)text[start] < 0x80u)
        {
            break;
        }
        do
        {
            --start;
        } while (start > 0 && ((unsigned char)text[start] & 0xc0u) == 0x80u);
    }
    for (;;)
    {
        size_t next = gui_cluster_next(text, length, start);
        if (next > offset)
        {
            return start;
        }
        start = next;
    }
}

size_t gui_cluster_previous(const char* text, size_t length, size_t offset)
{
    if (offset > length)
    {
        offset = length;
    }
    return offset ? gui_cluster_floor(text, length, offset - 1) : 0;
}

/* ---- words ---------------------------------------------------------------- */

enum word_class
{
    WORD_NEWLINE,
    WORD_SPACE,
    WORD_PUNCTUATION,
    WORD_LETTERS,
    WORD_KANA,
    WORD_IDEOGRAPHS
};

static enum word_class class_of(uint32_t c)
{
    if (c == '\n')
    {
        return WORD_NEWLINE;
    }
    if (c == ' ' || c == '\t' || c == 0xa0u || c == 0x3000u)
    {
        return WORD_SPACE;
    }
    if (c < 0x80u)
    {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'
                   ? WORD_LETTERS
                   : WORD_PUNCTUATION;
    }
    if ((c >= 0xa1u && c <= 0xbfu) || c == 0xd7u || c == 0xf7u || (c >= 0x2010u && c <= 0x205eu)
        || (c >= 0x3001u && c <= 0x3004u) || (c >= 0x3008u && c <= 0x3020u) || c == 0x3030u || c == 0x30fbu
        || (c >= 0xff01u && c <= 0xff0fu) || (c >= 0xff1au && c <= 0xff20u) || (c >= 0xff3bu && c <= 0xff40u)
        || (c >= 0xff5bu && c <= 0xff65u))
    {
        return WORD_PUNCTUATION;
    }
    if ((c >= 0x3041u && c <= 0x30ffu) || (c >= 0xff66u && c <= 0xff9fu))
    {
        return WORD_KANA;
    }
    if ((c >= 0x3005u && c <= 0x3007u) || (c >= 0x3400u && c <= 0x9fffu) || (c >= 0xf900u && c <= 0xfaffu)
        || (c >= 0x20000u && c <= 0x3fffdu))
    {
        return WORD_IDEOGRAPHS;
    }
    return WORD_LETTERS;
}

int gui_same_word(uint32_t first, uint32_t second)
{
    enum word_class class = class_of(first);
    return class != WORD_NEWLINE && class == class_of(second);
}

static uint32_t at(const char* text, size_t length, size_t offset)
{
    uint32_t codepoint;
    gui_utf8_next(text + offset, length - offset, &codepoint);
    return codepoint;
}

void gui_word_at(const char* text, size_t length, size_t offset, size_t* from, size_t* to)
{
    offset = gui_cluster_floor(text, length, offset);
    /* Behind the last word of a line: that word. */
    if ((offset == length || text[offset] == '\n') && offset > 0 && text[offset - 1] != '\n')
    {
        offset = gui_cluster_previous(text, length, offset);
    }
    *from = *to = offset;
    if (offset >= length || text[offset] == '\n')
    {
        return;
    }
    uint32_t start = at(text, length, offset);
    *to = gui_cluster_next(text, length, offset);
    while (*to < length && gui_same_word(start, at(text, length, *to)))
    {
        *to = gui_cluster_next(text, length, *to);
    }
    while (*from > 0)
    {
        size_t previous = gui_cluster_previous(text, length, *from);
        if (!gui_same_word(start, at(text, length, previous)))
        {
            break;
        }
        *from = previous;
    }
}

/* ---- commands ---------------------------------------------------------------- */

int gui_edit_command(const gui_key* key)
{
    unsigned mods = key->mods & (GUI_MOD_SHIFT | GUI_MOD_CTRL | GUI_MOD_ALT);
    if (key->sym == GUI_KEY_INSERT)
    {
        return mods == GUI_MOD_SHIFT ? GUI_EDIT_PASTE : mods == GUI_MOD_CTRL ? GUI_EDIT_COPY : GUI_EDIT_NONE;
    }
    if (key->sym == GUI_KEY_DELETE)
    {
        return mods == GUI_MOD_SHIFT ? GUI_EDIT_CUT : GUI_EDIT_NONE;
    }
    if (key->sym != GUI_KEY_CHAR || !(mods & GUI_MOD_CTRL) || (mods & GUI_MOD_ALT) || key->utf8[1])
    {
        return GUI_EDIT_NONE;
    }
    int shift = (mods & GUI_MOD_SHIFT) != 0;
    char letter = key->utf8[0];
    if (letter >= 'A' && letter <= 'Z')
    {
        letter = (char)(letter - 'A' + 'a');
    }
    if (letter == 'z')
    {
        return shift ? GUI_EDIT_REDO : GUI_EDIT_UNDO;
    }
    if (shift)
    {
        return GUI_EDIT_NONE;
    }
    switch (letter)
    {
        case 'a':
            return GUI_EDIT_ALL;
        case 'c':
            return GUI_EDIT_COPY;
        case 'x':
            return GUI_EDIT_CUT;
        case 'v':
            return GUI_EDIT_PASTE;
        case 'y':
            return GUI_EDIT_REDO;
        default:
            return GUI_EDIT_NONE;
    }
}

/* ---- pasted text ---------------------------------------------------------------- */

char* gui_clean_text(const char* text, size_t length, int single_line, size_t* out_length)
{
    *out_length = 0;
    if (length > ((size_t)-1 - 1) / 3)
    {
        return NULL;
    }
    char* out = malloc(3 * length + 1); /* a bad byte becomes three */
    if (!out)
    {
        return NULL;
    }
    if (single_line) /* the line end of a whole copied line */
    {
        while (length && (text[length - 1] == '\n' || text[length - 1] == '\r'))
        {
            --length;
        }
    }
    size_t used = 0;
    for (size_t offset = 0; offset < length;)
    {
        uint32_t codepoint;
        size_t start = offset;
        offset += gui_utf8_next(text + offset, length - offset, &codepoint);
        if (codepoint == '\r')
        {
            if (offset < length && text[offset] == '\n')
            {
                ++offset;
            }
            codepoint = '\n';
        }
        if (codepoint == 0xfeffu && start == 0)
        {
            continue; /* a byte order mark */
        }
        if (codepoint == '\n' || codepoint == '\t')
        {
            out[used++] = single_line ? ' ' : (char)codepoint;
            continue;
        }
        if (codepoint < 0x20u || (codepoint >= 0x7fu && codepoint < 0xa0u))
        {
            continue; /* controls never enter a document */
        }
        used += (size_t)gui_utf8_encode(codepoint, out + used);
    }
    out[used] = 0;
    *out_length = used;
    return out;
}
