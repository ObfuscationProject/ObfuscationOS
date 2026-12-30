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

static int set_message(files_app* app, const char* message)
{
    /* Any other text takes the question off the screen, and its answer with it. */
    app->confirm_delete = -1;
    if (app->quit_after_write)
    {
        message = gui_text(
            "Waiting for disk. Esc stays, Ctrl+Shift+Q forces quit",
            "正在等待磁盘。Esc 取消退出，Ctrl+Shift+Q 强制退出"
        );
    }
    snprintf(app->message, sizeof(app->message), "%s", message);
    return gui_set_text(app->status, app->message);
}

int files_join(char* out, size_t capacity, const char* directory, const char* name)
{
    size_t length = strlen(directory);
    const char* separator = length && directory[length - 1] == '/' ? "" : "/";
    int used = snprintf(out, capacity, "%s%s%s", directory, separator, name);
    return used < 0 || (size_t)used >= capacity ? -1 : 0;
}

/* Resolve "." and ".." by name, like Up does. */
static void clean_path(char* path)
{
    char *out = path, *in = path;
    while (*in)
    {
        size_t length = strcspn(in + 1, "/") + 1;
        if (length == 3 && !memcmp(in, "/..", 3))
        {
            while (out > path && *--out != '/')
            {
            }
        }
        else if (length > 1 && !(length == 2 && in[1] == '.'))
        {
            memmove(out, in, length);
            out += length;
        }
        in += length;
    }
    if (out == path)
    {
        *out++ = '/';
    }
    *out = 0;
}

static int compare(const void* left, const void* right)
{
    const files_entry *a = left, *b = right;
    if (a->directory != b->directory)
    {
        return b->directory - a->directory;
    }
    return strcmp(a->name, b->name);
}

/* Nothing was begun and nothing is left to retry: no reason to keep the window. */
static int refused_cleanly(int error)
{
    switch (error)
    {
        case EACCES:
        case EBUSY:
        case EEXIST:
        case EINVAL:
        case EISDIR:
        case ENAMETOOLONG:
        case ENOENT:
        case ENOTDIR:
        case ENOTEMPTY:
        case EOPNOTSUPP:
        case EPERM:
        case EROFS:
            return 1;
        default:
            return 0;
    }
}

static files_entry* selected(files_app* app)
{
    int index = app->list->selected;
    return index >= 0 && (size_t)index < app->count ? &app->entries[index] : NULL;
}

static void sync_name(files_app* app)
{
    if (app->list->selected == app->last_selected)
    {
        return;
    }
    app->last_selected = app->list->selected;
    app->confirm_delete = -1;
    files_entry* entry = selected(app);
    if (app->pending && entry)
    {
        strcpy(app->chosen, entry->name);
    }
    gui_set_text(app->name_entry, entry ? entry->name : "");
    app->name_entry->caret = app->name_entry->length;
}

static void run_files(void* context)
{
    files_app* app = context;
    files_io* io = &app->io;
    files_request* r = &app->request;
    switch (r->operation)
    {
        case FILES_OPEN:
            r->error = io->probe ? io->probe(r->from) : 0;
            break;
        case FILES_COPY:
            r->error = io->copy(io->context, r->from, r->to);
            break;
        case FILES_RENAME:
            r->error = io->rename(io->context, r->from, r->to);
            break;
        case FILES_MKDIR:
            r->error = io->mkdir(io->context, r->to);
            break;
        case FILES_REMOVE:
            r->error = io->remove(io->context, r->from, r->directory);
            break;
        case FILES_LIST:
            r->list_error = io->list(io->context, r->cwd, &r->entries, &r->count);
            if (!r->list_error && r->count)
            {
                qsort(r->entries, r->count, sizeof(*r->entries), compare);
            }
            break;
    }
}

