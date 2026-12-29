/*
 * The file manager's core (WT3.3): a directory listing, its okgui widgets and
 * every input handler, independent of Wayland and of the file system. File
 * system access goes through `files_io`, so the guest program uses the real
 * calls and the hosted reference renderer replays the results the guest
 * reported (tests/desktop/reference.c).
 */
#ifndef OK_FILES_H
#define OK_FILES_H

#include "gui.h"

#include <stddef.h>

#define FILES_NAME_MAX 256
#define FILES_PATH_MAX 1024

typedef struct files_entry
{
    char name[FILES_NAME_MAX];
    int directory;
    unsigned long long size;
} files_entry;

typedef struct files_io
{
    /* Each returns 0 or an errno value. list() gives a malloc'd array. */
    int (*list)(void* context, const char* path, files_entry** entries, size_t* count);
    int (*copy)(void* context, const char* from, const char* to);
    int (*rename)(void* context, const char* from, const char* to);
    int (*remove)(void* context, const char* path, int directory);
    int (*mkdir)(void* context, const char* path);
    /* Probe on the worker, launch the selected application after the join. */
    int (*probe)(const char* path);
    int (*open)(void* context, const char* path);
    void (*watch)(void* context, const char* directory);
    void* context;
    gui_io_queue queue;
} files_io;

#define FILES_PICTURE (-1) /* Text returns zero, failures return errno. */

enum files_operation
{
    FILES_LIST,
    FILES_COPY,
    FILES_RENAME,
    FILES_MKDIR,
    FILES_REMOVE,
    FILES_OPEN
};

typedef struct files_request
{
    enum files_operation operation;
    char cwd[FILES_PATH_MAX], from[FILES_PATH_MAX], to[FILES_PATH_MAX], name[FILES_NAME_MAX];
    int directory, error, list_error, refresh, automatic;
    files_entry* entries;
    size_t count;
} files_request;

typedef struct files_app
{
    gui_ui ui;
    gui_fontset* fonts;
    gui_chrome* chrome; /* title bar and status bar (NULL: not drawn) */
    files_io io;
    files_request request;
    int pending, write_requested, write_error;
    char name_before[FILES_NAME_MAX], path_before[FILES_PATH_MAX], chosen[FILES_NAME_MAX];
    int width, height;
    gui_widget *path_entry, *up_button, *list, *name_entry, *status;
    gui_widget *open_button, *copy_button, *rename_button, *delete_button, *folder_button;
    char cwd[FILES_PATH_MAX];
    files_entry* entries;
    size_t count;
    int last_selected;
    int confirm_delete; /* index awaiting a second Delete, or -1 */
    int quit_after_write, quit, force_quit;
    char message[256];
} files_app;

int files_init(files_app* app, gui_fontset* fonts, gui_chrome* chrome, const files_io* io, int width, int height);
void files_free(files_app* app);
void files_reveal(files_app* app, const char* path, const char* name);
void files_refresh(files_app* app);
void files_chdir(files_app* app, const char* path);
int files_writing(const files_app* app);
void files_request_quit(files_app* app);
void files_key(files_app* app, const gui_key* key);
void files_pointer_button(files_app* app, int x, int y, unsigned button, int pressed);
/* The pointer while a field's text is being selected; pasted text. */
void files_pointer_motion(files_app* app, int x, int y);
void files_paste(files_app* app, const char* text, size_t length);
void files_text_edit(files_app* app, const gui_text_edit* edit); /* an input method's */
void files_wheel(files_app* app, int x, int y, int steps);
void files_draw(files_app* app, gui_canvas* canvas);
/* Join a directory and a name ("/" handled); returns -1 when too long. */
int files_join(char* out, size_t capacity, const char* directory, const char* name);

#endif
