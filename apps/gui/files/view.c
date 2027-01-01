#include "view.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int row(files_app* app)
{
    return app->icons ? FILES_SIDE + gui_row_height(&app->ui) + 4 : gui_row_height(&app->ui);
}

int files_columns(files_app* app)
{
    int n = app->icons ? (app->list->width - 8) / 104 : 1;
    return n ? n : 1;
}

int files_page(files_app* app)
{
    int n = (app->list->height - 4) / row(app);
    return (n > 0 ? n : 1) * files_columns(app);
}

static void scroll(files_app* app, int top)
{
    int cols = files_columns(app);
    int max = ((int)app->count + cols - 1) / cols * cols - files_page(app);
    if (top > max)
    {
        top = max;
    }
    top = top > 0 ? top / cols * cols : 0;
    app->ui.dirty |= app->list->top != top;
    app->list->top = top;
}

void files_show_cursor(files_app* app)
{
    int top = app->list->top, at = app->list->selected;
    int page = files_page(app), cols = files_columns(app);
    top = top / cols * cols;
    if (at < top)
    {
        top = at;
    }
    if (at >= top + page)
    {
        top = at - page + cols;
    }
    scroll(app, top);
}

void files_clear_marks(files_app* app)
{
    for (size_t i = 0; app->marked && i < app->count; i++)
    {
        app->marked -= app->entries[i].selected;
        app->entries[i].selected = 0;
    }
    app->ui.dirty = 1;
}

static void choose_row(files_app* app, int at, unsigned mods)
{
    if (!app->count)
    {
        return;
    }
    if (at < 0)
    {
        at = 0;
    }
    if ((size_t)at >= app->count)
    {
        at = app->count - 1;
    }
    int old = app->list->selected;
    if (mods & GUI_MOD_SHIFT)
    {
        if (!(mods & GUI_MOD_CTRL))
        {
            files_clear_marks(app);
        }
        int first = app->anchor < at ? app->anchor : at;
        int last = app->anchor > at ? app->anchor : at;
        for (int i = first; i <= last; i++)
        {
            app->marked += !app->entries[i].selected;
            app->entries[i].selected = 1;
        }
    }
    else if (mods & GUI_MOD_CTRL)
    {
        if (!app->marked && at != old)
        {
            app->entries[old].selected = 1;
            app->marked++;
        }
        app->marked -= app->entries[at].selected;
        app->entries[at].selected ^= 1;
        app->marked += app->entries[at].selected;
        app->anchor = at;
    }
    else
    {
        files_clear_marks(app);
        app->anchor = at;
    }
    app->list->selected = at;
    app->ui.dirty = 1;
    files_forget_question(app);
    files_sync_name(app);
    files_show_cursor(app);
}

static void activate(gui_widget* widget, int index, void* user)
{
    files_app* app = user;
    if (widget == app->sidebar)
    {
        if (index >= 0 && index < app->places.count)
        {
            files_chdir(app, app->places.paths[index]);
            gui_focus(&app->ui, app->list);
        }
    }
    else if (widget == app->path_entry)
    {
        char path[FILES_PATH_MAX];
        if (*widget->text == '/' || !*widget->text)
        {
            files_chdir(app, widget->text);
        }
        else if (files_in_trash(app) || files_join(path, sizeof(path), app->cwd, widget->text))
        {
            files_message(app, gui_text("Enter an absolute path", "请输入绝对路径"));
        }
        else
        {
            files_chdir(app, path);
        }
        gui_focus(&app->ui, app->list);
    }
    else if (widget == app->up_button)
    {
        files_command(app, UP);
    }
    else if (widget == app->list || widget == app->open_button)
    {
        files_command(app, OPEN);
    }
    else if (widget == app->copy_button)
    {
        files_command(app, COPY);
    }
    else if (widget == app->rename_button)
    {
        files_command(app, RENAME);
    }
    else if (widget == app->delete_button)
    {
        files_command(app, TRASH);
    }
    else if (widget == app->folder_button)
    {
        files_command(app, FOLDER);
    }
    else if (widget == app->cancel_button)
    {
        files_command(app, CANCEL);
    }
    else
    {
        for (int i = 0; i < 8; i++)
        {
            if (widget == app->tools[i])
            {
                files_command(app, i);
                return;
            }
        }
        for (int i = 0; i < 4; i++)
        {
            if (widget == app->choices[i])
            {
                if (i == 3)
                {
                    app->all ^= 1;
                    files_controls(app);
                }
                else
                {
                    files_choose(app, i + 1);
                }
                return;
            }
        }
    }
}

