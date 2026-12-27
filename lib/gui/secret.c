/*
 * okgui secrets: the text of a password field (gui.h, GUI_SECRET). The bytes
 * live in one fixed array, never in a reallocated buffer that would leave
 * copies behind, and are cleared with writes the compiler keeps. The field
 * edits at its end only and shows one dot per character; it has no selection
 * and no input method (its widget kind is not GUI_ENTRY).
 */
#include "gui.h"

void gui_wipe(void* data, size_t length)
{
    volatile unsigned char* bytes = data;
    while (length--)
    {
        *bytes++ = 0;
    }
}

void gui_secret_clear(gui_secret* secret)
{
    gui_wipe(secret->bytes, sizeof(secret->bytes));
    secret->length = secret->overflow = 0;
}

int gui_secret_equal(const gui_secret* a, const gui_secret* b)
{
    unsigned char difference = a->overflow || b->overflow || a->length != b->length;
    for (size_t index = 0; index < sizeof(a->bytes); ++index)
    {
        difference |= (unsigned char)a->bytes[index] ^ (unsigned char)b->bytes[index];
    }
    return !difference;
}

int gui_secret_key(gui_secret* secret, const gui_key* key)
{
    if (key->sym == GUI_KEY_CHAR && (key->mods & GUI_MOD_CTRL))
    {
        if (key->utf8[0] == 'u' || key->utf8[0] == 'U')
        {
            gui_secret_clear(secret);
            return 1;
        }
        return 0;
    }
    if (key->sym == GUI_KEY_CHAR && !(key->mods & GUI_MOD_ALT))
    {
        /* The built-in layout yields one ASCII byte per key. */
        if (key->utf8[0] && !key->utf8[1])
        {
            if (secret->length < GUI_SECRET_MAX)
            {
                secret->bytes[secret->length++] = key->utf8[0];
            }
            else if (secret->overflow < SIZE_MAX)
            {
                ++secret->overflow;
            }
        }
        return 1;
    }
    if (key->sym == GUI_KEY_BACKSPACE)
    {
        if (secret->overflow)
        {
            --secret->overflow;
        }
        else if (secret->length)
        {
            secret->bytes[--secret->length] = 0;
        }
        return 1;
    }
    return 0;
}
