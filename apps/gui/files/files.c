/* The file manager's core (files.h). */
#include "files.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Status texts and paths are cut to their buffers on purpose. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#define ROW 32

static void set_message(files_app *app, const char *message)
{
    snprintf(app->message, sizeof(app->message), "%s", message);
    gui_set_text(app->status, app->message);
}

int files_join(char *out, size_t capacity, const char *directory, const char *name)
{
    size_t length = strlen(directory);
    const char *separator = length && directory[length - 1] == '/' ? "" : "/";
    int used = snprintf(out, capacity, "%s%s%s", directory, separator, name);
    return used < 0 || (size_t)used >= capacity ? -1 : 0;
}

static int compare(const void *left, const void *right)
{
    const files_entry *a = left, *b = right;
    if (a->directory != b->directory)
        return b->directory - a->directory;
    return strcmp(a->name, b->name);
}

static files_entry *selected(files_app *app)
{
    int index = app->list->selected;
    return index >= 0 && (size_t)index < app->count ? &app->entries[index] : NULL;
}

static void sync_name(files_app *app)
{
    if (app->list->selected == app->last_selected)
        return;
    app->last_selected = app->list->selected;
    app->confirm_delete = -1;
    files_entry *entry = selected(app);
    gui_set_text(app->name_entry, entry ? entry->name : "");
    app->name_entry->caret = app->name_entry->length;
}

/* Re-reads the directory; keeps the selection on `keep` when it is listed. */
static void reload(files_app *app, const char *keep)
{
    files_entry *entries = NULL;
    size_t count = 0;
    char message[256];
    int error = app->io.list(app->io.context, app->cwd, &entries, &count);
    free(app->entries);
    app->entries = NULL;
    app->count = 0;
    gui_list_clear(app->list);
    if (error) {
        snprintf(message, sizeof(message), "Cannot list %s (errno %d)", app->cwd, error);
        set_message(app, message);
    } else {
        qsort(entries, count, sizeof(*entries), compare);
        app->entries = entries;
        app->count = count;
        for (size_t index = 0; index < count; ++index) {
            char line[FILES_NAME_MAX + 48];
            if (entries[index].directory)
                snprintf(line, sizeof(line), "%s/", entries[index].name);
            else
                snprintf(line, sizeof(line), "%s   %llu B", entries[index].name, entries[index].size);
            gui_list_add(app->list, line);
            if (keep && !strcmp(entries[index].name, keep))
                app->list->selected = (int)index;
        }
    }
    int rows = (app->list->height - 4) / (gui_fontset_line_height(app->fonts) + 6);
    if (rows < 1)
        rows = 1;
    if (app->list->selected >= (int)app->count)
        app->list->selected = app->count ? (int)app->count - 1 : 0;
    if (app->list->selected < app->list->top)
        app->list->top = app->list->selected;
    if (app->list->selected >= app->list->top + rows)
        app->list->top = app->list->selected - rows + 1;
    app->last_selected = -2;
    sync_name(app);
    gui_set_text(app->path_entry, app->cwd);
    app->path_entry->caret = app->path_entry->length;
}

void files_chdir(files_app *app, const char *path)
{
    char copy[FILES_PATH_MAX];
    snprintf(copy, sizeof(copy), "%s", path && *path ? path : "/");
    snprintf(app->cwd, sizeof(app->cwd), "%s", copy);
    app->list->selected = 0;
    app->list->top = 0;
    char message[FILES_PATH_MAX + 32];
    reload(app, NULL);
    if (!strncmp(app->message, "Cannot", 6))
        return;
    snprintf(message, sizeof(message), "%lu entries", (unsigned long)app->count);
    set_message(app, message);
}