static const char* location(files_places* places, int i)
{
    if (!i)
    {
        return gui_text("Home", "主目录");
    }
    if (i == 1)
    {
        return gui_text("Trash", "回收站");
    }
    if (i == 2)
    {
        return gui_text("Disk /", "磁盘 /");
    }
    const char* name = strrchr(places->paths[i], '/') + 1;
    if (!strcmp(name, "Desktop"))
    {
        return gui_text("Desktop", "桌面");
    }
    if (!strcmp(name, "Documents"))
    {
        return gui_text("Documents", "文档");
    }
    if (!strcmp(name, "Downloads"))
    {
        return gui_text("Downloads", "下载");
    }
    if (!strcmp(name, "Pictures"))
    {
        return gui_text("Pictures", "图片");
    }
    if (!strcmp(name, "Music"))
    {
        return gui_text("Music", "音乐");
    }
    if (!strcmp(name, "Videos"))
    {
        return gui_text("Videos", "视频");
    }
    return name;
}

void files_controls(files_app* app)
{
    int busy = app->pending && app->request.operation != FILES_LIST;
    int trash = files_in_trash(app);
    gui_set_text(app->tools[VIEW], app->icons ? gui_text("List", "列表") : gui_text("Icons", "图标"));
    gui_set_text(
        app->tools[SORT],
        app->sort == 1   ? gui_text("Size", "大小")
        : app->sort == 2 ? gui_text("Z–A", "降序")
                         : gui_text("A–Z", "升序")
    );
    app->tools[HIDDEN]->primary = app->hidden;
    gui_set_text(app->open_button, trash ? gui_text("Restore", "还原") : gui_text("Open", "打开"));
    gui_set_text(app->delete_button, trash ? gui_text("Empty", "清空") : gui_text("Trash", "回收站"));
    app->cancel_button->visible = busy || app->conflict;
    for (int i = 0; i < 8; i++)
    {
        app->tools[i]->visible = !busy && !app->conflict;
        app->tools[i]->disabled = app->preview->visible ? i != EXTRACT : trash && i != UNDO && i != VIEW && i != SORT;
    }
    for (int i = 0; i < 4; i++)
    {
        app->choices[i]->visible = app->conflict;
    }
    app->choices[3]->primary = app->all;
    app->copy_button->disabled = app->rename_button->disabled = app->folder_button->disabled =
        trash || app->preview->visible;
    app->delete_button->disabled = app->open_button->disabled = app->preview->visible;
    gui_widget* focus = gui_focused(&app->ui);
    if (focus && (!focus->visible || focus->disabled))
    {
        gui_focus(&app->ui, app->preview->visible ? app->preview : app->list);
    }
    if (app->places.count)
    {
        int same = app->sidebar->item_count == app->places.count;
        for (int i = 0; same && i < app->places.count; i++)
        {
            same = !strcmp(location(&app->places, i), app->sidebar->items[i]);
        }
        if (!same)
        {
            gui_list_clear(app->sidebar);
            for (int i = 0; i < app->places.count; i++)
            {
                if (gui_list_add(app->sidebar, location(&app->places, i)))
                {
                    break;
                }
            }
        }
        for (int i = 0; i < app->sidebar->item_count; i++)
        {
            if (!strcmp(app->cwd, app->places.paths[i]))
            {
                app->sidebar->selected = i;
                break;
            }
        }
    }
    app->ui.dirty = 1;
}

void files_hide_preview(files_app* app)
{
    if (!app->preview->visible)
    {
        return;
    }
    app->preview->visible = 0;
    app->list->visible = 1;
    gui_list_clear(app->preview);
    gui_focus(&app->ui, app->list);
    files_controls(app);
    files_message(app, "");
}

