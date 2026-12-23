/*
 * The candidate window's drawing: one page of candidates, numbered, the
 * highlighted one on ink, and the page's number (theme.h). Pure, so the
 * hosted reference renderer reproduces the guest's frames.
 */
#ifndef OK_IME_PANEL_H
#define OK_IME_PANEL_H

#include "engine.h"
#include "gui.h"

#define IME_FONT 17

typedef struct ime_panel
{
    gui_fontset* fonts; /* IME_FONT */
    gui_fontset* small; /* OK_THEME_FONT_STATUS */
} ime_panel;

/* What a press hits. */
enum
{
    IME_HIT_NONE = -1,
    IME_HIT_BACK = -2,
    IME_HIT_NEXT = -3
};

/* The window for the engine's candidates. */
void ime_panel_size(const ime_panel* panel, const ime_engine* engine, int* width, int* height);
void ime_panel_draw(const ime_panel* panel, const ime_engine* engine, gui_canvas* canvas);
/* The candidate at a point (its index), or one of IME_HIT_*. */
int ime_panel_hit(const ime_panel* panel, const ime_engine* engine, int width, int x, int y);

#endif
