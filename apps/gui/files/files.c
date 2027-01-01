/* The file manager's core (files.h). */
#include "view.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Status texts and paths are cut to their buffers on purpose. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

int files_in_trash(files_app* app)
{
    return !strcmp(app->cwd, FILES_TRASH);
}

void files_forget_question(files_app* app)
{
    if (app->confirm_delete >= 0 || app->empty_question || app->purge.count)
    {
        files_message(app, "");
    }
}

int files_message(files_app* app, const char* message)
{
    /* Any other text takes the question off the screen, and its answer with it. */
    app->confirm_delete = -1;
    app->empty_question = 0;
    free(app->purge.steps);
    app->purge = (files_batch){0};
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
    int order = strcmp(a->name, b->name);
    return order ? order : strcmp(a->record, b->record);
}

static int by_size(const void* left, const void* right)
{
    const files_entry *a = left, *b = right;
    if (!a->directory && !b->directory && a->size != b->size)
    {
        return a->size > b->size ? -1 : 1;
    }
    return compare(a, b);
}

static int reverse(const void* left, const void* right)
{
    const files_entry *a = left, *b = right;
    return a->directory == b->directory ? compare(b, a) : compare(a, b);
}

/* Nothing was begun and nothing is left to retry: no reason to keep the window. */
static int refused_cleanly(int error)
{
    switch (error)
    {
        case FILES_FOREIGN:
        case FILES_NO_TRASH:
        case ECANCELED:
        case ESTALE:
        case EFBIG:
        case ELOOP:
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

/* Two items in Trash can have the same name. */
static const char* row_key(const files_entry* entry)
{
    return *entry->record ? entry->record : entry->name;
}

void files_sync_name(files_app* app)
{
    if (app->list->selected == app->last_selected)
    {
        return;
    }
    /* A listing asks for the name again. That leaves a question standing. */
    if (app->last_selected != -2)
    {
        files_forget_question(app);
    }
    app->last_selected = app->list->selected;
    files_entry* entry = selected(app);
    if (app->pending && entry)
    {
        strcpy(app->chosen, row_key(entry));
    }
    gui_set_text(app->name_entry, entry ? entry->name : "");
    app->name_entry->caret = app->name_entry->length;
}

static void run_files(void* context)
{
    files_app* app = context;
    files_io* io = &app->io;
    files_request* r = &app->request;
    if (r->operation == FILES_LIST)
    {
        if (io->resolve && !r->automatic && !r->refresh)
        {
            r->resolved = io->resolve(r->cwd);
        }
        if (io->places)
        {
            io->places(&r->places);
        }
        r->list_error = io->list(io->context, r->cwd, &r->entries, &r->count);
        if (!r->list_error && r->count)
        {
            size_t used = 0;
            for (size_t i = 0; i < r->count; i++)
            {
                files_entry* e = r->entries + i;
                if (e->name[0] != '.' || r->hidden || !strcmp(r->cwd, FILES_TRASH) || !strcmp(e->name, r->name))
                {
                    r->entries[used++] = *e;
                }
            }
            r->count = used;
            qsort(r->entries, r->count, sizeof(*r->entries), r->sort == 1 ? by_size : r->sort == 2 ? reverse : compare);
        }
    }
    else if (r->operation == FILES_OPEN)
    {
        r->error = io->probe ? io->probe(r->from) : 0;
        if (r->error == FILES_ARCHIVE && io->execute)
        {
            io->execute(r);
            r->archived = !r->error;
        }
        if (atomic_load(&r->cancel))
        {
            r->error = ECANCELED;
            r->archived = 0;
        }
    }
    else if (r->operation == FILES_MKDIR)
    {
        r->error = io->mkdir(io->context, r->to);
    }
    else if (r->operation == FILES_COPY && io->copy)
    {
        r->error = io->copy(io->context, r->from, r->to);
    }
    else if (r->operation == FILES_RENAME && io->rename)
    {
        r->error = io->rename(io->context, r->from, r->to);
    }
    else if ((r->operation == FILES_REMOVE || r->operation == FILES_PURGE) && io->remove)
    {
        r->error = io->remove(io->context, r->from, r->directory);
    }
    else if (io->execute)
    {
        io->execute(r);
    }
    else
    {
        r->error = EOPNOTSUPP;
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
        app->returning_home = 0;
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Cannot start. Press Ctrl+R to retry.", "无法开始。按 Ctrl+R 重试。")
        );
        files_message(app, message);
        return;
    }
    if (!app->returning_home && files_on_media(r->cwd)
        && (r->list_error == ENODEV || r->list_error == ENOENT || r->list_error == ESTALE))
    {
        free(r->entries);
        if (r->places.count)
        {
            app->places = r->places;
        }
        files_removed(app);
        return;
    }
    if (!r->refresh)
    {
        strcpy(app->cwd, r->cwd);
    }
    if (r->places.count)
    {
        app->places = r->places;
    }
    files_controls(app);
    app->generation++;
    files_pointer_cancel(app);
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
            strcpy(r->name, row_key(current));
        }
        preserve_name =
            gui_focused(&app->ui) == app->name_entry || strcmp(app->name_entry->text, current ? current->name : "");
        if ((size_t)app->list->top < app->count)
        {
            strcpy(top, row_key(app->entries + app->list->top));
        }
    }
    if (r->automatic && !error && count && app->marked)
    {
        /* Search by name even when a file grew and moved in size order.
         * The outgoing rows are no longer needed, so reuse them for the marks. */
        size_t marks = 0;
        for (size_t i = 0; i < app->count; i++)
        {
            if (app->entries[i].selected)
            {
                app->entries[marks++] = app->entries[i];
            }
        }
        if (marks)
        {
            qsort(app->entries, marks, sizeof(*entries), compare);
            for (size_t i = 0; i < count; i++)
            {
                entries[i].selected = bsearch(entries + i, app->entries, marks, sizeof(*entries), compare) != NULL;
            }
        }
    }
    free(app->entries);
    app->marked = 0;
    app->entries = NULL;
    app->count = 0;
    int previous = app->list->selected;
    gui_list_clear(app->list);
    if (r->refresh || r->automatic)
    {
        app->list->selected = previous;
    }
    if (!error)
    {
        app->entries = entries;
        app->count = count;
        for (size_t index = 0; index < count; ++index)
        {
            app->marked += entries[index].selected;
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
                app->marked = 0;
                app->count = 0;
                break;
            }
            if (keep && !strcmp(row_key(entries + index), keep))
            {
                app->list->selected = (int)index;
                preserve_name |= r->automatic;
            }
            if (r->automatic && !strcmp(row_key(entries + index), top))
            {
                app->list->top = (int)index;
            }
        }
    }
    int rows = files_page(app);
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
    if (app->icons)
    {
        files_show_cursor(app);
    }
    app->anchor = app->list->selected;
    app->confirm_delete = -1;
    app->empty_question = 0;
    app->last_selected = app->list->selected;
    if (!preserve_name && !app->chosen[0] && !strcmp(app->name_before, app->name_entry->text))
    {
        app->last_selected = -2;
        files_sync_name(app);
    }
    if (!r->automatic && !strcmp(app->path_before, app->path_entry->text))
    {
        gui_set_text(app->path_entry, files_in_trash(app) ? gui_text("Trash", "回收站") : app->cwd);
        app->path_entry->caret = app->path_entry->length;
    }
    app->list->empty_text =
        app->count ? NULL
        : error    ? gui_text("Folder unavailable. Ctrl+R to retry.", "文件夹不可用。按 Ctrl+R 重试。")
        : files_in_trash(app)
            ? gui_text("Trash is empty. Alt+Home returns home.", "回收站为空。按 Alt+Home 返回主目录。")
        : app->hidden
            ? gui_text("Empty folder. Ctrl+N, type a name, then F7.", "文件夹为空。按 Ctrl+N 输入名称，再按 F7。")
            : gui_text("No visible files. Ctrl+H shows hidden files.", "没有可见文件。按 Ctrl+H 显示隐藏文件。");
    r->entries = NULL;
    if (error)
    {
        free(entries);
        if (r->refresh)
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Refresh failed. Ctrl+R to retry. %s", "刷新失败。按 Ctrl+R 重试。%s"),
                app->message
            );
        }
        else
        {
            snprintf(
                message,
                sizeof(message),
                "%s",
                gui_text(
                    "Cannot list folder. Check access or choose another.",
                    "无法列出文件夹。请检查权限或选择其他文件夹。"
                )
            );
        }
        files_message(app, message);
    }
    else if (app->returning_home)
    {
        files_message(
            app,
            app->returning_home == 2
                ? gui_text(
                      "The drive disappeared before the operation finished, so Files returned home.",
                      "操作尚未完成驱动器就已移除，文件管理器已返回主目录。"
                  )
                : gui_text("The folder is gone, so Files returned home.", "文件夹已不存在，文件管理器已返回主目录。")
        );
    }
    else if (!r->refresh)
    {
        snprintf(
            message,
            sizeof(message),
            count == 1 ? gui_text("%lu entry", "%lu 项") : gui_text("%lu entries", "%lu 项"),
            (unsigned long)count
        );
        files_message(app, message);
    }
    app->returning_home = 0;
}