static void listed(void* context, int start_error)
{
    files_app* app = context;
    files_request* r = &app->request;
    app->pending = 0;
    char message[FILES_PATH_MAX + 64];
    if (start_error)
    {
        snprintf(
            message,
            sizeof(message),
            gui_text("Cannot start operation (errno %d)", "无法开始操作（错误 %d）"),
            start_error
        );
        set_message(app, message);
        return;
    }
    if (!r->refresh)
    {
        strcpy(app->cwd, r->cwd);
    }
    int error = r->list_error;
    files_entry* entries = r->entries;
    size_t count = r->count;
    const char* keep = r->name;
    if (app->chosen[0])
    {
        /* A refresh can move the chosen row. */
        keep = app->chosen;
    }
    char top[FILES_NAME_MAX] = "";
    int preserve_name = 0;
    if (r->automatic)
    {
        files_entry* current = selected(app);
        if (current)
        {
            strcpy(r->name, current->name);
        }
        preserve_name =
            gui_focused(&app->ui) == app->name_entry || strcmp(app->name_entry->text, current ? current->name : "");
        if ((size_t)app->list->top < app->count)
        {
            strcpy(top, app->entries[app->list->top].name);
        }
    }
    free(app->entries);
    app->entries = NULL;
    app->count = 0;
    gui_list_clear(app->list);
    if (!error)
    {
        app->entries = entries;
        app->count = count;
        for (size_t index = 0; index < count; ++index)
        {
            char line[FILES_NAME_MAX + 48];
            if (entries[index].directory)
            {
                snprintf(line, sizeof(line), "%s/", entries[index].name);
            }
            else
            {
                snprintf(line, sizeof(line), "%s   %llu B", entries[index].name, entries[index].size);
            }
            if (gui_list_add(app->list, line))
            {
                /* A partial list no longer maps row numbers to files. */
                error = ENOMEM;
                gui_list_clear(app->list);
                app->entries = NULL;
                app->count = 0;
                break;
            }
            if (keep && !strcmp(entries[index].name, keep))
            {
                app->list->selected = (int)index;
                preserve_name |= r->automatic;
            }
            if (r->automatic && !strcmp(entries[index].name, top))
            {
                app->list->top = (int)index;
            }
        }
    }
    int rows = (app->list->height - 4) / (gui_fontset_line_height(app->fonts) + 6);
    if (rows < 1)
    {
        rows = 1;
    }
    if (app->list->selected >= (int)app->count)
    {
        app->list->selected = app->count ? (int)app->count - 1 : 0;
    }
    if (r->automatic)
    {
        /* The user can scroll away from the selection. */
        int limit = (int)app->count - rows;
        if (app->list->top > limit)
        {
            app->list->top = limit > 0 ? limit : 0;
        }
    }
    else if (app->list->selected < app->list->top)
    {
        app->list->top = app->list->selected;
    }
    else if (app->list->selected >= app->list->top + rows)
    {
        app->list->top = app->list->selected - rows + 1;
    }
    app->confirm_delete = -1;
    app->last_selected = app->list->selected;
    if (!preserve_name && !app->chosen[0] && !strcmp(app->name_before, app->name_entry->text))
    {
        app->last_selected = -2;
        sync_name(app);
    }
    if (!r->automatic && !strcmp(app->path_before, app->path_entry->text))
    {
        gui_set_text(app->path_entry, app->cwd);
        app->path_entry->caret = app->path_entry->length;
    }
    if (error)
    {
        free(entries);
        if (r->refresh)
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Refresh failed (errno %d). %s", "刷新失败（错误 %d）。%s"),
                error,
                app->message
            );
        }
        else
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Cannot list %s (errno %d)", "无法列出 %s（错误 %d）"),
                app->cwd,
                error
            );
        }
        set_message(app, message);
    }
    else if (!r->refresh)
    {
        snprintf(
            message,
            sizeof(message),
            count == 1 ? gui_text("%lu entry", "%lu 项") : gui_text("%lu entries", "%lu 项"),
            (unsigned long)count
        );
        set_message(app, message);
    }
}

