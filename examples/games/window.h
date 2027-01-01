#ifndef GAMES_WINDOW_H
#define GAMES_WINDOW_H
#include <gui/gui.h>
#include <stdbool.h>

enum
{
    HEIGHT = 400,
    HEADER = 52,
    FOOT = 372,
    BOARD = 288,
    BX = 20,
    BY = 68
};

typedef struct
{
    const char *id, *en, *zh;
    int width;
    bool undo;
} game_info;

extern const game_info game;
extern gui_fontset *small, *normal, *bold, *large;

void new_game(uint32_t seed);
unsigned score(void);
void paint(gui_canvas* c);
bool key(int sym, int ch);
bool pointer(int x, int y, bool right, bool press);
void cancel(void);
bool can_undo(void);
bool finished(void);

void label(gui_canvas* c, gui_fontset* font, int cx, int cy, const char* text, uint32_t color);
void disc(gui_canvas* c, int x, int y, int radius, uint32_t color);
void button(gui_canvas* c, int x, int y, int w, const char* text, bool primary, bool enabled);
void status(gui_canvas* c, const char* text, bool accent);
void landscape(gui_canvas* c);
bool inside(int x, int y, int left, int top, int w, int h);
#endif