static void forget_restored(files_app* app, const files_request* r)
{
    size_t keep = 0;
    for (size_t i = 0; i < app->histories; i++)
    {
        files_batch b = app->history[i];
        if (b.trash)
        {
            size_t retained = 0;
            for (size_t j = 0; j < b.count; j++)
            {
                int gone = r->operation == FILES_EMPTY && !r->error;
                for (size_t k = 0; !gone && k < r->completed; k++)
                {
                    gone = !strcmp(b.steps[j].source.path, r->batch.steps[k].target);
                }
                if (!gone)
                {
                    b.steps[retained++] = b.steps[j];
                }
            }
            b.count = retained;
        }
        if (b.count)
        {
            app->history[keep++] = b;
        }
        else
        {
            free(b.steps);
        }
    }
    app->histories = keep;
}

static void remember(files_app* app)
{
    files_request* r = &app->request;
    if (!r->undo && (r->operation == FILES_EMPTY || r->operation == FILES_RESTORE))
    {
        forget_restored(app, r);
    }
    if (r->undo)
    {
        /* A cancelled batch comes next again. One with failures goes behind the older ones. */
        size_t rest = r->batch.count - r->next, at = rest ? app->histories : 0;
        memmove(r->batch.steps + r->kept, r->batch.steps + r->next, rest * sizeof(files_step));
        r->batch.count = r->kept + rest;
        if (r->batch.count)
        {
            memmove(app->history + at + 1, app->history + at, (app->histories++ - at) * sizeof(files_batch));
            app->history[at] = r->batch;
            r->batch.steps = NULL;
        }
    }
    else if (
        r->completed && (r->operation == FILES_MOVE || r->operation == FILES_RENAME || r->operation == FILES_REMOVE)
    )
    {
        if (app->histories == FILES_HISTORY)
        {
            free(app->history[0].steps);
            memmove(app->history, app->history + 1, (--app->histories) * sizeof(files_batch));
        }
        r->batch.count = r->completed;
        r->batch.trash = r->operation == FILES_REMOVE;
        app->history[app->histories++] = r->batch;
        r->batch.steps = NULL;
    }
    free(r->batch.steps);
    r->batch.steps = NULL;
}