static void changed(void* context, int start_error)
{
    files_app* app = context;
    files_request* r = &app->request;
    int closing = app->quit_after_write;
    app->quit_after_write = app->pending = 0;
    char message[FILES_PATH_MAX + 64];
    int error = start_error ? start_error : r->error;
    app->write_requested = 1;
    app->write_error = error;
    const char* done;
    const char* refused;
    switch (r->operation)
    {
        case FILES_COPY:
            done = gui_text("Copied to %s", "已复制为 %s");
            refused = gui_text("Copy failed (errno %d)", "复制失败（错误 %d）");
            break;
        case FILES_RENAME:
            done = gui_text("Renamed to %s", "已重命名为 %s");
            refused = gui_text("Rename failed (errno %d)", "重命名失败（错误 %d）");
            break;
        case FILES_REMOVE:
            done = gui_text("Deleted %s", "已删除 %s");
            refused = gui_text("Delete failed (errno %d)", "删除失败（错误 %d）");
            break;
        default:
            done = gui_text("Created folder %s", "已新建文件夹 %s");
            refused = gui_text("Create folder failed (errno %d)", "新建文件夹失败（错误 %d）");
            break;
    }
    if (error == EEXIST)
    {
        snprintf(message, sizeof(message), "%s", gui_text("Destination already exists", "目标已存在"));
    }
    else if (error == EOPNOTSUPP && r->operation == FILES_RENAME)
    {
        snprintf(message, sizeof(message), "%s", gui_text("Cannot rename this item safely", "无法安全重命名此项"));
    }
    else if (error)
    {
        snprintf(message, sizeof(message), refused, error);
    }
    else
    {
        snprintf(message, sizeof(message), done, r->name);
    }
    set_message(app, message);
    if (closing)
    {
        app->quit = !error;
        return;
    }
    if (error || r->operation == FILES_REMOVE)
    {
        r->name[0] = 0;
    }
    r->operation = FILES_LIST;
    r->refresh = 1;
    app->pending = 1;
    if (app->io.watch)
    {
        app->io.watch(app->io.context, r->cwd);
    }
    gui_io_submit(app->io.queue, (gui_io_work){run_files, listed, app});
}

static void start(files_app* app, enum files_operation operation, const char* directory)
{
    files_request* r = &app->request;
    r->operation = operation;
    snprintf(r->cwd, sizeof(r->cwd), "%s", directory);
    snprintf(app->name_before, sizeof(app->name_before), "%s", app->name_entry->text);
    snprintf(app->path_before, sizeof(app->path_before), "%s", app->path_entry->text);
    app->chosen[0] = 0;
    app->last_selected = app->list->selected;
    app->pending = 1;
    app->confirm_delete = -1;
    if (operation == FILES_LIST && app->io.watch)
    {
        app->io.watch(app->io.context, r->cwd);
    }
    if (!r->automatic && app->io.queue.submit)
    {
        set_message(app, gui_text("Working...", "正在处理…"));
    }
    gui_io_submit(app->io.queue, (gui_io_work){run_files, operation == FILES_LIST ? listed : changed, app});
}

void files_refresh(files_app* app)
{
    if (!app->pending)
    {
        app->request = (files_request){.automatic = 1};
        start(app, FILES_LIST, app->cwd);
    }
}

void files_chdir(files_app* app, const char* path)
{
    files_reveal(app, path, NULL);
}

void files_reveal(files_app* app, const char* path, const char* name)
{
    if (!app->pending)
    {
        app->request = (files_request){0};
        if (name && strlen(name) < sizeof(app->request.name))
        {
            strcpy(app->request.name, name);
        }
        char clean[FILES_PATH_MAX];
        if (path && *path == '/' && strlen(path) < sizeof(clean))
        {
            strcpy(clean, path);
            clean_path(clean);
            path = clean;
        }
        start(app, FILES_LIST, path && *path ? path : "/");
    }
}

