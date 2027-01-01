/*
 * okgui preedit: the text an input method is composing, shown inline in the
 * focused field before it is part of the text (gui.h, "input methods").
 * Independent of Wayland; textinput.c carries it over zwp_text_input_v3.
 */
#include "gui.h"

#include <stdlib.h>
#include <string.h>

void gui_preedit_set(gui_preedit* preedit, const gui_text_edit* edit)
{
    /* Longer than anyone composes: cut at a character. */
    size_t length = edit->preedit_length;
    if (length >= sizeof(preedit->text))
    {
        length = gui_cluster_floor(edit->preedit, length, sizeof(preedit->text) - 1);
    }
    if (length)
    {
        memcpy(preedit->text, edit->preedit, length);
    }
    preedit->text[length] = 0;
    preedit->length = length;
    preedit->begin = edit->begin < 0 ? -1 : (int)gui_cluster_floor(preedit->text, length, (size_t)edit->begin);
    preedit->end = edit->end < 0 ? -1 : (int)gui_cluster_floor(preedit->text, length, (size_t)edit->end);
}

char* gui_preedit_splice(const gui_preedit* preedit, const char* text, size_t length, size_t caret)
{
    char* joined = malloc(length + preedit->length + 1);
    if (!joined)
    {
        return NULL;
    }
    memcpy(joined, text, caret);
    memcpy(joined + caret, preedit->text, preedit->length);
    memcpy(joined + caret + preedit->length, text + caret, length - caret);
    joined[length + preedit->length] = 0;
    return joined;
}

int gui_preedit_draw(
    const gui_preedit* preedit,
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int top,
    int height,
    const char* joined,
    size_t length,
    size_t caret
)
{
    int from = gui_text_caret_x(fonts, joined, length, caret);
    int to = gui_text_caret_x(fonts, joined, length, caret + preedit->length);
    if (from > to)
    {
        int tmp = from;
        from = to;
        to = tmp;
    }
    gui_fill(canvas, x + from, top + height - 1, to - from, 1, preedit->dark ? OK_THEME_PAPER_HI : GUI_TEXT);
    return preedit->begin < 0 ? -1 : gui_text_caret_x(fonts, joined, length, caret + (size_t)preedit->begin);
}

void gui_ui_text_reset(gui_ui* ui)
{
    if (ui->preedit.length)
    {
        ui->dirty = 1;
    }
    ui->preedit.length = 0;
    ui->preedit.text[0] = 0;
    ++ui->text_field;
}