/* A move that stopped goes on with what is still in the clipboard. */
static void forget_moved(files_app* app)
{
    files_request* r = &app->request;
    size_t kept = 0, done = 0;
    for (size_t i = 0; i < app->clip_count; i++)
    {
        if (done < r->completed && !strcmp(app->clipboard[i].path, r->batch.steps[done].target))
        {
            done++;
        }
        else
        {
            app->clipboard[kept++] = app->clipboard[i];
        }
    }
    app->clip_count = kept;
    if (!kept || r->completed + r->gone == r->batch.count)
    {
        free(app->clipboard);
        app->clipboard = NULL;
        app->clip_count = 0;
        app->cut = 0;
    }
}

/* The steps from the one that Trash refused on, for the second question. */
static files_batch refused_steps(const files_request* r)
{
    files_batch out = {0};
    size_t count = r->batch.count - r->next;
    if (count && r->operation == FILES_REMOVE && r->error == FILES_NO_TRASH
        && (out.steps = calloc(count, sizeof(files_step))))
    {
        memcpy(out.steps, r->batch.steps + r->next, count * sizeof(files_step));
        out.count = count;
    }
    return out;
}

static const char* last_part(const char* path)
{
    const char* sep = strrchr(path, '/');
    return sep ? sep + 1 : path;
}

static const char* failure(int error)
{
    switch (error)
    {
        case ENODEV:
        case ENXIO:
            return gui_text("The drive was removed before the operation finished.", "操作完成前驱动器已移除。");
        case FILES_NO_TRASH:
            return gui_text("Trash cannot take this item.", "回收站无法接收此项。");
        case FILES_FOREIGN:
            return gui_text("This item belongs to another user. It cannot be removed.", "此项属于其他用户，无法移除。");
        case ECANCELED:
            return gui_text("Cancelled", "已取消");
        case ESTALE:
        case ENOENT:
            return gui_text("The item changed or disappeared.", "此项已更改或消失。");
        case ENOSPC:
        case EDQUOT:
            return gui_text("There is not enough free space.", "可用空间不足。");
        case EACCES:
        case EPERM:
            return gui_text("Permission denied. Check the folder permissions.", "没有权限，请检查文件夹权限。");
        case EROFS:
            return gui_text("Read-only drive. Choose another destination.", "磁盘只读，请换个位置保存。");
        case ENAMETOOLONG:
            return gui_text("Name too long. Try a shorter name.", "名称太长。请缩短名称。");
        case EFBIG:
            return gui_text("The file or archive is too large.", "文件或压缩包过大。");
        case EEXIST:
            return gui_text("Destination already exists", "目标已存在");
        case ENOTEMPTY:
            return gui_text("The destination folder is not empty.", "目标文件夹不为空。");
        case ELOOP:
        case EOPNOTSUPP:
            return gui_text("Cannot safely handle this link or file.", "无法安全处理此链接或文件。");
        default:
            return NULL;
    }
}