static void go_up(files_app* app)
{
    char parent[FILES_PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", app->cwd);
    char* slash = strrchr(parent, '/');
    if (!slash || (slash == parent && !parent[1]))
    {
        return;
    }
    if (slash == parent)
    {
        parent[1] = 0;
    }
    else
    {
        *slash = 0;
    }
    files_chdir(app, parent);
}

static void opened(void* context, int start_error)
{
    files_app* app = context;
    files_request* r = &app->request;
    app->pending = 0;
    int result = start_error ? start_error : app->io.open(app->io.context, r->from);
    char message[FILES_NAME_MAX + 64];
    if (result == ENOTSUP)
    {
        set_message(app, gui_text("Neither text nor a supported picture", "不是文本或支持的图片"));
        return;
    }
    if (result > 0)
    {
        snprintf(message, sizeof(message), gui_text("Cannot open file (errno %d)", "无法打开文件（错误 %d）"), result);
    }
    else
    {
        const char* format = result == FILES_PICTURE ? gui_text("Opened picture %s", "已打开图片 %s")
                                                     : gui_text("Opened %s in the editor", "已在编辑器中打开 %s");
        snprintf(message, sizeof(message), format, r->name);
    }
    set_message(app, message);
}

static void open_selected(files_app* app)
{
    if (app->pending)
    {
        return;
    }
    files_entry* entry = selected(app);
    char path[FILES_PATH_MAX];
    if (!entry)
    {
        set_message(app, gui_text("Nothing selected", "没有选中任何项"));
        return;
    }
    if (files_join(path, sizeof(path), app->cwd, entry->name))
    {
        set_message(app, gui_text("Path too long", "路径太长"));
        return;
    }
    if (entry->directory)
    {
        files_chdir(app, path);
        return;
    }
    app->request = (files_request){.operation = FILES_OPEN};
    strcpy(app->request.from, path);
    strcpy(app->request.name, entry->name);
    app->pending = 1;
    gui_io_submit(app->io.queue, (gui_io_work){run_files, opened, app});
}

/* Copy, rename or make a folder to the name field's text. */
static void to_name(files_app* app, enum files_operation operation)
{
    if (app->pending)
    {
        return;
    }
    app->request = (files_request){0};
    files_request* r = &app->request;
    const char* target_name = app->name_entry->text;
    files_entry* entry = selected(app);
    if (!*target_name || strchr(target_name, '/'))
    {
        set_message(app, gui_text("Type a name (without /) in the name field", "请先在名称栏输入名称（不含 /）"));
        return;
    }
    if (files_join(r->to, sizeof(r->to), app->cwd, target_name))
    {
        set_message(app, gui_text("Path too long", "路径太长"));
        return;
    }
    if (operation != FILES_MKDIR)
    {
        if (!entry || files_join(r->from, sizeof(r->from), app->cwd, entry->name))
        {
            set_message(app, gui_text("Select a file first", "请先选中一个文件"));
            return;
        }
        if (!strcmp(entry->name, target_name))
        {
            set_message(app, gui_text("The new name is the same", "新名称和原来一样"));
            return;
        }
        if (operation == FILES_COPY && entry->directory)
        {
            set_message(app, gui_text("Folders are not copied", "不能复制文件夹"));
            return;
        }
    }
    snprintf(r->name, sizeof(r->name), "%s", target_name);
    start(app, operation, app->cwd);
}

static void delete_selected(files_app* app)
{
    if (app->pending)
    {
        return;
    }
    files_entry* entry = selected(app);
    char message[FILES_PATH_MAX + 64];
    if (!entry)
    {
        set_message(app, gui_text("Nothing selected", "没有选中任何项"));
        return;
    }
    if (app->confirm_delete != app->list->selected)
    {
        snprintf(
            message,
            sizeof(message),
            gui_text("Delete %s? Press Delete again", "删除 %s？再按一次“删除”"),
            entry->name
        );
        /* Only a question that is on the screen is answered. */
        app->confirm_delete = set_message(app, message) ? -1 : app->list->selected;
        return;
    }
    app->confirm_delete = -1;
    app->request = (files_request){.directory = entry->directory};
    files_request* r = &app->request;
    if (files_join(r->from, sizeof(r->from), app->cwd, entry->name))
    {
        set_message(app, gui_text("Path too long", "路径太长"));
        return;
    }
    strcpy(r->name, entry->name);
    start(app, FILES_REMOVE, app->cwd);
}

static void list_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    open_selected(user);
}