int files_init(files_app* app, gui_fontset* fonts, gui_chrome* chrome, const files_io* io, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->fonts = fonts;
    app->chrome = chrome;
    app->io = *io;
    app->width = width;
    app->height = height;
    app->confirm_delete = app->drop = -1;
    app->last_selected = -2;
    gui_ui* ui = &app->ui;
    gui_ui_init(ui, fonts);
    ui->bold = chrome ? chrome->title : NULL;
    int left = GUI_CONTENT_X + 8, right = width - GUI_CONTENT_X - 8, top = GUI_CONTENT_Y + 8;
    int actions = height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT - 34;
    int y = top + 68, h = actions - y - 8, x = left + 120;
    app->up_button = gui_button(ui, left, top, 48, 26, gui_text("Up", "上级"), activate, app);
    app->path_entry = gui_entry(ui, left + 56, top, right - left - 56, 26, "", activate, app);
    app->sidebar = gui_list(ui, left, y, 112, h, activate, app);
    app->list = gui_list(ui, x, y, right - x, h, activate, app);
    app->preview = gui_list(ui, x, y, right - x, h, NULL, app);
    app->name_entry = gui_entry(ui, left, actions, 168, 26, "", NULL, app);
    x = left + 176;
    int step = (right - x + 6) / 5, w = step - 6;
    app->open_button = gui_button(ui, x, actions, w, 26, gui_text("Open", "打开"), activate, app);
    app->copy_button = gui_button(ui, x + step, actions, w, 26, gui_text("Copy", "复制"), activate, app);
    app->rename_button = gui_button(ui, x + 2 * step, actions, w, 26, gui_text("Rename", "重命名"), activate, app);
    app->delete_button = gui_button(ui, x + 3 * step, actions, w, 26, gui_text("Trash", "回收站"), activate, app);
    app->folder_button = gui_button(ui, x + 4 * step, actions, w, 26, gui_text("Folder", "文件夹"), activate, app);
    app->status =
        gui_label(ui, left, height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!app->up_button || !app->path_entry || !app->list || !app->name_entry || !app->open_button || !app->copy_button
        || !app->rename_button || !app->delete_button || !app->folder_button || !app->status || !app->sidebar
        || !app->preview)
    {
        return -1;
    }
    app->preview->visible = app->status->visible = 0;
    app->open_button->primary = 1;
    const char* tools[] = {
        gui_text("Icons", "图标"),
        gui_text("A–Z", "升序"),
        gui_text("Hidden", "隐藏项"),
        gui_text("Move", "移动"),
        gui_text("Info", "属性"),
        gui_text("Undo", "撤销"),
        gui_text("Pack", "压缩"),
        gui_text("Extract", "解压")
    };
    step = (right - left + 6) / 8;
    for (int i = 0; i < 8; i++)
    {
        app->tools[i] = gui_button(ui, left + i * step, top + 34, step - 6, 26, tools[i], activate, app);
        if (!app->tools[i])
        {
            return -1;
        }
    }
    const char* choices[] = {
        gui_text("Replace", "替换"),
        gui_text("Keep both", "都保留"),
        gui_text("Skip", "跳过"),
        gui_text("For all", "应用到全部")
    };
    step = (right - left + 6) / 5;
    for (int i = 0; i < 4; i++)
    {
        app->choices[i] = gui_button(ui, left + i * step, top + 34, step - 6, 26, choices[i], activate, app);
        if (!app->choices[i])
        {
            return -1;
        }
    }
    app->cancel_button =
        gui_button(ui, left + 4 * step, top + 34, step - 6, 26, gui_text("Cancel", "取消"), activate, app);
    if (!app->cancel_button)
    {
        return -1;
    }
    app->cache = calloc(FILES_THUMBS, sizeof(files_thumb));
    files_controls(app);
    gui_focus(ui, app->list);
    return 0;
}

static const char* file_name(void* context, int row)
{
    files_app* app = context;
    return app->entries[row].name;
}