static void go_up(files_app *app)
{
    char parent[FILES_PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", app->cwd);
    char *slash = strrchr(parent, '/');
    if (!slash || (slash == parent && !parent[1]))
        return;
    if (slash == parent)
        parent[1] = 0;
    else
        *slash = 0;
    files_chdir(app, parent);
}

static void open_selected(files_app *app)
{
    files_entry *entry = selected(app);
    char path[FILES_PATH_MAX], message[FILES_PATH_MAX + 48];
    if (!entry) {
        set_message(app, "Nothing selected");
        return;
    }
    if (files_join(path, sizeof(path), app->cwd, entry->name)) {
        set_message(app, "Path too long");
        return;
    }
    if (entry->directory) {
        files_chdir(app, path);
        return;
    }
    int error = app->io.open(app->io.context, path);
    if (error)
        snprintf(message, sizeof(message), "Cannot open the editor (errno %d)", error);
    else
        snprintf(message, sizeof(message), "Opened %s in the editor", entry->name);
    set_message(app, message);
}

/* Copy, rename or make a folder to the name field's text. */
static void to_name(files_app *app, int operation)
{
    const char *target_name = app->name_entry->text;
    files_entry *entry = selected(app);
    char from[FILES_PATH_MAX], to[FILES_PATH_MAX], message[FILES_PATH_MAX + 64];
    if (!*target_name || strchr(target_name, '/')) {
        set_message(app, "Type a name (without /) in the name field");
        return;
    }
    if (files_join(to, sizeof(to), app->cwd, target_name)) {
        set_message(app, "Path too long");
        return;
    }
    int error;
    const char *verb;
    if (operation == 2) {
        verb = "Created folder";
        error = app->io.mkdir(app->io.context, to);
    } else {
        if (!entry || files_join(from, sizeof(from), app->cwd, entry->name)) {
            set_message(app, "Select a file first");
            return;
        }
        if (!strcmp(entry->name, target_name)) {
            set_message(app, "The new name is the same");
            return;
        }
        if (operation == 0 && entry->directory) {
            set_message(app, "Folders are not copied");
            return;
        }
        verb = operation == 0 ? "Copied to" : "Renamed to";
        error = operation == 0 ? app->io.copy(app->io.context, from, to) : app->io.rename(app->io.context, from, to);
    }
    char kept[FILES_NAME_MAX];
    snprintf(kept, sizeof(kept), "%s", target_name);
    if (error)
        snprintf(message, sizeof(message), "%s failed (errno %d)", operation == 2 ? "Create folder"
                                                                    : operation == 0 ? "Copy" : "Rename", error);
    else
        snprintf(message, sizeof(message), "%s %s", verb, kept);
    reload(app, error ? NULL : kept);
    set_message(app, message);
}

static void delete_selected(files_app *app)
{
    files_entry *entry = selected(app);
    char path[FILES_PATH_MAX], message[FILES_PATH_MAX + 64];
    if (!entry) {
        set_message(app, "Nothing selected");
        return;
    }
    if (app->confirm_delete != app->list->selected) {
        app->confirm_delete = app->list->selected;
        snprintf(message, sizeof(message), "Delete %s? Press Delete again", entry->name);
        set_message(app, message);
        return;
    }
    app->confirm_delete = -1;
    if (files_join(path, sizeof(path), app->cwd, entry->name)) {
        set_message(app, "Path too long");
        return;
    }
    char name[FILES_NAME_MAX];
    snprintf(name, sizeof(name), "%s", entry->name);
    int error = app->io.remove(app->io.context, path, entry->directory);
    if (error)
        snprintf(message, sizeof(message), "Delete failed (errno %d)", error);
    else
        snprintf(message, sizeof(message), "Deleted %s", name);
    reload(app, NULL);
    set_message(app, message);
}

static void list_action(gui_widget *widget, int index, void *user)
{
    (void)widget, (void)index;
    open_selected(user);
}
static void path_action(gui_widget *widget, int index, void *user)
{
    (void)index;
    files_chdir(user, widget->text);
}
static void up_action(gui_widget *widget, int index, void *user) { (void)widget, (void)index; go_up(user); }
static void open_action(gui_widget *widget, int index, void *user) { (void)widget, (void)index; open_selected(user); }
static void copy_action(gui_widget *widget, int index, void *user) { (void)widget, (void)index; to_name(user, 0); }
static void rename_action(gui_widget *widget, int index, void *user) { (void)widget, (void)index; to_name(user, 1); }
static void folder_action(gui_widget *widget, int index, void *user) { (void)widget, (void)index; to_name(user, 2); }
static void delete_action(gui_widget *widget, int index, void *user)
{
    (void)widget, (void)index;
    files_app *app = user;
    /* A click asks once and deletes on the second click. */
    delete_selected(app);
}

int files_init(files_app *app, gui_fontset *fonts, const files_io *io, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->fonts = fonts;
    app->io = *io;
    app->width = width;
    app->height = height;
    app->confirm_delete = -1;
    app->last_selected = -2;
    gui_ui_init(&app->ui, fonts);
    gui_ui *ui = &app->ui;
    app->up_button = gui_button(ui, 8, 6, 48, 26, "Up", up_action, app);
    app->path_entry = gui_entry(ui, 64, 6, width - 72, 26, "", path_action, app);
    app->list = gui_list(ui, 8, 40, width - 16, height - 40 - 76, list_action, app);
    app->name_entry = gui_entry(ui, 8, height - 68, 216, 26, "", NULL, app);
    int x = 230, step = 64, w = 60;
    app->open_button = gui_button(ui, x, height - 68, w, 26, "Open", open_action, app);
    app->copy_button = gui_button(ui, x + step, height - 68, w, 26, "Copy", copy_action, app);
    app->rename_button = gui_button(ui, x + 2 * step, height - 68, w, 26, "Rename", rename_action, app);
    app->delete_button = gui_button(ui, x + 3 * step, height - 68, w, 26, "Delete", delete_action, app);
    app->folder_button = gui_button(ui, x + 4 * step, height - 68, w, 26, "Folder", folder_action, app);
    app->status = gui_label(ui, 12, height - 34, width - 24, 28, "");
    if (!app->status || !app->folder_button)
        return -1;
    gui_focus(ui, app->list);
    return 0;
}

void files_free(files_app *app)
{
    gui_ui_free(&app->ui);
    free(app->entries);
    app->entries = NULL;
}

void files_key(files_app *app, const gui_key *key)
{
    if (!key->pressed)
        return;
    gui_widget *focused = gui_focused(&app->ui);
    if ((key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR) {
        switch (key->utf8[0]) {
        case 'q': case 'Q': app->quit = 1; return;
        case 'l': case 'L': gui_focus(&app->ui, app->path_entry); return;
        case 'n': case 'N': gui_focus(&app->ui, app->name_entry); return;
        default: break;
        }
    }
    switch (key->sym) {
    case GUI_KEY_F2: to_name(app, 1); return;
    case GUI_KEY_F5: to_name(app, 0); return;
    case GUI_KEY_F7: to_name(app, 2); return;
    case GUI_KEY_ESCAPE:
        gui_focus(&app->ui, app->list);
        return;
    case GUI_KEY_DELETE:
        if (focused == app->list) {
            delete_selected(app);
            return;
        }
        break;
    case GUI_KEY_BACKSPACE:
        if (focused == app->list) {
            go_up(app);
            return;
        }
        break;
    default:
        break;
    }
    gui_ui_key(&app->ui, key);
    sync_name(app);
}

void files_pointer_button(files_app *app, int x, int y, unsigned button, int pressed)
{
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    sync_name(app);
}

void files_wheel(files_app *app, int x, int y, int steps)
{
    gui_ui_wheel(&app->ui, x, y, steps);
}

void files_draw(files_app *app, gui_canvas *canvas)
{
    gui_fill(canvas, 0, 0, app->width, app->height, GUI_CANVAS_BG);
    gui_fill(canvas, 0, app->height - 36, app->width, 1, GUI_BORDER);
    gui_ui_draw(&app->ui, canvas);
}