static void path_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    files_app* app = user;
    char path[FILES_PATH_MAX];
    if (!*widget->text || widget->text[0] == '/')
    {
        files_chdir(app, widget->text);
    }
    else if (files_join(path, sizeof(path), app->cwd, widget->text))
    {
        set_message(app, gui_text("Path too long", "路径太长"));
    }
    else
    {
        files_chdir(app, path);
    }
}

static void up_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    go_up(user);
}

static void open_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    open_selected(user);
}

static void copy_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    to_name(user, FILES_COPY);
}

static void rename_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    to_name(user, FILES_RENAME);
}

static void folder_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    to_name(user, FILES_MKDIR);
}

static void delete_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    files_app* app = user;
    /* A click asks once and deletes on the second click. */
    delete_selected(app);
}

int files_init(files_app* app, gui_fontset* fonts, gui_chrome* chrome, const files_io* io, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->fonts = fonts;
    app->chrome = chrome;
    app->io = *io;
    app->width = width;
    app->height = height;
    app->confirm_delete = -1;
    app->last_selected = -2;
    gui_ui_init(&app->ui, fonts);
    app->ui.bold = chrome ? chrome->title : NULL;
    gui_ui* ui = &app->ui;
    /* Inside the chrome: the path row, the list, the action row and the
     * status bar, on the 4 px grid with 8 px gaps (theme.h). */
    const int left = GUI_CONTENT_X + 8, right = width - GUI_CONTENT_X - 8, top = GUI_CONTENT_Y + 8;
    const int actions = height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT - 8 - 26;
    app->up_button = gui_button(ui, left, top, 48, 26, gui_text("Up", "上级"), up_action, app);
    app->path_entry = gui_entry(ui, left + 56, top, right - left - 56, 26, "", path_action, app);
    app->list = gui_list(ui, left, top + 34, right - left, actions - 8 - (top + 34), list_action, app);
    app->name_entry = gui_entry(ui, left, actions, 180, 26, "", NULL, app);
    int x = left + 188, step = (right - x + 6) / 5, w = step - 6;
    app->open_button = gui_button(ui, x, actions, w, 26, gui_text("Open", "打开"), open_action, app);
    app->copy_button = gui_button(ui, x + step, actions, w, 26, gui_text("Copy", "复制"), copy_action, app);
    app->rename_button = gui_button(ui, x + 2 * step, actions, w, 26, gui_text("Rename", "重命名"), rename_action, app);
    app->delete_button = gui_button(ui, x + 3 * step, actions, w, 26, gui_text("Delete", "删除"), delete_action, app);
    app->folder_button = gui_button(ui, x + 4 * step, actions, w, 26, gui_text("Folder", "文件夹"), folder_action, app);
    app->status =
        gui_label(ui, left, height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!app->up_button || !app->path_entry || !app->list || !app->name_entry || !app->open_button || !app->copy_button
        || !app->rename_button || !app->delete_button || !app->folder_button || !app->status)
    {
        return -1;
    }
    app->open_button->primary = 1;
    app->status->visible = 0; /* drawn in the status bar */
    gui_focus(ui, app->list);
    return 0;
}

void files_free(files_app* app)
{
    gui_ui_free(&app->ui);
    free(app->entries);
    app->entries = NULL;
}

