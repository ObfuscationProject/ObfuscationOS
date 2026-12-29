/*
 * The desktop shell's core (wldesktop): the panel, the launcher, the power
 * menu, the confirmation and the notices, as drawings of plain state plus
 * hit tests, and the parsers of the desktop entries and the network state.
 * Independent of Wayland, processes and the clock; main.c owns those.
 *
 * Each part has a describe/restore pair: the frame marker carries what the
 * drawing depends on, so tests/desktop/shell_reference.c draws the same
 * frame from the marker alone (and the same entries directory).
 */
#ifndef OK_DESKTOP_H
#define OK_DESKTOP_H

#include "gui.h"
#include "shell.h"

#include <time.h>

#define DK_MAX_TASKS 256
#define DK_PINS 9
#define DK_OTHER_DESKTOP 8u
#define DK_MAX_ENTRIES 512
#define DK_ENTRIES_DIR "/usr/share/applications"
#define DK_LINE 24576 /* a described frame: every task's strings in hex */

/* ---- desktop entries (entries.c) ---------------------------------------------- */

typedef struct dk_entry
{
    char id[32], exec[256], name_key[32], app_id[64], icon[24];
    int order;
    char owner[25], version[24], command[25], en[96], zh[96];
    uint64_t device, inode;
    uint64_t info_device, info_inode;
    int complete; /* all launchers of this generation were considered */
    unsigned width, height;
    uint32_t* pixels;
} dk_entry;

/* One file's text; `stem` is its name without .desktop. 0, or -1 when the
 * entry is malformed. */
int dk_entry_parse(const char* stem, const char* text, dk_entry* out);
/* Every *.desktop of a directory, by ORDER, then ID; bad files are counted in
 * *skipped and named by `report`. The number of entries. */
int dk_entries_read(const char* directory, dk_entry** entries, int* skipped, void (*report)(const char*));
int dk_entries_load(
    const char* directory,
    dk_entry* entries,
    int capacity,
    int* skipped,
    void (*report)(const char* file)
);
const char* dk_entry_name(const dk_entry* entry);
int dk_entry_active(const char* root, const dk_entry* entry);
/* Matching entries borrow their pictures from the previous list. */
int dk_store_load(
    const char* root,
    dk_entry* entries,
    int count,
    int capacity,
    const dk_entry* previous,
    int previous_count
);
void dk_entries_free(dk_entry* entries, int count);
int dk_entry_order(const void* a, const void* b);
/* EXEC split at its spaces into argv (in `buffer`), NULL-terminated. */
int dk_entry_argv(const dk_entry* entry, char* buffer, size_t size, char** argv, int capacity);

/* ---- network state (entries.c) ------------------------------------------------- */

enum
{
    DK_NET_OFF,
    DK_NET_WAIT,
    DK_NET_UP
};

typedef struct dk_net
{
    int state;
    char interface[16], address[24], gateway[20], method[12];
    char address6[48], gateway6[40], link[12], applied[8];
} dk_net;

/* The text of /run/netd/state; NULL: no such file. */
int dk_net_read(const char* path, dk_net* net);
void dk_net_parse(const char* text, dk_net* out);

/* ---- fonts ----------------------------------------------------------------------- */

typedef struct dk_fonts
{
    const gui_font_data* data;
    gui_fontset *ui, *bold, *small, *heading, *seal, *seal_large;
} dk_fonts;

int dk_fonts_open(dk_fonts* fonts, const gui_font_data* data);
void dk_fonts_close(dk_fonts* fonts);
/* Text cut with an ellipsis to `width` pixels. */
void dk_draw_cut(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    int width,
    const char* text,
    uint32_t rgb
);

/* ---- the panel (panel.c) ---------------------------------------------------------- */

typedef struct dk_task
{
    uint32_t id, state;
    char app_id[64], title[96];
} dk_task;

enum dk_hit
{
    DK_HIT_NONE,
    DK_HIT_MENU,
    DK_HIT_TASK,
    DK_HIT_TASK_CLOSE,
    DK_HIT_MORE,
    DK_HIT_IM,
    DK_HIT_NET,
    DK_HIT_CLOCK,
    DK_HIT_POWER,
    DK_HIT_SOUND,
    DK_HIT_SPACE,
    DK_HIT_PIN,
    DK_HIT_INBOX
};

typedef struct dk_panel
{
    int width;
    int desktop, desktops, pin_count;
    char pins[DK_PINS][32];
    dk_task tasks[DK_MAX_TASKS];
    int task_count, first; /* the first task shown when they do not all fit */
    struct tm now;
    int net;
    int sound, volume, muted;
    int unread, quiet;
    char im[16]; /* the input method's label, "": none */
    int open;    /* The panel hit whose popup is shown */
} dk_panel;

struct dk_layout
{
    int width, menu_width;
    int pin_x, pin_count, pin_width, total;
    unsigned char index[DK_MAX_TASKS];
    int tasks_x, task_width, shown, first, more_x; /* more_x: -1 when all fit */
    int im_x, sound_x, net_x, clock_x, clock_width, power_x;
};

