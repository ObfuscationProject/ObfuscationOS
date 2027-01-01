/* The window owns widgets and installs worker results after the join. */
#ifndef OK_FILES_H
#define OK_FILES_H

#include "gui.h"
#include "operations.h"

#include <stdatomic.h>
#include <string.h>

/* Removable volumes are mounted here. A hosted test may itself run from a disk
 * below /media, whose directories are ordinary ones. */
#ifdef OK_HOSTED_GUI_TEST
#define FILES_MEDIA "/media/test-volumes/"
#else
#define FILES_MEDIA "/media/"
#endif

static inline int files_on_media(const char* path)
{
    return !strncmp(path, FILES_MEDIA, sizeof(FILES_MEDIA) - 1);
}

#define FILES_PICTURE (-1)
#define FILES_ARCHIVE (-2)
#define FILES_LOGS (-5)
#define FILES_MUSIC (-6)
#define FILES_TRASH "trash:"
#define FILES_PLACES 20
#define FILES_HISTORY 16
#define FILES_THUMBS 32
#define FILES_SIDE 48

enum files_operation
{
    FILES_LIST,
    FILES_COPY,
    FILES_RENAME,
    FILES_MKDIR,
    FILES_REMOVE,
    FILES_OPEN,
    FILES_MOVE,
    FILES_RESTORE,
    FILES_EMPTY,
    FILES_PACK,
    FILES_EXTRACT,
    FILES_INFO,
    FILES_PURGE
};

enum files_choice
{
    FILES_ASK,
    FILES_REPLACE,
    FILES_KEEP,
    FILES_SKIP
};

typedef struct files_step
{
    file_path source;
    char target[FILES_PATH_MAX];
} files_step;

typedef struct files_batch
{
    files_step* steps;
    size_t count;
    int trash;
} files_batch;

typedef struct files_places
{
    char paths[FILES_PLACES][FILES_PATH_MAX];
    int count;
} files_places;

typedef struct files_request
{
    enum files_operation operation;
    char cwd[FILES_PATH_MAX], from[FILES_PATH_MAX], to[FILES_PATH_MAX], name[FILES_NAME_MAX];
    int directory, error, list_error, refresh, automatic, hidden, sort;
    files_entry* entries;
    size_t count;
    files_batch batch;
    size_t next, completed;
    size_t kept, gone; /* undo steps to try again, cut items that no longer exist */
    int undo, choice, all, format;
    int archived, pasting, resolved;
    uint64_t left; /* items that Empty could not erase */
    archive preview;
    struct stat info;
    uint64_t bytes;
    files_places places;
    atomic_uint percent, cancel;
} files_request;

typedef struct files_io
{
    int (*list)(void* context, const char* path, files_entry** entries, size_t* count);
    int (*copy)(void* context, const char* from, const char* to);
    int (*rename)(void* context, const char* from, const char* to);
    int (*remove)(void* context, const char* path, int directory);
    int (*mkdir)(void* context, const char* path);
    int (*resolve)(char* path); /* returns whether the path changed */
    int (*probe)(const char* path);
    int (*open)(void* context, const char* path);
    void (*watch)(void* context, const char* directory);
    void (*execute)(files_request* request);
    void (*places)(files_places* places);
    void* context;
    gui_io_queue queue;
} files_io;

typedef struct files_thumb
{
    char path[FILES_PATH_MAX];
    uint32_t pixels[FILES_SIDE * FILES_SIDE];
    unsigned width, height;
    unsigned generation;
} files_thumb;

typedef struct files_app
{
    gui_ui ui;
    gui_fontset* fonts;
    gui_chrome* chrome;
    files_io io;
    files_request request;
    int pending, write_requested, write_error, returning_home;
    char name_before[GUI_ENTRY_LIMIT + 1], path_before[GUI_ENTRY_LIMIT + 1], chosen[FILES_NAME_MAX];
    int width, height;
    gui_widget *path_entry, *up_button, *list, *name_entry, *status;
    gui_widget *open_button, *copy_button, *rename_button, *delete_button, *folder_button;
    gui_widget *sidebar, *tools[8], *choices[4], *preview, *cancel_button;
    char cwd[FILES_PATH_MAX];
    files_entry* entries;
    size_t count;
    int last_selected, confirm_delete;
    int quit_after_write, quit, force_quit;
    char message[256];
    files_places places;
    files_batch history[FILES_HISTORY];
    size_t histories;
    files_batch purge; /* what the permanent deletion on the screen would take */
    file_path *clipboard, archive_source;
    size_t clip_count;
    int cut, icons, sort, hidden, anchor, dragging, drag_x, drag_y, drop, conflict, all, empty_question;
    unsigned mods, generation, progress;
    files_thumb* cache;
    unsigned slot;
    size_t marked;
} files_app;

int files_probe(const char* path);
int files_resolve(char* path);
void files_execute(files_request* r);
void files_get_places(files_places* places);
void files_thumbnail(void* data);
int files_next_thumb(files_app* app, files_thumb* out);
int files_init(files_app* app, gui_fontset* fonts, gui_chrome* chrome, const files_io* io, int width, int height);
void files_free(files_app* app);
void files_reveal(files_app* app, const char* path, const char* name);
void files_refresh(files_app* app);
void files_removed(files_app* app);
void files_chdir(files_app* app, const char* path);
int files_writing(const files_app* app);
void files_request_quit(files_app* app);
void files_key(files_app* app, const gui_key* key);
void files_pointer_button(files_app* app, int x, int y, unsigned button, int pressed);
void files_pointer_motion(files_app* app, int x, int y);
void files_pointer_cancel(files_app* app);
void files_paste(files_app* app, const char* text, size_t length);
void files_text_edit(files_app* app, const gui_text_edit* edit);
void files_wheel(files_app* app, int x, int y, int steps);
void files_draw(files_app* app, gui_canvas* canvas);

#endif