static int navigation(files_app* app, const gui_key* key)
{
    int at = app->list->selected, cols = files_columns(app);
    int match = gui_prefix_key(&app->ui.prefix, key, at, (int)app->count, file_name, app);
    if (match >= 0)
    {
        choose_row(app, match, 0);
        return 1;
    }
    switch (key->sym)
    {
        case GUI_KEY_UP:
            at -= cols;
            break;
        case GUI_KEY_DOWN:
            at += cols;
            break;
        case GUI_KEY_LEFT:
            at--;
            break;
        case GUI_KEY_RIGHT:
            at++;
            break;
        case GUI_KEY_HOME:
            at = 0;
            break;
        case GUI_KEY_END:
            at = (int)app->count - 1;
            break;
        case GUI_KEY_PAGE_UP:
            at -= files_page(app);
            break;
        case GUI_KEY_PAGE_DOWN:
            at += files_page(app);
            break;
        default:
            return 0;
    }
    if ((key->mods & GUI_MOD_CTRL) && !(key->mods & GUI_MOD_SHIFT) && app->count)
    {
        files_forget_question(app);
        app->list->selected = at < 0 ? 0 : (size_t)at >= app->count ? (int)app->count - 1 : at;
        files_sync_name(app);
        files_show_cursor(app);
    }
    else
    {
        choose_row(app, at, key->mods);
    }
    return 1;
}

void files_key(files_app* app, const gui_key* key)
{
    app->mods = gui_key_track_mods(key->mods, key->code, key->pressed);
    if (!key->pressed)
    {
        return;
    }
    gui_widget* focus = gui_focused(&app->ui);
    int list = focus == app->list;
    int ch = key->sym == GUI_KEY_CHAR ? tolower((unsigned char)key->utf8[0]) : 0;
    if (key->pressed == 2)
    {
        if (list)
        {
            navigation(app, key);
            return;
        }
        if ((focus == app->name_entry || focus == app->path_entry || focus == app->preview || focus == app->sidebar)
            && key->sym < GUI_KEY_F1 && key->sym != GUI_KEY_ENTER)
        {
            gui_ui_key(&app->ui, key);
        }
        return;
    }

    if ((key->mods & GUI_MOD_CTRL) && ch == 'q')
    {
        if ((app->quit_after_write || app->write_error) && (key->mods & GUI_MOD_SHIFT))
        {
            app->force_quit = app->quit = 1;
        }
        else
        {
            files_request_quit(app);
        }
        return;
    }
    if (app->conflict)
    {
        if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT | GUI_MOD_SUPER))
        {
            return;
        }
        gui_widget* answers[] =
            {app->cancel_button, app->choices[0], app->choices[1], app->choices[2], app->choices[3]};
        gui_answer_key(&app->ui, key, answers, 5);
        if (ch == 'a')
        {
            app->all ^= 1;
            files_controls(app);
        }
        if (ch == 'r' || ch == 'k' || ch == 's')
        {
            files_choose(app, ch == 'r' ? FILES_REPLACE : ch == 'k' ? FILES_KEEP : FILES_SKIP);
        }
        if (key->sym == GUI_KEY_ESCAPE)
        {
            files_choose(app, 0);
        }
        return;
    }
    if (key->sym == GUI_KEY_ESCAPE)
    {
        files_pointer_cancel(app);
        if (app->quit_after_write)
        {
            app->quit_after_write = 0;
            files_message(app, gui_text("Working...", "正在处理…"));
            return;
        }
        if (app->pending)
        {
            files_command(app, CANCEL);
        }
        files_forget_question(app);
        files_hide_preview(app);
        gui_focus(&app->ui, app->list);
        return;
    }
    if (key->mods & GUI_MOD_CTRL)
    {
        switch (ch)
        {
            case 'l':
                gui_focus(&app->ui, app->path_entry);
                return;
            case 'n':
                gui_focus(&app->ui, app->name_entry);
                return;
            case 'h':
                files_command(app, HIDDEN);
                return;
            case 'i':
                files_command(app, INFO);
                return;
            case 'z':
                files_command(app, UNDO);
                return;
            case '1':
                if (app->icons)
                {
                    files_command(app, VIEW);
                }
                return;
            case '2':
                if (!app->icons)
                {
                    files_command(app, VIEW);
                }
                return;
            case 's':
                files_command(app, SORT);
                return;
            case 'r':
                files_forget_question(app);
                files_refresh(app);
                return;
            case 't':
                files_chdir(app, FILES_TRASH);
                gui_focus(&app->ui, app->list);
                return;
        }
        if (list)
        {
            if (ch == 'a')
            {
                app->marked = app->count;
                for (size_t i = 0; i < app->count; i++)
                {
                    app->entries[i].selected = 1;
                }
                files_forget_question(app);
                app->ui.dirty = 1;
                return;
            }
            if (ch == 'c' || ch == 'x' || ch == 'v')
            {
                files_command(app, ch == 'c' ? REMEMBER : ch == 'x' ? CUT : PASTE);
                return;
            }
        }
    }
    if ((key->mods & GUI_MOD_ALT) && key->sym == GUI_KEY_HOME)
    {
        files_chdir(app, app->places.paths[0]);
        gui_focus(&app->ui, app->list);
        return;
    }
    switch (key->sym)
    {
        case GUI_KEY_F2:
            files_command(app, RENAME);
            return;
        case GUI_KEY_F5:
            files_command(app, COPY);
            return;
        case GUI_KEY_F6:
            files_command(app, MOVE);
            return;
        case GUI_KEY_F7:
            files_command(app, FOLDER);
            return;
        case GUI_KEY_F8:
            files_command(app, PACK);
            return;
        case GUI_KEY_F9:
            files_command(app, EXTRACT);
            return;
        default:
            break;
    }
    if (list)
    {
        if ((app->empty_question || app->purge.count) && key->sym == GUI_KEY_ENTER)
        {
            files_message(app, "");
            return;
        }
        if (ch == ' ')
        {
            app->ui.prefix.text[0] = 0;
            choose_row(app, app->list->selected, GUI_MOD_CTRL);
            return;
        }
        if (navigation(app, key))
        {
            return;
        }
        if (key->sym == GUI_KEY_DELETE)
        {
            files_command(app, TRASH);
            return;
        }
    }
    if ((list || focus == app->preview) && key->sym == GUI_KEY_BACKSPACE)
    {
        files_command(app, UP);
        return;
    }
    if (gui_ui_key(&app->ui, key) < 0)
    {
        files_message(app, gui_text("Copy failed", "复制失败"));
    }
    files_sync_name(app);
}

