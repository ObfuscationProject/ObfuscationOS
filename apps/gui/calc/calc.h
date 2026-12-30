#ifndef WL_CALC_H
#define WL_CALC_H

#include "evaluate.h"
#include "gui.h"

enum
{
    CALC_HISTORY = 24,
    CALC_KEYS = 25
};

typedef struct
{
    char line[GUI_ENTRY_LIMIT + 1];
    int mode, degrees;
    calc_value value;
} calc_record;

typedef struct
{
    gui_ui ui;
    gui_chrome* chrome;
    gui_widget *entry, *mode, *more, *angle, *copy, *paste, *list, *keys[CALC_KEYS];
    int width, height, zh, degrees, extra, base, count, recalled;
    int dirty, solved, quit;
    unsigned warning, shown, serial;
    calc_error error;
    calc_record history[CALC_HISTORY];
    calc_value answer[2], result;
    int have[2];
    char plain[CALC_SPACE], display[CALC_SPACE];
} calculator;

int calc_init(calculator* c, gui_fontset* fonts, gui_chrome* chrome, int width, int height);
void calc_draw(void* state, gui_canvas* canvas);
void calc_key(void* state, const gui_key* key);
void calc_button(void* state, int x, int y, unsigned button, int pressed);
void calc_motion(void* state, int x, int y);
void calc_wheel(void* state, int x, int y, int steps);
void calc_paste(void* state, const char* text, size_t length);
void calc_paste_failed(void* state, int error);
void calc_text(void* state, const gui_text_edit* edit);
void calc_close(void* state);

#endif