struct dk_layout dk_panel_layout(const dk_panel* panel, const dk_fonts* fonts);
enum dk_hit dk_layout_hit(struct dk_layout layout, int x, int y, int* task);
int dk_find_task(const dk_panel* panel, uint32_t id);
/* 1 changed, 0 unchanged, -1 the task did not fit. */
int dk_panel_task(dk_panel* panel, uint32_t id, uint32_t state, const char* app_id, const char* title);
int dk_panel_task_gone(dk_panel* panel, uint32_t id);
enum dk_hit dk_panel_hit(const dk_panel* panel, const dk_fonts* fonts, int x, int y, int* task);
/* Show the next tasks (step 1) or the ones before (-1). */
void dk_panel_scroll(dk_panel* panel, const dk_fonts* fonts, int step);
gui_rect dk_panel_clock(dk_panel* panel, const dk_fonts* fonts, const struct tm* now);
void dk_panel_draw(
    const dk_panel* panel,
    const dk_fonts* fonts,
    const dk_entry* entries,
    int entry_count,
    gui_canvas* canvas
);
void dk_panel_describe(const dk_panel* panel, char* out, size_t capacity);
int dk_panel_restore(dk_panel* panel, const char* line);

enum dk_sheet_kind
{
    DK_CHOICES,
    DK_DATE,
    DK_PREVIEW,
    DK_SWITCH,
    DK_CAPTURE
};

#define DK_ROWS 10

typedef struct dk_choice
{
    char label[128];
    int action;
    uint32_t value;
} dk_choice;

typedef struct dk_sheet
{
    int kind, selected, count, pressed, today, page, pages;
    uint32_t target;
    struct tm date;
    char heading[128], program[32], owner[25];
    gui_prefix prefix;
    dk_choice rows[DK_MAX_TASKS + 24];
} dk_sheet;

void dk_sheet_draw(const dk_sheet* sheet, const dk_fonts* fonts, gui_canvas* canvas);
void dk_sheet_describe(const dk_sheet* sheet, char* out, size_t size);
int dk_sheet_restore(dk_sheet* sheet, const char* state);
int dk_sheet_hit(const dk_sheet* sheet, int x, int y);

/* ---- popups (popups.c) -------------------------------------------------------------- */

typedef struct dk_menu
{ /* the launcher's grid */
    const dk_entry* entries;
    int count, selected;
    gui_prefix prefix;
} dk_menu;

void dk_menu_size(const dk_menu* menu, int* width, int* height);
int dk_menu_page(dk_menu* menu, int step);
int dk_menu_pager(const dk_menu* menu, int x, int y);
int dk_menu_hit(const dk_menu* menu, int x, int y); /* an entry or -1 */
/* Moves the selection; 1: open the selected entry, -1: close, 0: neither. */
int dk_menu_key(dk_menu* menu, const gui_key* key);
void dk_menu_draw(const dk_menu* menu, const dk_fonts* fonts, gui_canvas* canvas);

enum dk_power
{
    DK_LOCK,
    DK_LOGOUT,
    DK_RESTART,
    DK_SHUTDOWN,
    DK_POWERS
};

void dk_volume_draw(int volume, int muted, const dk_fonts* fonts, gui_canvas* canvas);
int dk_volume_hit(int x, int y);
void dk_volume_focus(gui_canvas* canvas, int mute);

typedef struct dk_powermenu
{
    gui_prefix prefix;
    int selected;
} dk_powermenu;

void dk_power_size(int* width, int* height);
int dk_power_hit(int x, int y);
int dk_power_key(dk_powermenu* menu, const gui_key* key);
void dk_power_draw(const dk_powermenu* menu, const dk_fonts* fonts, gui_canvas* canvas);

typedef struct dk_confirm
{
    enum dk_power what;
    int windows; /* -1 when enumeration is unavailable, -2 for explicit force */
    int answer;  /* 1 yes, -1 no, 0 not yet */
    int presented;
    gui_ui ui;
} dk_confirm;

enum dk_leave
{
    DK_WAIT,
    DK_PROCEED,
    DK_OFFER_FORCE
};
enum dk_leave dk_leave_policy(int windows, int processes, uint64_t now, uint64_t deadline);
void dk_confirm_size(int* width, int* height);
int dk_confirm_open(dk_confirm* confirm, const dk_fonts* fonts, enum dk_power what, int windows);
void dk_confirm_close(dk_confirm* confirm);
void dk_confirm_key(dk_confirm* confirm, const gui_key* key);
void dk_confirm_button(dk_confirm* confirm, int x, int y, uint32_t button, int pressed);
void dk_confirm_draw(dk_confirm* confirm, const dk_fonts* fonts, gui_canvas* canvas);

typedef struct dk_notice
{
    char title[96], body[160];
    int fault, pressed;
    uint64_t review;
    char disk[28];
} dk_notice;

enum
{
    DK_NOTICES = 16,
    DK_VISIBLE = 5
};

typedef struct dk_item
{
    dk_notice notice;
    char reopen[32];
} dk_item;

typedef struct dk_inbox
{
    dk_item items[DK_NOTICES];
    gui_prefix prefix;
    int count, selected, quiet;
    uint64_t since;
    unsigned posted;

    struct
    {
        char id[32];
        uint64_t since;
        unsigned count;
    } senders[DK_NOTICES];
} dk_inbox;

int dk_post_allowed(dk_inbox* box, const char* id, uint64_t now);
int dk_post_parse(const char* line, size_t length, char body[160], int* reopen);
void dk_remember(dk_inbox* box, const dk_notice* notice, const char* reopen);
void dk_remove(dk_inbox* box);
void dk_inbox_draw(const dk_inbox* box, const dk_fonts* fonts, gui_canvas* canvas);
int dk_low_space(int low, uint64_t available, uint64_t total);

enum dk_action
{
    DK_NONE,
    DK_DISMISS,
    DK_REOPEN
};
enum dk_action dk_notice_hit(int x, int y);
void dk_notice_size(const dk_notice* notice, const dk_fonts* fonts, int* width, int* height);
void dk_notice_draw(const dk_notice* notice, const dk_fonts* fonts, gui_canvas* canvas);

#endif