static int inside(gui_widget* w, int x, int y)
{
    return w->visible && x >= w->x + 2 && y >= w->y + 2 && x < w->x + w->width - 2 && y < w->y + w->height - 2;
}

static int hit(files_app* app, int x, int y)
{
    gui_widget* w = app->list;
    if (!inside(w, x, y))
    {
        return -1;
    }
    int cols = files_columns(app);
    int col = (x - w->x - 2) / ((w->width - 8) / cols);
    int index = (y - w->y - 2) / row(app) * cols + col;
    if (col >= cols || index >= files_page(app) || (size_t)(w->top + index) >= app->count)
    {
        return -1;
    }
    return w->top + index;
}

static int place_at(files_app* app, int x, int y)
{
    gui_widget* w = app->sidebar;
    if (!inside(w, x, y))
    {
        return -1;
    }
    int i = w->top + (y - w->y - 2) / gui_row_height(&app->ui);
    return i < w->item_count ? i : -1;
}

void files_pointer_cancel(files_app* app)
{
    gui_ui_pointer_cancel(&app->ui);
    app->ui.dirty |= app->dragging;
    app->dragging = 0;
    app->drop = -1;
}

void files_pointer_button(files_app* app, int x, int y, unsigned button, int pressed)
{
    if (button != 0x110u || app->ui.reserved)
    {
        return;
    }
    if (pressed && gui_chrome_hit(app->width, x, y) == GUI_CHROME_CLOSE)
    {
        files_request_quit(app);
        return;
    }
    if (app->conflict && pressed && (y < app->cancel_button->y || y >= app->cancel_button->y + 26))
    {
        return;
    }
    int at = hit(app, x, y), place = place_at(app, x, y);
    if (!pressed && app->dragging)
    {
        int moving = app->dragging > 1 || abs(x - app->drag_x) > 4 || abs(y - app->drag_y) > 4;
        files_pointer_cancel(app);
        if (moving && !files_in_trash(app))
        {
            char path[FILES_PATH_MAX];
            const char* folder = NULL;
            if (place >= 0)
            {
                folder = app->places.paths[place];
            }
            else if (
                at >= 0 && (app->entries[at].directory || app->entries[at].link)
                && !files_join(path, sizeof(path), app->cwd, app->entries[at].name)
            )
            {
                folder = path;
            }
            else if (inside(app->up_button, x, y))
            {
                strcpy(path, app->cwd);
                char* slash = strrchr(path, '/');
                if (slash)
                {
                    slash[slash == path] = 0;
                    folder = path;
                }
            }
            if (folder)
            {
                if (!strcmp(folder, FILES_TRASH))
                {
                    files_drop(app, TRASH, NULL);
                }
                else
                {
                    files_drop(app, (app->mods & GUI_MOD_CTRL) ? COPY : MOVE, folder);
                }
            }
        }
        return;
    }
    if (pressed && at >= 0)
    {
        files_pointer_cancel(app);
        files_forget_question(app);
        gui_focus(&app->ui, app->list);
        if (!app->entries[at].selected || (app->mods & (GUI_MOD_SHIFT | GUI_MOD_CTRL)))
        {
            choose_row(app, at, app->mods);
        }
        else
        {
            app->list->selected = at;
            files_sync_name(app);
        }
        if (pressed == 2)
        {
            files_command(app, OPEN);
        }
        else
        {
            app->dragging = 1;
            app->drag_x = x;
            app->drag_y = y;
        }
        return;
    }
    if (pressed && inside(app->list, x, y))
    {
        files_forget_question(app);
        files_clear_marks(app);
        return;
    }
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    if (pressed && place >= 0)
    {
        activate(app->sidebar, place, app);
    }
    files_sync_name(app);
}