static void changed(void* context, int start_error)
{
    files_app* app = context;
    files_request* r = &app->request;
    int closing = app->quit_after_write;
    app->pending = app->quit_after_write = 0;
    int error = start_error ? start_error : r->error;
    r->error = error;
    app->progress = 0;
    if (error == EEXIST && !closing && !r->undo && app->io.execute
        && (r->operation == FILES_COPY || r->operation == FILES_MOVE))
    {
        files_pointer_cancel(app);
        app->conflict = 1;
        gui_focus(&app->ui, app->cancel_button);
        const char* path = r->batch.steps[r->next].target;
        char message[512];
        snprintf(
            message,
            sizeof(message),
            gui_text("R replace, K keep both, S skip, A for all: %s", "R 替换，K 都保留，S 跳过，A 应用到全部：%s"),
            strrchr(path, '/') ? strrchr(path, '/') + 1 : path
        );
        files_message(app, message);
        files_controls(app);
        return;
    }
    files_controls(app);
    char message[512];
    if (r->operation == FILES_INFO)
    {
        if (!error)
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Owner %lu   Permissions %04o   %llu bytes", "所有者 %lu   权限 %04o   %llu 字节"),
                (unsigned long)r->info.st_uid,
                (unsigned)r->info.st_mode & 07777,
                (unsigned long long)r->bytes
            );
        }
        else
        {
            snprintf(
                message,
                sizeof(message),
                "%s",
                failure(error) ? failure(error) : gui_text("Cannot read properties", "无法读取属性")
            );
        }
        files_message(app, message);
        free(r->batch.steps);
        r->batch.steps = NULL;
        return;
    }
    app->write_requested = 1;
    app->write_error = error == ECANCELED ? 0 : error;
    const char* done = gui_text("Created folder %s", "已新建文件夹 %s");
    const char* refused = gui_text("Operation failed. Check space and access.", "操作失败。请检查空间和权限。");
    switch (r->operation)
    {
        case FILES_COPY:
            done = gui_text("Copied to %s", "已复制为 %s");
            break;
        case FILES_RENAME:
            done = gui_text("Renamed to %s", "已重命名为 %s");
            refused = gui_text("Rename failed. Check the name and access.", "重命名失败。请检查名称和权限。");
            break;
        case FILES_REMOVE:
            done = gui_text("Moved to Trash: %s", "已移入回收站：%s");
            break;
        case FILES_PURGE:
            done = gui_text("Permanently deleted %s", "已永久删除 %s");
            break;
        case FILES_RESTORE:
            done = gui_text("Restored %s", "已还原 %s");
            break;
        case FILES_EMPTY:
            done = gui_text("Trash emptied", "回收站已清空");
            break;
        case FILES_MOVE:
            done = gui_text("Moved to %s", "已移至 %s");
            break;
        case FILES_PACK:
            done = gui_text("Created archive %s", "已创建压缩包 %s");
            break;
        case FILES_EXTRACT:
            done = gui_text("Extracted to %s", "已解压到 %s");
            break;
        default:
            break;
    }
    files_batch purge = {0};
    if (!closing)
    {
        purge = refused_steps(r);
    }
    if (purge.count)
    {
        app->write_error = 0;
        const char* name = last_part(purge.steps->source.path);
        if (purge.count > 1)
        {
            snprintf(
                message,
                sizeof(message),
                gui_text(
                    "Delete %lu items permanently? Esc cancels, Delete confirms: %s ...",
                    "永久删除 %lu 项？Esc 取消，Delete 确认：%s 等"
                ),
                (unsigned long)purge.count,
                name
            );
        }
        else
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Delete permanently? Esc cancels, Delete confirms: %s", "永久删除？Esc 取消，Delete 确认：%s"),
                name
            );
        }
    }
    else if (error && r->operation == FILES_EMPTY && r->left)
    {
        const char* why = failure(error);
        size_t n = snprintf(message, sizeof(message), gui_text("Still in Trash: %s", "回收站中仍有：%s"), r->name);
        if (r->left > 1)
        {
            n += snprintf(
                message + n,
                sizeof(message) - n,
                gui_text(" and %lu more", "，另有 %lu 项"),
                (unsigned long)(r->left - 1)
            );
        }
        snprintf(message + n, sizeof(message) - n, "%s%s", gui_text(". ", "。"), why ? why : "");
    }
    else if (error && failure(error))
    {
        snprintf(message, sizeof(message), "%s", failure(error));
    }
    else if (error == EINVAL && (r->operation == FILES_PACK || r->operation == FILES_EXTRACT))
    {
        snprintf(message, sizeof(message), "%s", gui_text("Invalid or unsafe archive.", "压缩包无效或不安全。"));
    }
    else if (error)
    {
        snprintf(message, sizeof(message), "%s", refused);
    }
    else if (r->undo && r->next == r->completed)
    {
        snprintf(message, sizeof(message), "%s", gui_text("Undone", "已撤销"));
    }
    else if ((r->batch.count > 1 && r->operation != FILES_PACK) || r->choice == FILES_SKIP || r->next > r->completed)
    {
        snprintf(
            message,
            sizeof(message),
            gui_text("%lu completed, %lu skipped", "完成 %lu 项，跳过 %lu 项"),
            (unsigned long)r->completed,
            (unsigned long)(r->next - r->completed)
        );
    }
    else
    {
        snprintf(message, sizeof(message), done, r->name);
    }
    if (error && r->completed && !purge.count)
    {
        size_t n = strlen(message);
        snprintf(
            message + n,
            sizeof(message) - n,
            gui_text(" (%lu completed)", "（已完成 %lu 项）"),
            (unsigned long)r->completed
        );
    }
    if (files_message(app, message))
    {
        free(purge.steps); /* an unseen question has no answer */
    }
    else
    {
        app->purge = purge;
        if (purge.count)
        {
            gui_focus(&app->ui, app->list);
        }
    }
    if (r->pasting && app->cut)
    {
        forget_moved(app);
    }
    remember(app);
    if (closing)
    {
        app->quit = !app->write_error;
        return;
    }
    if (error || r->operation == FILES_REMOVE || r->operation == FILES_PURGE)
    {
        /* A refusal leaves the cursor where it was. */
        files_entry* entry = error ? selected(app) : NULL;
        strcpy(r->name, entry ? row_key(entry) : "");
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

void files_choose(files_app* app, int choice)
{
    if (!app->conflict)
    {
        return;
    }
    files_request* r = &app->request;
    app->conflict = 0;
    gui_focus(&app->ui, app->list);
    if (!choice)
    {
        app->all = 0;
        changed(app, ECANCELED);
        return;
    }
    if (choice == FILES_SKIP)
    {
        ++r->next;
        r->error = 0;
    }
    r->choice = choice == FILES_SKIP && !app->all ? FILES_ASK : choice;
    r->all = app->all;
    app->all = 0;
    app->pending = 1;
    files_controls(app);
    files_message(app, gui_text("Working...", "正在处理…"));
    gui_io_submit(app->io.queue, (gui_io_work){run_files, changed, app});
}

static void opened(void* context, int start_error)
{
    files_app* app = context;
    files_request* r = &app->request;
    app->pending = 0;
    app->progress = 0;
    char message[512];
    if (!start_error && r->archived)
    {
        gui_list_clear(app->preview);
        app->preview->empty_text = gui_text("Empty archive. Esc to return.", "压缩包为空。按 Esc 返回。");
        for (size_t i = 0; i < r->preview.count; i++)
        {
            arc_entry* e = r->preview.entries + i;
            char row[ARC_PATH + 48];
            snprintf(row, sizeof(row), e->directory ? "%s/" : "%s   %lu B", e->name, (unsigned long)e->size);
            if (gui_list_add(app->preview, row))
            {
                start_error = ENOMEM;
                break;
            }
        }
        if (!start_error)
        {
            app->archive_source = r->batch.steps->source;
            app->preview->visible = 1;
            app->list->visible = 0;
            gui_focus(&app->ui, app->preview);
            snprintf(
                message,
                sizeof(message),
                gui_text("%lu entries   F9 extracts, Esc returns", "%lu 项   F9 解压，Esc 返回"),
                (unsigned long)r->preview.count
            );
        }
    }
    else if (!start_error)
    {
        int result = app->io.open ? app->io.open(app->io.context, r->from) : r->error;
        if (result == ENOTSUP)
        {
            snprintf(message, sizeof(message), "%s", gui_text("Unsupported file type", "不支持此文件类型"));
        }
        else if (result > 0)
        {
            const char* why = failure(result);
            if (result == EINVAL)
            {
                why = gui_text("Invalid or unsafe archive.", "压缩包无效或不安全。");
            }
            if (why)
            {
                snprintf(message, sizeof(message), "%s", why);
            }
            else
            {
                snprintf(
                    message,
                    sizeof(message),
                    "%s",
                    gui_text("Cannot open file. Check access and retry.", "无法打开文件。请检查权限后重试。")
                );
            }
        }
        else
        {
            snprintf(
                message,
                sizeof(message),
                result == FILES_PICTURE ? gui_text("Opened picture %s", "已打开图片 %s")
                : result == FILES_MUSIC ? gui_text("Opened %s in Music", "已在音乐中打开 %s")
                : result == FILES_LOGS  ? gui_text("Opened %s in Logs", "已在日志中打开 %s")
                                        : gui_text("Opened %s in the editor", "已在编辑器中打开 %s"),
                r->name
            );
        }
    }
    if (start_error)
    {
        snprintf(message, sizeof(message), "%s", gui_text("Cannot open file", "无法打开文件"));
    }
    arc_free(&r->preview);
    free(r->batch.steps);
    r->batch.steps = NULL;
    files_controls(app);
    files_message(app, message);
}

static void start(files_app* app, enum files_operation operation, const char* directory)
{
    files_request* r = &app->request;
    r->operation = operation;
    r->sort = app->sort;
    r->hidden = app->hidden;
    snprintf(r->cwd, sizeof(r->cwd), "%s", directory);
    snprintf(app->name_before, sizeof(app->name_before), "%s", app->name_entry->text);
    snprintf(app->path_before, sizeof(app->path_before), "%s", app->path_entry->text);
    app->chosen[0] = 0;
    app->last_selected = app->list->selected;
    app->pending = 1;
    files_forget_question(app);
    files_controls(app);
    if (operation == FILES_LIST && app->io.watch)
    {
        app->io.watch(app->io.context, r->cwd);
    }
    if (!r->automatic && app->io.queue.submit)
    {
        files_message(app, gui_text("Working...", "正在处理…"));
    }
    gui_io_submit(
        app->io.queue,
        (gui_io_work){
            run_files,
            operation == FILES_LIST   ? listed
            : operation == FILES_OPEN ? opened
                                      : changed,
            app
        }
    );
}

void files_refresh(files_app* app)
{
    if (!app->pending && !app->conflict && !app->purge.count && !app->preview->visible)
    {
        app->request = (files_request){.automatic = 1};
        start(app, FILES_LIST, app->cwd);
    }
}

void files_removed(files_app* app)
{
    if (app->pending || app->quit)
    {
        return;
    }
    if (app->conflict)
    {
        files_choose(app, 0);
        return;
    }
    app->returning_home = app->request.refresh && app->request.error ? 2 : 1;
    files_chdir(app, app->places.count ? app->places.paths[0] : "/");
}

void files_chdir(files_app* app, const char* path)
{
    files_reveal(app, path, NULL);
}

void files_reveal(files_app* app, const char* path, const char* name)
{
    if (app->pending || app->conflict)
    {
        return;
    }
    if (path && strlen(path) >= FILES_PATH_MAX)
    {
        files_message(app, gui_text("Path too long", "路径太长"));
        return;
    }
    files_hide_preview(app);
    app->request = (files_request){0};
    if (name && strlen(name) < sizeof(app->request.name))
    {
        strcpy(app->request.name, name);
    }
    char clean[FILES_PATH_MAX];
    if (path && *path == '/')
    {
        strcpy(clean, path);
        clean_path(clean);
        path = clean;
    }
    start(app, FILES_LIST, path && *path ? path : "/");
}

static void go_up(files_app* app)
{
    if (app->preview->visible)
    {
        files_hide_preview(app);
        return;
    }
    if (files_in_trash(app))
    {
        files_chdir(app, app->places.paths[0]);
        return;
    }
    char parent[FILES_PATH_MAX];
    strcpy(parent, app->cwd);
    char* slash = strrchr(parent, '/');
    if (!slash || (slash == parent && !parent[1]))
    {
        return;
    }
    slash[slash == parent] = 0;
    files_chdir(app, parent);
}

static int item_path(files_app* app, files_entry* entry, file_path* out)
{
    out->device = entry->device;
    out->inode = entry->inode;
    if (files_in_trash(app))
    {
        strcpy(out->path, entry->record);
        return 0;
    }
    return files_join(out->path, sizeof(out->path), app->cwd, entry->name) ? ENAMETOOLONG : 0;
}

/* What a command names: the only marked item, even with the cursor elsewhere. */
static files_entry* subject(files_app* app)
{
    if (app->marked == 1)
    {
        for (size_t i = 0; i < app->count; i++)
        {
            if (app->entries[i].selected)
            {
                return app->entries + i;
            }
        }
    }
    return selected(app);
}

static int collect(files_app* app, files_batch* batch, int single)
{
    size_t count = single ? 0 : app->marked;
    if (!selected(app))
    {
        return ENOENT;
    }
    batch->steps = calloc(count ? count : 1, sizeof(files_step));
    if (!batch->steps)
    {
        return ENOMEM;
    }
    for (size_t i = 0; i < app->count; i++)
    {
        if (count ? !app->entries[i].selected : i != (size_t)app->list->selected)
        {
            continue;
        }
        if (item_path(app, app->entries + i, &batch->steps[batch->count++].source))
        {
            return ENAMETOOLONG;
        }
    }
    return 0;
}

static int destination(files_app* app, const char* name, char* path)
{
    if (!name || !*name)
    {
        return EINVAL;
    }
    if (*name == '/')
    {
        if (strlen(name) >= FILES_PATH_MAX)
        {
            return ENAMETOOLONG;
        }
        strcpy(path, name);
    }
    else if (files_join(path, FILES_PATH_MAX, app->cwd, name))
    {
        return ENAMETOOLONG;
    }
    if (path[0] == '/')
    {
        clean_path(path);
    }
    return 0;
}

static int build_request(files_app* app, int command, const char* drop)
{
    files_request* r = &app->request;
    files_entry* entry = selected(app);
    const char* name = app->name_entry->text;
    if (command == UNDO)
    {
        if (!app->histories)
        {
            return ENODATA;
        }
        r->batch = app->history[--app->histories];
        r->operation = r->batch.trash ? FILES_RESTORE : FILES_MOVE;
        r->undo = 1;
        return 0;
    }
    if (command == EMPTY)
    {
        r->operation = FILES_EMPTY;
        return 0;
    }
    if (command == FOLDER || command == RENAME)
    {
        if (!*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
        {
            return EINVAL;
        }
        if (strlen(name) >= FILES_NAME_MAX)
        {
            return ENAMETOOLONG;
        }
    }
    if (command == FOLDER)
    {
        r->operation = FILES_MKDIR;
        strcpy(r->name, name);
        return destination(app, name, r->to);
    }
    if (command == PASTE)
    {
        if (!app->clip_count)
        {
            return ENODATA;
        }
        r->pasting = 1;
        r->batch.steps = calloc(app->clip_count, sizeof(files_step));
        if (!r->batch.steps)
        {
            return ENOMEM;
        }
        r->batch.count = app->clip_count;
        for (size_t i = 0; i < r->batch.count; i++)
        {
            r->batch.steps[i].source = app->clipboard[i];
        }
        drop = app->cwd;
        command = app->cut ? MOVE : COPY;
    }
    files_entry* item = entry;
    if (!r->pasting)
    {
        int single = command == INFO || command == OPEN || command == EXTRACT || command == RENAME;
        int error = collect(app, &r->batch, single);
        if (error)
        {
            return error;
        }
        item = single ? entry : subject(app);
        r->directory = item->directory || (command == OPEN && item->link);
        strcpy(r->name, item->name);
    }
    files_step* steps = r->batch.steps;
    strcpy(r->from, steps[0].source.path);
    if (command == CUT || command == REMEMBER)
    {
        file_path* clip = calloc(r->batch.count, sizeof(*clip));
        if (!clip)
        {
            return ENOMEM;
        }
        for (size_t i = 0; i < r->batch.count; i++)
        {
            clip[i] = steps[i].source;
        }
        free(app->clipboard);
        app->clipboard = clip;
        app->clip_count = r->batch.count;
        app->cut = command == CUT;
        return 0;
    }
    if (command == OPEN)
    {
        r->operation = FILES_OPEN;
        return 0;
    }
    if (command == INFO)
    {
        r->operation = FILES_INFO;
        return 0;
    }
    if (command == TRASH || command == RESTORE)
    {
        r->operation = command == TRASH ? FILES_REMOVE : FILES_RESTORE;
        return 0;
    }
    char automatic[FILES_NAME_MAX + 16];
    if (command == EXTRACT)
    {
        r->operation = FILES_EXTRACT;
        if (app->preview->visible)
        {
            steps[0].source = app->archive_source;
        }
        if (!*name || !strcmp(name, entry->name))
        {
            snprintf(automatic, sizeof(automatic), "%s.out", entry->name);
            name = automatic;
        }
    }
    else if (command == PACK)
    {
        r->operation = FILES_PACK;
        if (!*name || !strcmp(name, entry->name))
        {
            snprintf(automatic, sizeof(automatic), "%s.zip", item->name);
            name = automatic;
        }
        size_t n = strlen(name);
        if (n >= 7 && !strcmp(name + n - 7, ".tar.gz"))
        {
            r->format = ARC_GZIP;
        }
        else if (n >= 4 && !strcmp(name + n - 4, ".tar"))
        {
            r->format = ARC_TAR;
        }
        else if (n >= 4 && !strcmp(name + n - 4, ".zip"))
        {
            r->format = (app->mods & GUI_MOD_SHIFT) ? ARC_STORE : ARC_ZIP;
        }
        else
        {
            return ENOEXEC;
        }
    }
    else
    {
        r->operation = command == MOVE ? FILES_MOVE : command == RENAME ? FILES_RENAME : FILES_COPY;
    }
    char target[FILES_PATH_MAX];
    int folder =
        drop
        || ((command == COPY || command == MOVE) && (r->batch.count > 1 || (*name && name[strlen(name) - 1] == '/')));
    if (!drop && entry && !strcmp(name, entry->name) && (command == COPY || command == MOVE || command == RENAME))
    {
        return EALREADY;
    }
    int error = destination(app, drop ? drop : name, target);
    if (error)
    {
        return error;
    }
    for (size_t i = 0; i < r->batch.count; i++)
    {
        if (folder)
        {
            if (files_join(steps[i].target, sizeof(steps[i].target), target, last_part(steps[i].source.path)))
            {
                return ENAMETOOLONG;
            }
        }
        else
        {
            strcpy(steps[i].target, target);
        }
    }
    strcpy(r->to, steps[0].target);
    if (strlen(last_part(r->to)) >= FILES_NAME_MAX)
    {
        return ENAMETOOLONG;
    }
    strcpy(r->name, last_part(r->to));
    return 0;
}

void files_drop(files_app* app, int command, const char* drop)
{
    if (app->pending || app->conflict)
    {
        return;
    }
    if (files_in_trash(app) && command != RESTORE && command != EMPTY && command != UNDO)
    {
        return;
    }
    if (app->preview->visible && command != EXTRACT)
    {
        return;
    }
    app->request = (files_request){0};
    files_request* r = &app->request;
    int error = build_request(app, command, drop);
    if (error || command == REMEMBER || command == CUT)
    {
        free(r->batch.steps);
        r->batch.steps = NULL;
        const char* reason = gui_text("Nothing selected", "没有选中任何项");
        if (error == EINVAL)
        {
            reason = gui_text("Type a name (without /) in the name field", "请先在名称栏输入名称（不含 /）");
        }
        if (error == ENAMETOOLONG)
        {
            reason = gui_text("Path too long", "路径太长");
        }
        if (error == EALREADY)
        {
            reason = gui_text("The new name is the same", "新名称和原来一样");
        }
        if (error == ENOMEM)
        {
            reason = gui_text("Not enough memory", "内存不足");
        }
        if (error == ENOEXEC)
        {
            reason = gui_text("Use a .zip, .tar or .tar.gz name", "请输入以 .zip、.tar 或 .tar.gz 结尾的名称");
        }
        if (error == ENODATA)
        {
            reason = command == UNDO ? gui_text("Nothing to undo", "没有可撤销的操作")
                                     : gui_text("Copy or cut files first", "请先复制或剪切文件");
        }
        if (!error)
        {
            reason = command == CUT ? gui_text("Ctrl+V moves into the current folder", "按 Ctrl+V 移至当前文件夹")
                                    : gui_text("Ctrl+V copies into the current folder", "按 Ctrl+V 复制到当前文件夹");
        }
        files_message(app, reason);
        return;
    }
    if (r->operation == FILES_OPEN && r->directory)
    {
        char path[FILES_PATH_MAX];
        strcpy(path, r->from);
        free(r->batch.steps);
        r->batch.steps = NULL;
        files_chdir(app, path);
        return;
    }
    files_hide_preview(app);
    start(app, r->operation, app->cwd);
}

void files_command(files_app* app, int command)
{
    if (command == CANCEL)
    {
        if (app->conflict)
        {
            files_choose(app, 0);
        }
        else if (app->pending && app->request.operation != FILES_LIST)
        {
            atomic_store(&app->request.cancel, 1);
            files_message(app, gui_text("Cancelling...", "正在取消…"));
        }
        return;
    }
    if (app->pending || app->conflict)
    {
        return;
    }
    if (command == UP)
    {
        go_up(app);
        return;
    }
    if (app->preview->visible && command != EXTRACT)
    {
        return;
    }
    if (app->purge.count && command == TRASH)
    {
        files_request* r = &app->request;
        *r = (files_request){.batch = app->purge};
        app->purge = (files_batch){0};
        strcpy(r->from, r->batch.steps->source.path);
        snprintf(r->name, sizeof(r->name), "%.*s", FILES_NAME_MAX - 1, last_part(r->from));
        start(app, FILES_PURGE, app->cwd);
        return;
    }
    if (app->purge.count)
    {
        files_message(app, "");
    }
    if (command == VIEW)
    {
        app->icons = !app->icons;
        files_controls(app);
        files_show_cursor(app);
        app->ui.dirty = 1;
        return;
    }
    if (command == SORT || command == HIDDEN)
    {
        if (command == SORT)
        {
            app->sort = (app->sort + 1) % 3;
        }
        else
        {
            app->hidden = !app->hidden;
        }
        files_refresh(app);
        return;
    }
    if (files_in_trash(app))
    {
        if (command == OPEN)
        {
            command = RESTORE;
        }
        if (command == TRASH)
        {
            command = EMPTY;
        }
        if (command == EMPTY && !app->empty_question)
        {
            gui_focus(&app->ui, app->list);
            app->empty_question = !files_message(
                app,
                gui_text(
                    "Permanently empty Trash? Press Delete again.",
                    "确定要清空回收站吗？再按 Delete 将永久删除所有内容。"
                )
            );
            return;
        }
    }
    else if (command == TRASH && selected(app) && app->confirm_delete != app->list->selected)
    {
        char message[512];
        size_t count = app->marked;
        if (count > 1)
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Trash %lu items? Press Delete again", "将 %lu 项移入回收站？再按 Delete 确认"),
                (unsigned long)count
            );
        }
        else
        {
            snprintf(
                message,
                sizeof(message),
                gui_text("Move to Trash? Press Delete again: %s", "移入回收站？再按 Delete 确认：%s"),
                subject(app)->name
            );
        }
        gui_focus(&app->ui, app->list);
        app->confirm_delete = files_message(app, message) ? -1 : app->list->selected;
        return;
    }
    files_drop(app, command, NULL);
}

int files_writing(const files_app* app)
{
    return app->pending && app->request.operation != FILES_LIST && app->request.operation != FILES_OPEN
           && app->request.operation != FILES_INFO;
}

void files_request_quit(files_app* app)
{
    if (files_writing(app))
    {
        app->quit_after_write = 1;
        files_message(app, "");
        return;
    }
    if (app->write_error && !refused_cleanly(app->write_error))
    {
        files_message(
            app,
            gui_text("Write failed. Retry or Ctrl+Shift+Q to quit", "写入失败。请重试或按 Ctrl+Shift+Q 退出")
        );
        return;
    }
    app->quit = 1;
}

void files_free(files_app* app)
{
    gui_ui_free(&app->ui);
    free(app->entries);
    app->marked = 0;
    app->entries = NULL;
    if (!app->pending)
    {
        free(app->request.batch.steps);
    }
    free(app->clipboard);
    free(app->purge.steps);
    for (size_t i = 0; i < app->histories; i++)
    {
        free(app->history[i].steps);
    }
    free(app->cache);
}
