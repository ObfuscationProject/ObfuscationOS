#ifndef OK_FILES_VIEW_H
#define OK_FILES_VIEW_H
#include "files.h"

enum files_command
{
    VIEW,
    SORT,
    HIDDEN,
    MOVE,
    INFO,
    UNDO,
    PACK,
    EXTRACT,
    UP,
    OPEN,
    COPY,
    RENAME,
    TRASH,
    FOLDER,
    CANCEL,
    CUT,
    PASTE,
    REMEMBER,
    EMPTY,
    RESTORE
};

void files_forget_question(files_app* app);
int files_message(files_app* app, const char* message);
void files_drop(files_app* app, int command, const char* drop);
void files_command(files_app* app, int command);
void files_choose(files_app* app, int choice);
void files_sync_name(files_app* app);
int files_in_trash(files_app* app);
void files_controls(files_app* app);
int files_columns(files_app* app);
int files_page(files_app* app);
void files_show_cursor(files_app* app);
void files_clear_marks(files_app* app);
void files_hide_preview(files_app* app);
#endif