void files_pointer_motion(files_app* app, int x, int y)
{
    if (app->dragging && (abs(x - app->drag_x) > 4 || abs(y - app->drag_y) > 4))
    {
        app->dragging = 2;
        app->drop = hit(app, x, y);
        app->ui.dirty = 1;
    }
    else
    {
        gui_ui_pointer_motion(&app->ui, x, y);
    }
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
    if (inside(app->list, x, y))
    {
        scroll(app, app->list->top + steps * files_columns(app) * (app->icons ? 1 : 3));
    }
    else
    {
        gui_ui_wheel(&app->ui, x, y, steps);
    }
}

static files_thumb* lookup(files_app* app, int i)
{
    if (!app->cache || app->entries[i].directory || files_in_trash(app))
    {
        return NULL;
    }
    char path[FILES_PATH_MAX];
    if (files_join(path, sizeof(path), app->cwd, app->entries[i].name))
    {
        return NULL;
    }
    for (int k = 0; k < FILES_THUMBS; k++)
    {
        files_thumb* t = app->cache + k;
        if (t->generation == app->generation && !strcmp(t->path, path))
        {
            return t;
        }
    }
    return NULL;
}

int files_next_thumb(files_app* app, files_thumb* out)
{
    if (!app->cache || !app->icons || !app->list->visible || files_in_trash(app))
    {
        return 0;
    }
    int page = files_page(app);
    for (int i = app->list->top;
         i - app->list->top < page && (size_t)i < app->count && i - app->list->top < FILES_THUMBS;
         i++)
    {
        if (!app->entries[i].directory && !lookup(app, i))
        {
            *out = (files_thumb){.generation = app->generation};
            if (!files_join(out->path, sizeof(out->path), app->cwd, app->entries[i].name))
            {
                return 1;
            }
        }
    }
    return 0;
}

static void picture(gui_canvas* c, files_thumb* t, int x, int y)
{
    for (unsigned j = 0; j < t->height; j++)
    {
        for (unsigned i = 0; i < t->width; i++)
        {
            uint32_t pixel = t->pixels[j * FILES_SIDE + i];
            if (pixel >> 24)
            {
                gui_fill(c, x + i, y + j, 1, 1, (pixel << 8) >> 8);
            }
        }
    }
}

