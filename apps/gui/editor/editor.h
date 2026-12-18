/*
 * The text editor's core (WT3.3): a UTF-8 document, its okgui widgets and
 * every input handler, independent of Wayland and of the file system. File
 * access goes through `editor_io`, so the guest editor uses the real files
 * and the hosted reference renderer replays the results the guest reported.
 */
#ifndef OK_EDITOR_H
#define OK_EDITOR_H

#include <stddef.h>

#include "gui.h"

#define EDITOR_MAX_DOCUMENT (1u << 20)

typedef struct editor_io {
    /* 0 or an errno value; on success *data is malloc'd (may be empty). */
    int (*load)(void *context, const char *path, char **data, size_t *length);
    int (*save)(void *context, const char *path, const char *data, size_t length);
    void *context;
} editor_io;

typedef struct editor {
    gui_ui ui;
    gui_fontset *fonts;
    gui_chrome *chrome; /* title bar and status bar (NULL: not drawn) */
    editor_io io;
    int width, height;
    gui_widget *menu_button, *menu, *path_entry, *open_button, *text, *status;
    char path[512];
    char *data;
    size_t length, capacity, caret;
    int dirty, quit_armed, quit;
    char message[160];
} editor;

int editor_init(editor *ed, gui_fontset *fonts, gui_chrome *chrome, const editor_io *io, int width, int height);
void editor_free(editor *ed);
void editor_open(editor *ed, const char *path);
void editor_save(editor *ed);
void editor_key(editor *ed, const gui_key *key);
void editor_pointer_button(editor *ed, int x, int y, unsigned button, int pressed);
void editor_wheel(editor *ed, int x, int y, int steps);
void editor_draw(editor *ed, gui_canvas *canvas);

#endif
