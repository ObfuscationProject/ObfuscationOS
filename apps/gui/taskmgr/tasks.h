/*
 * The task manager's core: the process list, its order, search and totals,
 * and the steps of ending a task, independent of Wayland, of /proc and of
 * kill(2) (`tasks_io`), so the hosted reference renderer replays what the
 * application sampled.
 *
 * Replay encodes a sample as text, one line per fact:
 *   T UPTIME_CS BUSY_CS ALL_CS TOTAL_KB FREE_KB
 *   P PID PPID UID STATE MAY START_CS TICKS RSS_KB USER NAME
 * BUSY and ALL are the CPUs' summed time in 1/100 s, MAY whether this user
 * may signal the process (never one of the kernel's, RSS 0), and NAME runs to the end of the line.
 */
#ifndef OK_TASKS_H
#define OK_TASKS_H

#include "gui.h"

#include <stddef.h>

#define TASKS_MAX 256
#define TASKS_NAME 48
#define TASKS_USER 32
/* How long a task may take to end before the forced end is offered. */
#define TASKS_PATIENCE_CS 300

enum tasks_column
{
    TASKS_NAME_COLUMN,
    TASKS_PID,
    TASKS_USER_COLUMN,
    TASKS_STATE,
    TASKS_CPU,
    TASKS_MEMORY,
    TASKS_COLUMNS
};

typedef struct tasks_row
{
    long pid, parent;
    unsigned uid;
    char state;
    int may;
    unsigned long long start, ticks; /* since boot; CPU time: 1/100 s */
    unsigned long resident_kb;
    int permille; /* of all CPUs, since the previous sample */
    char user[TASKS_USER];
    char name[TASKS_NAME];
} tasks_row;

typedef struct tasks_snapshot
{
    unsigned long long uptime, busy, all;
    unsigned long total_kb, free_kb;
    int count;
    tasks_row rows[TASKS_MAX];
} tasks_snapshot;

typedef struct tasks_io
{
    /* Signal the process that has this PID and start time; 0 or an errno
     * value (ESRCH when it is gone). */
    int (*kill)(void* context, long pid, unsigned long long start, int signal);
    void* context;
} tasks_io;

enum tasks_step
{
    TASKS_IDLE,
    TASKS_ASK,       /* "End ...?" */
    TASKS_WAITING,   /* SIGTERM sent */
    TASKS_ASK_FORCE, /* "Force ...?": SIGKILL next */
    TASKS_KILLED,    /* SIGKILL sent */
};

typedef struct tasks_app
{
    gui_ui ui;
    gui_fontset* fonts;
    gui_chrome* chrome; /* title bar and status bar (NULL: not drawn) */
    tasks_io io;
    int width, height;
    gui_widget *search_label, *search, *end_button, *list, *question, *confirm_button, *cancel_button, *status;
    tasks_row rows[TASKS_MAX];
    int count;
    int shown[TASKS_MAX]; /* the rows that match the search, in order */
    int shown_count;
    enum tasks_column sort;
    int descending;
    long selected; /* PID, 0: none */
    unsigned long long uptime, busy, all;
    unsigned long total_kb, free_kb;
    int permille, sampled;
    enum tasks_step step;
    tasks_row target;
    unsigned long long deadline, message_until;
    char message[160];
    int quit;
    int resample; /* the caller samples now, not at the next tick */
} tasks_app;

int tasks_init(tasks_app* app, gui_fontset* fonts, gui_chrome* chrome, const tasks_io* io, int width, int height);
void tasks_free(tasks_app* app);
int tasks_complete(const char* name, const char* text);
void tasks_apply(tasks_app* app, const tasks_snapshot* sample, gui_damage* changed);
void tasks_sample(tasks_app* app, const char* text, size_t length);
void tasks_key(tasks_app* app, const gui_key* key);
void tasks_pointer_button(tasks_app* app, int x, int y, unsigned button, int pressed);
void tasks_pointer_motion(tasks_app* app, int x, int y);
void tasks_wheel(tasks_app* app, int x, int y, int steps);
void tasks_paste(tasks_app* app, const char* text, size_t length);
void tasks_draw(tasks_app* app, gui_canvas* canvas);

/* The text of /proc files (proc(5)). tasks_parse_stat reads PID/stat into
 * everything of the row but its user, uid and `may`; the others return -1
 * when the text lacks a field. */
int tasks_parse_stat(const char* text, size_t length, unsigned long page_kb, tasks_row* row);
int tasks_parse_cpu(const char* text, unsigned long long* busy, unsigned long long* all);
int tasks_parse_memory(const char* text, unsigned long* total_kb, unsigned long* free_kb);

#endif