static void contents(files_app* app, gui_canvas* canvas)
{
    gui_widget* w = app->list;
    int cols = files_columns(app), cell = (w->width - 8) / cols, h = row(app), page = files_page(app);
    int focus = gui_focused(&app->ui) == w;
    gui_fill(canvas, w->x + 2, w->y + 2, w->width - 4, w->height - 4, GUI_SURFACE);
    for (int i = 0; i < page && (size_t)(i + w->top) < app->count; i++)
    {
        int index = w->top + i;
        files_entry* e = app->entries + index;
        int x = w->x + 2 + cell * (i % cols), y = w->y + 2 + h * (i / cols);
        int current = index == w->selected;
        int dark = focus && current;
        if (current || e->selected)
        {
            gui_fill(canvas, x, y, cell, h, dark ? OK_THEME_INK : GUI_SELECTED_BG);
        }
        if (e->selected)
        {
            gui_fill(canvas, x, y, 4, h, GUI_ACCENT);
        }
        if (app->drop == index && (e->directory || e->link))
        {
            gui_frame(canvas, x, y, cell, h, 2, GUI_ACCENT);
        }
        const char* text = w->items[index];
        int left = x + 8;
        if (app->icons)
        {
            files_thumb* t = lookup(app, index);
            if (t && t->width)
            {
                picture(canvas, t, x + (cell - (int)t->width) / 2, y + 4 + (FILES_SIDE - (int)t->height) / 2);
            }
            else
            {
                gui_icon_draw(
                    canvas,
                    gui_icon_find(e->directory ? "files" : "editor"),
                    x + (cell - 40) / 2,
                    y + 8,
                    40,
                    dark ? GUI_SURFACE : GUI_TEXT,
                    GUI_ACCENT
                );
            }
            text = e->name;
            int offset = (cell - gui_text_width(app->fonts, text, strlen(text))) / 2;
            if (offset > 8)
            {
                left = x + offset;
            }
        }
        gui_canvas_clip(canvas, x + 4, y, cell - 8, h);
        gui_draw_text(
            canvas,
            app->fonts,
            left,
            y + h - gui_row_height(&app->ui) + 3 + gui_fontset_ascent(app->fonts),
            text,
            strlen(text),
            dark ? GUI_SURFACE : GUI_TEXT
        );
        gui_canvas_unclip(canvas);
    }
    if ((int)app->count > page)
    {
        int track = w->height - 8;
        int size = (int)((int64_t)track * page / app->count);
        if (size < 12)
        {
            size = 12;
        }
        int max = ((int)app->count + cols - 1) / cols * cols - page;
        gui_fill_round(
            canvas,
            w->x + w->width - 7,
            w->y + 4 + (track - size) * w->top / max,
            4,
            size,
            2,
            GUI_TEXT_SECONDARY
        );
    }
}

void files_draw(files_app* app, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, app->width, app->height, GUI_CANVAS_BG);
    int count = app->list->item_count;
    app->list->item_count = 0;
    gui_ui_draw(&app->ui, canvas);
    app->list->item_count = count;
    if (count && app->list->visible)
    {
        contents(app, canvas);
    }
    if (app->cancel_button->visible && !app->conflict)
    {
        int x = app->up_button->x, y = app->cancel_button->y, width = app->cancel_button->x - x - 68;
        gui_fill_round(canvas, x, y + 10, width, 6, 3, GUI_SEPARATOR);
        gui_fill_round(canvas, x, y + 10, width * (int)app->progress / 100, 6, 3, GUI_ACCENT);
        char text[16];
        snprintf(text, sizeof(text), "%u%%", app->progress);
        gui_draw_text(canvas, app->fonts, x + width + 8, y + 18, text, strlen(text), GUI_TEXT);
    }
    gui_chrome_status(app->chrome, canvas, app->width, app->height, app->status->text);
    if (app->chrome)
    {
        gui_chrome_draw(
            app->chrome,
            canvas,
            app->width,
            app->height,
            files_in_trash(app) ? gui_text("Trash", "回收站") : app->cwd
        );
    }
}
