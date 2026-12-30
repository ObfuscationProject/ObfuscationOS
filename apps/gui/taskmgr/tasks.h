/*
 * The task manager's core: the process list, its order, search and totals,
 * and the steps of ending a task, independent of Wayland, of /proc and of
 * kill(2) (`tasks_io`), so the hosted reference renderer replays what the
 * application sampled.
 *
 * Replay encodes a sample as text, one line per fact:
 *   T UPTIME_CS BUSY_CS ALL_CS TOTAL_KB FREE_KB
 *   I HAVE_NETWORK NETWORK_BYTES HAVE_DISK DISK_BYTES
 *   C CPU BUSY_CS ALL_CS
 *   P PID PPID UID STATE MAY START_CS TICKS RSS_KB USER NAME
 *   D THREADS OPEN_FILES HAVE_IO READ_BYTES WRITE_BYTES
 * BUSY and ALL are the CPUs' summed time in 1/100 s, MAY whether this user
 * may signal the process (never one of the kernel's, RSS 0), and NAME runs to the end of the line.
 */
#ifndef OK_TASKS_H
#define OK_TASKS_H

#include "../../init/native_control_protocol.h"
#include "../../passwd/client.h"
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
    unsigned threads;
    int files, have_io;
    unsigned long long read_bytes, write_bytes;
    int permille; /* of all CPUs, since the previous sample */
    char user[TASKS_USER];
    char name[TASKS_NAME];
} tasks_row;

enum
{
    TASKS_CPUS = 64,
    TASKS_POINTS = 48,
    TASKS_MEMORY_GRAPH = TASKS_CPUS,
    TASKS_NET_GRAPH,
    TASKS_DISK_GRAPH,
    TASKS_GRAPHS
};

typedef struct tasks_totals
{
    unsigned long long busy[TASKS_CPUS], all[TASKS_CPUS], network, disk;
    int have_network, have_disk;
} tasks_totals;

typedef struct tasks_history
{
    tasks_totals last;
    int next, count, cpu;
    int values[TASKS_GRAPHS][TASKS_POINTS]; /* per mille or bytes/s; -1 for a gap */
} tasks_history;

typedef struct tasks_snapshot
{
    unsigned long long uptime, busy, all;
    unsigned long total_kb, free_kb;
    tasks_totals totals;
    int count;
    tasks_row rows[TASKS_MAX];
} tasks_snapshot;

typedef struct tasks_io
{
    /* Signal the process that has this PID and start time; 0 or an errno
     * value (ESRCH when it is gone). */
    int (*kill)(void* context, long pid, unsigned long long start, int signal);
    void* context;
    int (*services)(void* context, struct nc_status rows[NC_SERVICES]);
    enum pw_result (*control)(void* context, const char* command, const gui_secret* secret);
    int administrator;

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
    tasks_history history;
    int tree, depth[TASKS_MAX], signal;
    gui_widget *tree_button, *pause, *service_button, *service_list, *start, *stop, *admin, *authorize, *back,
        *processor;
    int services, service_count, authorizing, waiting;
    struct nc_status service[NC_SERVICES];
    gui_secret secret;
    char command[96];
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
void tasks_control_result(tasks_app* app, enum pw_result result);
void tasks_refresh_services(tasks_app* app);
void tasks_parse_processors(const char* text, tasks_totals* totals);
void tasks_parse_traffic(const char* text, int disk, tasks_totals* totals);
void tasks_history_add(tasks_history* history, const tasks_snapshot* sample, unsigned long long elapsed);
int tasks_interval(int requested, unsigned long long cost_us, int focused);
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
