#pragma once
#include "../../setupd/media.h"
#include "../../setupd/protocol.h"
#include "gui.h"

enum page
{
    LANGUAGE,
    KEYBOARD,
    ZONE,
    LOOK,
    ACCOUNT,
    NETWORK,
    SCAN,
    DISKS,
    REVIEW,
    PROGRESS,
    DONE,
    FAILED
};

enum action
{
    NONE,
    NEXT,
    BACK,
    SIZE,
    PREVIOUS,
    FOLLOWING,
    LOG,
    SAVE,
    RESCAN,
    SKIP,
    FIELD,
    CHOICE = 32
};

enum
{
    WIDTH = 824,
    HEIGHT = 548,
    VISIBLE = 4
};

struct setup
{
    enum page page;
    int first, network, submitted, focus, show_log, saved, error, clipped;
    gui_prefix prefix;
    unsigned stage, percent, count, selected, top;
    struct setup_request prefs, request;
    struct setup_reply* rows;
    char typed[32], log[8][128];
    unsigned lines;
    gui_fontset *text[2], *heading;

    struct control
    {
        gui_rect area;
        int action;
    } controls[16];

    int total;
    int fd;
    size_t used;
    struct setup_reply reply;
};

void setup_init(struct setup* app, int first, const char* checkpoint);
void setup_action(struct setup* app, int action);
int setup_matches(const struct setup* app);
void setup_key(struct setup* app, const gui_key* key);
void setup_click(struct setup* app, int x, int y);
void setup_reply(struct setup* app, const struct setup_reply* reply);
void setup_draw(struct setup* app, gui_canvas* canvas, int x, int y);
int setup_fonts(struct setup* app, const gui_font_data* data);
void setup_free(struct setup* app);
int setup_poll(struct setup* app);
int setup_open(struct setup* app);
int setup_choices(const struct setup* app);
unsigned setup_selection(const struct setup* app);
const char* setup_event_text(const struct setup* app, int event);
