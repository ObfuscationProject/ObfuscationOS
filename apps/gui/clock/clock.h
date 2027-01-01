#ifndef WL_CLOCK_H
#define WL_CLOCK_H
#include "../local_clock.h"
#include "gui.h"
#include "schedule.h"

enum
{
    MONTH,
    ALARMS,
    TIMERS,
    STOPWATCH,
    WORLD,
    CLOCK_PAGES
};

enum
{
    WORLD_ROWS = 6,
    LAP_ROWS = 4
};

typedef struct
{
    gui_ui ui;
    gui_chrome* chrome;
    gui_widget *tabs, *prev, *next, *today, *field[2], *add, *remove[CLOCK_ROWS], *start, *lap, *reset;
    int width, height, zh, page, following, first_city;
    struct gui_clock zone;
    time_t wall;
    struct tm local, month, cities[WORLD_ROWS];
    int valid, world_valid;
    uint64_t now, elapsed, started, laps[LAP_ROWS];
    unsigned lap_count;
    int running;
    clock_snapshot view;
    clock_request request;
    const char* message;
} clock_app;

int clock_init(clock_app* c, gui_fontset* fonts, gui_chrome* chrome, int width, int height);
void clock_page(clock_app* c, int page);
void clock_update(clock_app* c, time_t wall, uint64_t now);
int clock_wait(const clock_app* c);
void clock_receive(clock_app* c, const clock_snapshot* view);
void clock_key(clock_app* c, const gui_key* key);
void clock_draw(clock_app* c, gui_canvas* canvas);
#endif
