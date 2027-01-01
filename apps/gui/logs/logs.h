/*
 * The log viewer's core (WT3.3): log sources, their decoded lines, follow
 * mode and the okgui widgets, independent of Wayland and of the file system
 * (`logs_io`), so the hosted reference renderer replays what the guest read.
 *
 * Sources: the kernel log (the first readable of /dev/kmsg, /proc/kmsg and
 * /tmp/kernel.log), the service log /var/log/system.log and its rotated
 * /var/log/system.prev (logd's OKLR1 records, apps/logging/protocol.c, are
 * decoded), and files named on the command line (plain text).
 */
#ifndef OK_LOGS_H
#define OK_LOGS_H

#include "find.h"
#include "gui.h"

#include <stddef.h>

#define LOGS_MAX_SOURCES 8
#define LOGS_PATH_MAX 500 /* Match document paths accepted by Files. */
#define LOGS_MAX_LINES 400
#define LOGS_TAIL_BYTES 8192u
#define LOGS_RETRY_TICKS 16 /* between looks for a log that is not there, in the end: 8 s */

typedef struct logs_identity
{
    unsigned long long device, inode, generation;
    long long seconds, nanoseconds;
} logs_identity;

typedef struct logs_io
{
    /* 0 or an errno value. */
    int (*size)(void* context, const char* path, unsigned long long* size, logs_identity* identity);
    /* The last LOGS_TAIL_BYTES bytes plus the preceding byte if present, malloc'd. */
    int (*read)(void* context, const char* path, char** data, size_t* length);
    /* The source cannot be shown: told once, not at every look (may be NULL). */
    void (*failed)(void* context, const char* step, int error);
    void* context;
    gui_io_queue queue;
} logs_io;

typedef struct logs_source
{
    char label[64];
    char paths[3][LOGS_PATH_MAX]; /* alternatives, first readable wins */
    int path_count;
    int decode; /* OKLR1 records */
} logs_source;

typedef struct logs_request
{
    logs_source source;
    char previous[LOGS_PATH_MAX];
    unsigned long long previous_size, size;
    logs_identity identity, previous_identity;
    int errors[3], index, read, error;
    char* data;
    size_t length;
} logs_request;

typedef struct logs_app
{
    gui_ui ui;
    gui_find find;
    gui_pattern filter;
    int visible[LOGS_MAX_LINES], shown;
    gui_fontset* fonts;
    gui_chrome* chrome; /* title bar and status bar (NULL: not drawn) */
    logs_io io;
    logs_request request;
    int pending, refresh_again;
    gui_widget *unlock, *password;
    gui_secret secret;
    int private, checking;
    int (*authenticate)(void* context, int previous, const gui_secret* secret);
    int width, height;
    gui_widget *follow_button, *reload_button, *title, *sources, *text, *status;
    logs_source source_list[LOGS_MAX_SOURCES];
    int source_count, current, follow;
    char* lines[LOGS_MAX_LINES];
    int line_count;
    unsigned long long size;
    logs_identity identity;
    int known_size;
    int error, pause, waited; /* a source that cannot be shown: why, the ticks to the next look and those gone */
    char path[LOGS_PATH_MAX];
    int quit;
    int last_selected;
} logs_app;

int logs_init(logs_app* app, gui_fontset* fonts, gui_chrome* chrome, const logs_io* io, int width, int height);
void logs_cancel(logs_app* app);
void logs_snapshot(logs_app* app, const char* data, size_t length, int denied);
void logs_free(logs_app* app);
int logs_add_file(logs_app* app, const char* path);
void logs_select(logs_app* app, int source);
void logs_tick(logs_app* app);
void logs_key(logs_app* app, const gui_key* key);
void logs_pointer_button(logs_app* app, int x, int y, unsigned button, int pressed);
void logs_wheel(logs_app* app, int x, int y, int steps);
void logs_text_edit(logs_app* app, const gui_text_edit* edit);
void logs_paste(logs_app* app, const char* text, size_t length);
void logs_draw(logs_app* app, gui_canvas* canvas);
/* Decode one line for display: an OKLR1 record or OKLB1 checkpoint of logd,
 * else the text itself. Returns the length written to out. */
size_t logs_decode_line(const char* line, size_t length, char* out, size_t capacity);

#endif