int files_writing(const files_app* app)
{
    return app->pending && app->request.operation != FILES_LIST && app->request.operation != FILES_OPEN;
}

void files_request_quit(files_app* app)
{
    if (files_writing(app))
    {
        app->quit_after_write = 1;
        set_message(app, "");
        return;
    }
    if (app->write_error && !refused_cleanly(app->write_error))
    {
        set_message(
            app,
            gui_text("Write failed. Retry or Ctrl+Shift+Q to quit", "写入失败。请重试或按 Ctrl+Shift+Q 退出")
        );
        return;
    }
    app->quit = 1;
}

void files_key(files_app* app, const gui_key* key)
{
    if (!key->pressed)
    {
        return;
    }
    gui_widget* focused = gui_focused(&app->ui);
    if ((key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR)
    {
        switch (key->utf8[0])
        {
            case 'q':
            case 'Q':
                if (key->pressed == 1)
                {
                    if ((app->quit_after_write || app->write_error) && (key->mods & GUI_MOD_SHIFT))
                    {
                        app->force_quit = app->quit = 1;
                        return;
                    }
                    files_request_quit(app);
                }
                return;
            case 'l':
            case 'L':
                gui_focus(&app->ui, app->path_entry);
                return;
            case 'n':
            case 'N':
                gui_focus(&app->ui, app->name_entry);
                return;
            default:
                break;
        }
    }
    /* A held Delete must not confirm itself, a held Backspace not climb to /. */
    if (key->pressed == 2 && focused == app->list && (key->sym == GUI_KEY_DELETE || key->sym == GUI_KEY_BACKSPACE))
    {
        return;
    }
    switch (key->sym)
    {
        case GUI_KEY_F2:
            to_name(app, FILES_RENAME);
            return;
        case GUI_KEY_F5:
            to_name(app, FILES_COPY);
            return;
        case GUI_KEY_F7:
            to_name(app, FILES_MKDIR);
            return;
        case GUI_KEY_ESCAPE:
            if (app->quit_after_write)
            {
                app->quit_after_write = 0;
                set_message(app, gui_text("Working...", "正在处理…"));
                return;
            }
            if (app->confirm_delete >= 0)
            {
                set_message(app, "");
            }
            gui_focus(&app->ui, app->list);
            return;
        case GUI_KEY_DELETE:
            if (focused == app->list)
            {
                delete_selected(app);
                return;
            }
            break;
        case GUI_KEY_BACKSPACE:
            if (focused == app->list)
            {
                go_up(app);
                return;
            }
            break;
        default:
            break;
    }
    if (gui_ui_key(&app->ui, key) < 0)
    {
        app->confirm_delete = -1;
        set_message(app, gui_text("Copy failed", "复制失败"));
    }
    sync_name(app);
}

void files_pointer_button(files_app* app, int x, int y, unsigned button, int pressed)
{
    if (button == 0x110u && pressed && gui_chrome_hit(app->width, x, y) == GUI_CHROME_CLOSE)
    {
        files_request_quit(app);
        return;
    }
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    sync_name(app);
}

void files_pointer_motion(files_app* app, int x, int y)
{
    gui_ui_pointer_motion(&app->ui, x, y);
}

void files_paste(files_app* app, const char* text, size_t length)
{
    gui_ui_paste(&app->ui, text, length);
}

void files_text_edit(files_app* app, const gui_text_edit* edit)
{
    gui_ui_text_edit(&app->ui, edit);
}

void files_wheel(files_app* app, int x, int y, int steps)
{
    gui_ui_wheel(&app->ui, x, y, steps);
}

void files_draw(files_app* app, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, app->width, app->height, GUI_CANVAS_BG);
    gui_ui_draw(&app->ui, canvas);
    gui_chrome_status(app->chrome, canvas, app->width, app->height, app->status->text);
    if (app->chrome)
    {
        gui_chrome_draw(app->chrome, canvas, app->width, app->height, app->cwd);
    }
}
