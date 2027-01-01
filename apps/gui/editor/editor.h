/*
 * The text editor's core (WT3.3): a UTF-8 document, its okgui widgets and
 * every input handler, independent of Wayland and of the file system. File
 * access goes through `editor_io`, so the guest editor uses the real files
 * and the hosted reference renderer replays the results the guest reported.
 */
#ifndef OK_EDITOR_H
#define OK_EDITOR_H

#include "encoding.h"
#include "find.h"
#include "gui.h"
#include "syntax.h"

#include <stddef.h>

#define EDITOR_GUIDE_EN "/usr/share/desktop-apps/guide-en.txt"
#define EDITOR_GUIDE_ZH "/usr/share/desktop-apps/guide-zh.txt"
int editor_is_guide(const char* path);

#define EDITOR_MAX_DOCUMENT (10u << 20)
#define EDITOR_TABS 6
#define EDITOR_RECENT 6
#define EDITOR_BLOCKS (EDITOR_MAX_DOCUMENT / 1024 + 2)

typedef struct editor_index
{
    unsigned count;

    struct
    {
        unsigned at, lines;
    } blocks[EDITOR_BLOCKS];
} editor_index;

typedef struct editor_break
{
    unsigned at, row;
} editor_break;

typedef struct editor_wrap
{
    editor_break* breaks;
    size_t count, capacity;
    int width;
} editor_wrap;

typedef struct editor_position
{
    char path[512];
    size_t caret;
} editor_position;

/* Undo history: the oldest changes go first beyond either limit. */
#define EDITOR_MAX_CHANGES 512
#define EDITOR_MAX_HISTORY (4u << 20)

typedef struct editor_io
{
    /* 0 or an errno value; on success *data is malloc'd (may be empty). */
    int (*load)(void* context, const char* path, char** data, size_t* length);
    int (*save)(void* context, const char* path, const char* data, size_t length);
    void* context;
    gui_io_queue queue;
} editor_io;

typedef struct editor_request
{
    char path[512];
    char* data;
    size_t length;
    int save, save_as, confirmed, error, reload, borrowed;
    enum gui_encoding encoding;
    syntax code;
    editor_index* index;
    int crlf, mixed;
    uint64_t number;
    gui_document* target;
} editor_request;

/* One undoable change: [at, at + removed) became `inserted`. */
typedef struct editor_change
{
    size_t at, removed_length, inserted_length;
    char *removed, *inserted;
    size_t caret, mark; /* before the change */
    int marked;
    int select_lines; /* Direction of the selection after a block edit. */
    int kind;         /* editor.c: typing and erasing runs are joined */
} editor_change;

typedef struct editor
{
    gui_ui ui;
    gui_find find;
    const char* guide_topic;
    gui_widget* words;
    int crlf, mixed, indexed;
    enum gui_encoding encoding;
    editor_index* index;
    syntax code;
    int gutter, wrapped, dark;
    editor_wrap wrap;
    uint32_t glyphs[512];
    int widths[512];
    struct editor_buffer* buffers[EDITOR_TABS];
    int tab, tab_count, recent_open, recent_selected, closing_tab;
    editor_position recent[EDITOR_RECENT];
    size_t view_start;
    gui_fontset* fonts;
    gui_chrome* chrome; /* title bar and status bar (NULL: not drawn) */
    editor_io io;
    editor_request request, queued;
    gui_document* target;
    int pending, edited_during_load, saving_at, queued_at, quit_after_save;
    struct editor_input *first_input, *last_input;
    struct editor_input* spare; /* for closing when there is no memory for it */
    int forcible;               /* Ctrl+Shift+Q was offered */
    size_t input_bytes;
    int applying, write_error;
    uint64_t requested;
    unsigned quit_warning, quit_shown;
    char refused[160];
    int width, height;
    gui_widget *menu_button, *menu, *path_entry, *open_button, *text, *status;
    char path[512], open_armed[512], path_before[512], folder[512];
    int save_as, new_armed, replace_armed;
    int foreign, disk_prompt;
    unsigned replace_revision;
    gui_document* replacement;
    char* data;
    size_t length, capacity, caret;
    size_t measured_caret;
    int measured, caret_x, caret_line;
    size_t mark; /* the selection's other end, when `marked` */
    int marked;
    size_t press_from, press_to; /* what the press that a drag extends selected */
    editor_change reserved;      /* undo storage for a staged conversion */
    editor_change* changes;      /* EDITOR_MAX_CHANGES */
    int change_count, change_at; /* undone ones follow change_at */
    int saved_at;                /* change_at of the saved document, -1: none */
    size_t history_bytes;
    int sealed; /* the next change starts a new entry */
    int dirty, quit_armed, quit, force_quit;
    char message[160];
} editor;

int editor_init(editor* ed, gui_fontset* fonts, gui_chrome* chrome, const editor_io* io, int width, int height);
void editor_free(editor* ed);
void editor_open(editor* ed, const char* path);
void editor_remember(editor* ed);
void editor_open_tab(editor* ed, const char* path);
void editor_disk_changed(editor* ed);
void editor_save(editor* ed);
int editor_saving(const editor* ed);
void editor_request_quit(editor* ed);
void editor_logout(editor* ed);
void editor_focus(editor* ed, int focused);
void editor_key_damage(editor* ed, const gui_key* key, gui_damage* damage);
void editor_key(editor* ed, const gui_key* key);
void editor_pointer_button(editor* ed, int x, int y, unsigned button, int pressed);
void editor_pointer_motion(editor* ed, int x, int y);
/* The clipboard's text, or why it did not come (an errno value). */
void editor_paste(editor* ed, const char* text, size_t length);
void editor_paste_failed(editor* ed, int error);
/* The focused field for an input method, and its edits. */
int editor_text_state(editor* ed, gui_text_state* out);
void editor_text_edit(editor* ed, const gui_text_edit* edit);
void editor_undo(editor* ed);
void editor_redo(editor* ed);
/* The selected bytes (from == to: none). */
void editor_selection(const editor* ed, size_t* from, size_t* to);
void editor_wheel(editor* ed, int x, int y, int steps);
int editor_syntax_step(editor* ed);
void editor_draw(editor* ed, gui_canvas* canvas);
unsigned editor_drawn_warning(const editor* ed, const gui_canvas* canvas);

#endif
