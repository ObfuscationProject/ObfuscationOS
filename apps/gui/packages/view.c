#include "find.h"
#include "packages.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* explanation(const char* code)
{
    if (!strcmp(code, "launcher"))
    {
        return gui_text(
            "Launcher ID already used by the system or another package.",
            "启动器标识已被系统或其他软件包使用。"
        );
    }
    if (!strcmp(code, "signature"))
    {
        return gui_text("The repository signature is missing, wrong or untrusted.", "软件源签名缺失、错误或不受信任。");
    }
    if (!strcmp(code, "network"))
    {
        return gui_text("Download failed. Check your network and the server.", "下载失败。请检查网络和服务器。");
    }
    if (!strcmp(code, "space"))
    {
        return gui_text("Not enough disk space. Free some space and try again.", "磁盘空间不足。请清理磁盘后重试。");
    }
    if (!strcmp(code, "newer"))
    {
        return gui_text("This version or a newer one is already installed.", "已安装相同或更新的版本。");
    }
    if (!strcmp(code, "index"))
    {
        return gui_text(
            "No usable package list. Check the repository in Terminal.",
            "软件包列表不可用。请在终端中检查软件源。"
        );
    }
    if (!strcmp(code, "manifest"))
    {
        return gui_text(
            "Cannot read all installed details. Removal is still possible.",
            "部分已安装详情无法读取，仍可移除。"
        );
    }
    if (!strcmp(code, "archive"))
    {
        return gui_text("A package is missing or damaged. Check the repository.", "软件包缺失或损坏。请检查软件源。");
    }
    if (!strcmp(code, "busy"))
    {
        return gui_text("Package manager is busy. Reload in a moment.", "软件包管理器正忙。请稍后刷新。");
    }
    if (!strcmp(code, "recover"))
    {
        return gui_text(
            "Interrupted change. Choose Repair to restore package state.",
            "更改中断。请选择修复以恢复软件包状态。"
        );
    }
    if (!strcmp(code, "cancel"))
    {
        return gui_text("Stopped. Completed changes are kept.", "已停止。已完成的更改仍然有效。");
    }
    if (!strcmp(code, "changed"))
    {
        return gui_text(
            "Packages changed. Review the new list before trying again.",
            "软件包已更改。请查看新列表后重试。"
        );
    }
    return gui_text("Change failed. Check package conflicts and disk space.", "更改失败。请检查软件包冲突和磁盘空间。");
}

static int decode(char* out, const char* hex)
{
    if (!strcmp(hex, "-"))
    {
        return 0;
    }
    char* start = out;
    const char* digits = "0123456789abcdef";
    for (; *hex; hex += 2)
    {
        const char *a = strchr(digits, hex[0]), *b = strchr(digits, hex[1]);
        if (!hex[1] || !a || !b)
        {
            return -1;
        }
        int c = (int)((a - digits) * 16 + (b - digits));
        *out++ = (char)c;
    }
    while (start < out)
    {
        uint32_t cp;
        size_t n = gui_utf8_next(start, (size_t)(out - start), &cp);
        if (cp < 32 || (cp >= 127 && cp < 160)
            || (cp == GUI_REPLACEMENT && (n != 3 || memcmp(start, "\xef\xbf\xbd", 3))))
        {
            memset(start, '?', n);
        }
        start += n;
    }
    return 0;
}

static int add_item(struct packages* p, const char* text)
{
    static const char* kinds[] = {"installed", "system", "install", "upgrade", "current", "newer"};
    char kind[12], summary[241], license[241];
    struct package row = {0};
    int end = 0;
    if (sscanf(
            text,
            "OK_PKG_ITEM kind=%11s name=%24[a-z0-9_+-] version=%23[0-9.-] token=%127s size=%9u download=%9u "
            "entries=%3u summary=%240s license=%240s%n",
            kind,
            row.name,
            row.version,
            row.token,
            &row.size,
            &row.download,
            &row.entries,
            summary,
            license,
            &end
        ) != 9
        || !end || text[end] || decode(row.summary, summary) || decode(row.license, license) || row.entries > 256
        || (row.download && row.download != row.size) || p->count >= INT_MAX / (int)sizeof(row))
    {
        return -1;
    }
    for (int i = 0; i <= NEWER; ++i)
    {
        if (strcmp(kind, kinds[i]))
        {
            continue;
        }
        row.kind = i;
        struct package* items = realloc(p->items, (p->count + 1u) * sizeof(row));
        if (!items)
        {
            return -1;
        }
        p->items = items;
        p->items[p->count++] = row;
        p->updates += i == UPDATE;
        return 0;
    }
    return -1;
}

static int addition(struct package* row, const char* value)
{
    size_t length = row->additions ? strlen(row->additions) : 0;
    size_t size = strlen(value);
    if (!size || size > 200 || length + size + 1 > 256 * 201)
    {
        return -1;
    }
    char* result = realloc(row->additions, length + size + 2);
    if (!result)
    {
        return -1;
    }
    row->additions = result;
    memcpy(result + length, value, size);
    result[length + size] = '\n';
    result[length + size + 1] = 0;
    return 0;
}

/* Apply reports one completion per reviewed package, in request order. */
static int completion(const struct packages* p, const char* line, const char* op)
{
    if (p->repairing)
    {
        return !strcmp(op, "recover")
               && (!strcmp(line, "OK_PKG op=recover state=clean") || !strncmp(line, "OK_PKG op=recover action=", 25));
    }
    int end = 0;
    if (p->update_index)
    {
        return sscanf(line, "OK_PKG op=update serial=%*10[0-9]%n", &end) == 0 && end && !line[end];
    }
    char name[25];
    if (sscanf(line, "OK_PKG op=%*s name=%24[a-z0-9_+-]%n", name, &end) != 1 || (line[end] && line[end] != ' '))
    {
        return 0;
    }
    int skip = p->done;
    for (int i = 0; i < p->count; i++)
    {
        if (packages_chosen(p, i) && !skip--)
        {
            const struct package* row = p->items + i;
            const char* expected = row->kind == INSTALLED ? "remove" : row->kind == INSTALL ? "install" : "upgrade";
            return !strcmp(op, expected) && !strcmp(name, row->name);
        }
    }
    return 0;
}

void packages_record(void* user, const char* text, size_t length)
{
    struct packages* p = user;
    char line[1024];
    if (length >= sizeof(line) || memchr(text, 0, length))
    {
        p->invalid = 1;
        return;
    }
    memcpy(line, text, length);
    line[length] = 0;
    if (!strncmp(line, "OK_PKG_ERROR reason=", 20))
    {
        p->error = explanation(line + 20);
        if (p->page == READING)
        {
            p->needs_repair |= !strcmp(line + 20, "recover");
        }
    }
    else if (p->page == READING)
    {
        if (p->complete)
        {
            p->invalid = 1;
        }
        else if (!strncmp(line, "OK_PKG_SOURCE ", 14))
        {
            int end = 0;
            p->invalid |=
                sscanf(line, "OK_PKG_SOURCE download=%9u space=%9u%n", &p->index_download, &p->index_space, &end) != 2
                || !end || line[end] || strpbrk(line, "+-") != NULL;
        }
        else if (!strncmp(line, "OK_PKG_ITEM ", 12))
        {
            p->invalid |= add_item(p, line) != 0;
        }
        else if (
            !strncmp(line, "OK_PKG_ADD ", 11) && p->count
            && (!strncmp(line + 11, "command=", 8) || !strncmp(line + 11, "notice=", 7))
        )
        {
            p->invalid |= addition(&p->items[p->count - 1], strchr(line, '=') + 1) != 0;
        }
        else if (!strcmp(line, "OK_PKG_END state=complete"))
        {
            p->complete = 1;
        }
        else
        {
            p->invalid = 1;
        }
    }
    else
    {
        char phase[16];
        if (!strncmp(line, "OK_PKG_PROGRESS ", 16))
        {
            char name[25];
            int end = 0;
            if (sscanf(line, "OK_PKG_PROGRESS phase=%15s name=%24[a-zA-Z0-9_+-]%n", phase, name, &end) != 2 || line[end]
                || (strcmp(phase, "download") && strcmp(phase, "commit") && strcmp(phase, "check")))
            {
                p->invalid = 1;
                return;
            }
            strcpy(p->active, name);
            if (!strcmp(phase, "commit") && p->done + 1 == p->total)
            {
                p->final_commit = 1;
                if (p->page == CHANGING)
                {
                    packages_page(p, CHANGING);
                }
            }
            p->phase = !strcmp(phase, "download") ? gui_text("Downloading", "正在下载")
                       : !strcmp(phase, "commit") ? gui_text("Applying changes", "正在应用更改")
                                                  : gui_text("Checking", "正在检查");
        }
        else if (sscanf(line, "OK_PKG op=%15s", phase) == 1)
        {
            /* A writer can finish an earlier transaction before our batch. */
            if (!p->repairing && !strcmp(phase, "recover"))
            {
                return;
            }
            if (p->done >= p->total || !completion(p, line, phase))
            {
                p->invalid = 1;
                return;
            }
            ++p->done;
        }
    }
}

static void clear_rows(struct packages* p)
{
    for (int i = 0; i < p->count; ++i)
    {
        free(p->items[i].additions);
    }
    free(p->items);
    p->items = NULL;
    p->index_download = p->index_space = 0;
    p->count = p->updates = p->invalid = p->complete = 0;
    gui_list_clear(p->list);
}

void packages_free(struct packages* p)
{
    gui_secret_clear(&p->password);
    if (p->list)
    {
        clear_rows(p);
    }
    gui_ui_free(&p->ui);
}

static int selected(struct packages* p)
{
    int index = p->list->selected;
    for (int i = 0; i < p->count; ++i)
    {
        if (p->items[i].visible && !index--)
        {
            return i;
        }
    }
    return -1;
}

static void selection(struct packages* p)
{
    int index = selected(p);
    enum pkg_kind kind = index < 0 ? SYSTEM : p->items[index].kind;
    p->remove->visible = kind == INSTALLED;
    p->change->visible = kind == INSTALL || kind == UPDATE;
    gui_set_text(p->change, kind == INSTALL ? gui_text("Install", "安装") : gui_text("Update", "更新"));
    p->all->disabled = !p->updates;
    gui_scroll_to(p->details, 0);
}

static int matches(const gui_pattern* pattern, const char* text)
{
    size_t size = strlen(text);
    return gui_pattern_next(pattern, text, size, 0) < size;
}

void packages_filter(struct packages* p)
{
    gui_list_clear(p->list);
    gui_pattern query;
    gui_pattern_set(&query, p->search, 0);
    for (int i = 0; i < p->count; ++i)
    {
        struct package* row = &p->items[i];
        int tab = p->tabs->selected;
        row->visible = (tab == 2   ? row->kind == UPDATE
                        : tab == 1 ? row->kind <= SYSTEM
                                   : row->kind >= INSTALL)
                       && (!query.length || matches(&query, row->name) || matches(&query, row->summary)
                           || (row->additions && matches(&query, row->additions)));
        if (row->visible)
        {
            char label[64];
            snprintf(label, sizeof(label), "%s   %s", row->name, row->version);
            if (gui_list_add(p->list, label))
            {
                row->visible = 0;
                p->error = gui_text("Not enough memory.", "内存不足。");
            }
        }
    }
    selection(p);
}

void packages_page(struct packages* p, enum pkg_page page)
{
    gui_secret_clear(&p->password);
    gui_ui_pointer_cancel(&p->ui);
    p->page = page;
    p->ui.dirty = 1;
    int browse = page == BROWSE;
    p->search->visible = p->tabs->visible = p->list->visible = p->refresh->visible = p->all->visible = browse;
    p->online->visible = browse && p->index_download && !p->needs_repair;
    p->repair->visible = browse && p->needs_repair;
    p->details->visible = browse || page == REVIEW;
    p->change->visible = p->remove->visible = 0;
    p->secret->visible = page == PASSWORD;
    p->accept->visible = page == REVIEW || page == PASSWORD || page == CLOSING;
    p->cancel->visible =
        !browse && page != READING && !(page == CHANGING && (p->stop || p->final_commit || p->closing || p->repairing));
    gui_set_text(
        p->accept,
        page == REVIEW    ? gui_text("Continue", "继续")
        : page == CLOSING ? gui_text("Close when done", "完成后关闭")
                          : gui_text("Apply", "应用")
    );
    gui_set_text(
        p->cancel,
        page == CLOSING    ? gui_text("Stay", "留下")
        : page == CHANGING ? gui_text("Stop safely", "安全停止")
                           : gui_text("Cancel", "取消")
    );
    gui_scroll_to(p->details, 0);
    if (browse)
    {
        selection(p);
    }
    gui_focus(
        &p->ui,
        browse && p->needs_repair ? p->repair
        : browse                  ? p->search
        : page == PASSWORD        ? p->secret
        : p->cancel->visible      ? p->cancel
                                  : NULL
    );
}

static void reload(struct packages* p)
{
    clear_rows(p);
    p->catalog_error = p->error = NULL;
    p->needs_repair = 0;
    p->reload = 1;
    packages_page(p, READING);
}

void packages_finish(void* user, int status)
{
    struct packages* p = user;
    if (p->page == READING)
    {
        if (status || p->invalid || !p->complete)
        {
            clear_rows(p);
            if (!p->error)
            {
                p->error = gui_text("Could not read packages. Try Reload.", "无法读取软件包。请刷新。");
            }
        }
        if (!p->tabs->selected && p->count && p->items[p->count - 1].kind <= SYSTEM)
        {
            p->tabs->selected = 1;
        }
        packages_filter(p);
        p->catalog_error = p->error;
        if (p->failed && p->result)
        {
            p->error = p->result;
        }
        packages_page(p, BROWSE);
        return;
    }
    p->failed = status || p->invalid || p->error || !p->total || p->done != p->total;
    if (p->closing && !p->failed)
    {
        p->quit = 1;
        return;
    }
    p->result = p->error          ? p->error
                : p->failed       ? gui_text(
                                        "Package manager stopped. Check the list before retrying.",
                                        "软件包管理器已停止。重试前请检查列表。"
                                    )
                : p->repairing    ? gui_text("Package state repaired.", "软件包状态已修复。")
                : p->update_index ? gui_text("Package list updated.", "软件包列表已更新。")
                                  : gui_text("Package changes complete.", "软件包更改已完成。");
    reload(p);
}

int packages_chosen(const struct packages* p, int index)
{
    return p->batch ? p->items[index].kind == UPDATE : p->selected == index;
}

static void review(struct packages* p, gui_widget* button)
{
    p->selected = selected(p);
    p->batch = button == p->all;
    p->repairing = button == p->repair;
    p->update_index = button == p->online;
    p->space = p->download = 0;
    p->total = p->done = p->stop = p->final_commit = p->closing = 0;
    p->error = p->result = NULL;
    p->active[0] = 0;
    p->phase = gui_text("Checking packages", "正在检查软件包");
    if (p->repairing)
    {
        p->total = 1;
        p->phase = gui_text("Repairing package state", "正在修复软件包状态");
        packages_page(p, REVIEW);
        return;
    }
    if (p->update_index)
    {
        p->total = 1;
        p->download = p->index_download;
        p->space = p->index_space;
        packages_page(p, REVIEW);
        return;
    }
    for (int i = 0; i < p->count; ++i)
    {
        if (!packages_chosen(p, i))
        {
            continue;
        }
        struct package* row = &p->items[i];
        if (row->kind != INSTALLED)
        {
            p->space += row->size + row->download;
            p->download += row->download;
        }
        ++p->total;
    }
    if (p->total)
    {
        packages_page(p, REVIEW);
    }
}

static void action(gui_widget* w, int index, void* user)
{
    (void)index;
    struct packages* p = user;
    if (w == p->tabs)
    {
        packages_filter(p);
    }
    else if (w == p->search)
    {
        gui_focus(&p->ui, p->list);
    }
    else if (w == p->list)
    {
        gui_focus(&p->ui, p->details);
    }
    else if (w == p->refresh)
    {
        p->result = NULL;
        reload(p);
    }
    else if (w == p->all || w == p->change || w == p->remove || w == p->online || w == p->repair)
    {
        p->origin = w;
        review(p, w);
    }
    else if (p->page == CLOSING)
    {
        p->closing = w == p->accept;
        packages_page(p, CHANGING);
    }
    else if (w == p->cancel)
    {
        if (p->page == CHANGING)
        {
            p->stop = 1;
            packages_page(p, CHANGING);
        }
        else
        {
            p->error = p->catalog_error;
            packages_page(p, BROWSE);
            if (p->origin && p->origin->visible && !p->origin->disabled)
            {
                gui_focus(&p->ui, p->origin);
            }
        }
    }
    else if (p->page == REVIEW)
    {
        packages_page(p, PASSWORD);
    }
    else if (p->page == PASSWORD)
    {
        if (!p->password.length || p->password.overflow)
        {
            p->error = gui_text("Use 1–128 characters.", "请使用 1–128 个字符。");
            return;
        }
        p->error = NULL;
        p->submit = 1;
    }
}

void packages_close(struct packages* p)
{
    if (p->page == CHANGING || p->page == CLOSING)
    {
        packages_page(p, CLOSING);
    }
    else
    {
        gui_secret_clear(&p->password);
        p->quit = 1;
    }
}

void packages_key(void* user, const gui_key* key)
{
    struct packages* p = user;
    if (!key->pressed)
    {
        return;
    }
    if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR
        && (key->utf8[0] == 'q' || key->utf8[0] == 'Q'))
    {
        packages_close(p);
        return;
    }
    if (key->sym == GUI_KEY_ESCAPE && key->pressed == 1 && p->cancel->visible)
    {
        action(p->cancel, 0, p);
        return;
    }
    if (p->page == BROWSE)
    {
        if (key->pressed == 1 && key->sym == GUI_KEY_ESCAPE && p->search->length)
        {
            gui_set_text(p->search, "");
            packages_filter(p);
            gui_focus(&p->ui, p->search);
            return;
        }
        if (key->pressed == 1 && key->sym == GUI_KEY_F5)
        {
            action(p->refresh, 0, p);
            return;
        }
        if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR && strchr("fF", key->utf8[0]))
        {
            gui_focus(&p->ui, p->search);
            return;
        }
        if (gui_focused(&p->ui) == p->search && (key->sym == GUI_KEY_DOWN || key->sym == GUI_KEY_ENTER)
            && key->pressed == 1)
        {
            p->list->selected = p->list->top = 0;
            selection(p);
            if (p->list->item_count)
            {
                gui_focus(&p->ui, p->list);
            }
            return;
        }
    }
    int before = p->list->selected;
    gui_widget* field = gui_focused(&p->ui);
    gui_ui_key(&p->ui, key);
    if (p->page == BROWSE && field == p->search)
    {
        packages_filter(p);
    }
    else if (p->page == BROWSE && before != p->list->selected)
    {
        selection(p);
    }
}

void packages_button(void* user, int x, int y, unsigned button, int pressed)
{
    struct packages* p = user;
    int before = p->list->selected;
    gui_ui_pointer_button(&p->ui, x, y, button, pressed);
    if (p->page == BROWSE && before != p->list->selected)
    {
        selection(p);
    }
}

void packages_wheel(void* user, int x, int y, int steps)
{
    struct packages* p = user;
    gui_ui_wheel(&p->ui, x, y, steps);
}

void packages_text(void* user, const gui_text_edit* edit)
{
    struct packages* p = user;
    if (p->page == BROWSE && gui_ui_text_edit(&p->ui, edit))
    {
        packages_filter(p);
    }
}

struct body
{
    gui_canvas* canvas;
    gui_fontset* font;
    int x, y, width;
};

static void paragraph(struct body* b, const char* text, uint32_t color)
{
    while (*text)
    {
        size_t length = strcspn(text, "\n");
        if (gui_text_width(b->font, text, length) > b->width)
        {
            length = gui_text_offset_at(b->font, text, length, b->width - 8);
            size_t word = length;
            while (word && text[word] != ' ')
            {
                --word;
            }
            if (word)
            {
                length = word;
            }
        }
        gui_draw_text(b->canvas, b->font, b->x, b->y, text, length, color);
        b->y += 21;
        text += length;
        if (*text == ' ' || *text == '\n')
        {
            ++text;
        }
        else if (!length)
        {
            break;
        }
    }
}

static void details(gui_widget* widget, gui_canvas* canvas, int x, int y, void* user)
{
    struct packages* p = user;
    struct body b = {canvas, p->ui.fonts, x + 12, y + 23, widget->width - 36};
    char text[256];
    int index = selected(p);
    if (p->page == REVIEW && p->repairing)
    {
        paragraph(
            &b,
            gui_text(
                "Finish or undo the interrupted change. No new packages will be requested.",
                "完成或撤销中断的更改。不会请求新软件包。"
            ),
            OK_THEME_TEXT
        );
    }
    else if (p->page == REVIEW && p->update_index)
    {
        paragraph(
            &b,
            gui_text("Package list and signature (INDEX and INDEX.sig)", "软件包列表及签名（INDEX 和 INDEX.sig）"),
            OK_THEME_TEXT
        );
    }
    else if (p->page == REVIEW)
    {
        for (int i = 0; i < p->count; ++i)
        {
            if (!packages_chosen(p, i))
            {
                continue;
            }
            struct package* row = &p->items[i];
            snprintf(text, sizeof(text), "%s   %s", row->name, row->version);
            paragraph(&b, text, OK_THEME_TEXT);
            if (row->download)
            {
                snprintf(text, sizeof(text), gui_text("Download %u B", "下载 %u 字节"), row->download);
                paragraph(&b, text, OK_THEME_MUTED);
            }
            else if (row->kind != INSTALLED)
            {
                paragraph(&b, gui_text("Already on this computer", "已在本机"), OK_THEME_MUTED);
            }
        }
    }
    else if (index < 0)
    {
        paragraph(
            &b,
            p->search->length  ? gui_text("No matches. Press Esc to clear search.", "没有匹配项。按 Esc 清空搜索。")
            : p->needs_repair  ? gui_text("Interrupted change. Choose Repair.", "更改已中断。请选择修复。")
            : p->catalog_error ? gui_text("List unavailable. Try Reload.", "列表不可用。请刷新。")
            : p->tabs->selected == 2 ? gui_text("No updates. Reload to check again.", "没有更新。请刷新后再检查。")
            : p->tabs->selected == 1
                ? gui_text("Nothing installed. Browse available packages.", "尚未安装软件包。请浏览可用软件包。")
                : gui_text("No available packages. Try Reload.", "没有可用软件包。请刷新。"),
            OK_THEME_MUTED
        );
    }
    else
    {
        struct package* row = &p->items[index];
        b.font = p->chrome->title;
        snprintf(text, sizeof(text), "%s   %s", row->name, row->version);
        paragraph(&b, text, OK_THEME_INK);
        b.font = p->ui.fonts;
        const char* state = row->kind == INSTALLED ? gui_text("Installed", "已安装")
                            : row->kind == SYSTEM  ? gui_text("System package", "系统软件包")
                            : row->kind == UPDATE  ? gui_text("Update available", "可更新")
                            : row->kind == CURRENT ? gui_text("Up to date", "已是最新版本")
                            : row->kind == NEWER   ? gui_text("A newer version is installed", "已安装更新版本")
                                                   : gui_text("Available", "可安装");
        paragraph(&b, state, OK_THEME_CINNABAR);
        if (row->kind == UPDATE || row->kind == NEWER)
        {
            for (int i = 0; i < p->count; ++i)
            {
                if (p->items[i].kind == INSTALLED && !strcmp(p->items[i].name, row->name))
                {
                    snprintf(
                        text,
                        sizeof(text),
                        gui_text("Installed version  %s", "已安装版本  %s"),
                        p->items[i].version
                    );
                    paragraph(&b, text, OK_THEME_MUTED);
                    break;
                }
            }
        }
        b.y += 5;
        paragraph(
            &b,
            row->summary[0] ? row->summary
            : row->download ? gui_text("Details available after download.", "下载后可查看详情。")
                            : gui_text("No description provided.", "未提供描述。"),
            OK_THEME_TEXT
        );
        b.y += 6;
        snprintf(
            text,
            sizeof(text),
            "%s  %u B",
            row->kind <= SYSTEM ? gui_text("Installed files", "已安装文件") : gui_text("Archive", "软件包大小"),
            row->size
        );
        paragraph(&b, text, OK_THEME_MUTED);
        snprintf(
            text,
            sizeof(text),
            "%s  %s",
            gui_text("Licence", "许可证"),
            row->license[0] ? row->license : gui_text("Not specified", "未注明")
        );
        paragraph(&b, text, OK_THEME_MUTED);
        if (!row->download)
        {
            snprintf(text, sizeof(text), gui_text("Adds %u entries", "包含 %u 项"), row->entries);
            paragraph(&b, text, OK_THEME_MUTED);
        }
        if (row->additions)
        {
            b.y += 5;
            paragraph(&b, gui_text("Commands and licence files", "命令和许可文件"), OK_THEME_INK);
            paragraph(&b, row->additions, OK_THEME_TEXT);
        }
    }
    widget->content_height = b.y - y;
}

int packages_init(struct packages* p, gui_chrome* chrome)
{
    *p = (struct packages){.chrome = chrome};
    gui_ui* ui = &p->ui;
    gui_ui_init(ui, chrome->content);
    ui->bold = chrome->title;
    int top = GUI_CONTENT_Y + 14;
    p->search = gui_entry(ui, 83, top, 248, 34, "", action, p);
    p->tabs = gui_segmented(ui, 14, top + 46, 300, 34, action, p);
    p->list = gui_list(ui, 14, top + 91, 254, 272, action, p);
    p->details = gui_scroll(ui, 280, top + 91, 326, 272, details, p);
    p->change = gui_button(ui, 488, top + 46, 118, 34, "", action, p);
    p->remove = gui_button(ui, 488, top + 46, 118, 34, gui_text("Remove", "移除"), action, p);
    p->refresh = gui_button(ui, 342, top, 112, 34, gui_text("Reload", "刷新"), action, p);
    p->online = gui_button(ui, 328, top + 46, 148, 34, gui_text("Check online", "在线检查"), action, p);
    p->repair = gui_button(ui, 328, top + 46, 148, 34, gui_text("Repair", "修复"), action, p);
    p->all = gui_button(ui, 466, top, 140, 34, gui_text("Update all", "全部更新"), action, p);
    p->secret = gui_secret_field(ui, 54, top + 130, 512, 36, &p->password, action, p);
    p->cancel = gui_button(ui, 224, top + 308, 160, 36, "", action, p);
    p->accept = gui_button(ui, 396, top + 308, 170, 36, "", action, p);
    if (!p->search || !p->tabs || !p->list || !p->details || !p->change || !p->remove || !p->refresh || !p->online
        || !p->repair || !p->all || !p->secret || !p->cancel || !p->accept
        || gui_list_add(p->tabs, gui_text("Available", "可用"))
        || gui_list_add(p->tabs, gui_text("Installed", "已安装")) || gui_list_add(p->tabs, gui_text("Updates", "更新")))
    {
        return -1;
    }
    p->change->primary = p->accept->primary = 1;
    reload(p);
    return 0;
}

void packages_draw(void* user, gui_canvas* c)
{
    struct packages* p = user;
    gui_fill(c, 0, 0, c->width, c->height, OK_THEME_PAPER);
    int y = GUI_CONTENT_Y;
    const char* status = p->error ? p->error : p->result;
    char text[256];
    if (p->page == BROWSE)
    {
        const char* search = gui_text("Search", "搜索");
        gui_draw_text(c, p->ui.fonts, 16, y + 36, search, strlen(search), OK_THEME_TEXT);
        p->details->x = 280;
        p->details->y = y + 105;
        p->details->width = 326;
        p->details->height = 272;
        if (!p->online->visible && !p->repair->visible)
        {
            snprintf(text, sizeof(text), gui_text("%d updates", "%d 个更新"), p->updates);
            gui_draw_text(c, p->ui.fonts, 330, y + 82, text, strlen(text), OK_THEME_MUTED);
        }
        if (!status)
        {
            status = gui_text(
                "Ctrl+F to search   •   F5 to reload   •   Tab to move",
                "Ctrl+F 搜索   •   F5 刷新   •   Tab 切换"
            );
        }
    }
    else
    {
        gui_icon_draw(c, gui_icon_find("pkg"), 52, y + 39, 36, OK_THEME_INK, OK_THEME_CINNABAR);
        const char* title = gui_text("Reading packages…", "正在读取软件包…");
        struct body b = {c, p->ui.fonts, 54, y + 111, 510};
        if (p->page == REVIEW)
        {
            if (p->repairing)
            {
                title = gui_text("Repair package state?", "修复软件包状态？");
            }
            else
            {
                title = p->update_index ? gui_text("Check for updates online?", "在线检查更新？")
                        : p->batch      ? gui_text("Update all listed packages?", "更新列出的所有软件包？")
                        : p->items[p->selected].kind == INSTALLED
                            ? gui_text("Remove this package and its commands?", "移除此软件包及其命令？")
                        : p->items[p->selected].kind == UPDATE ? gui_text("Update this package?", "更新此软件包？")
                                                               : gui_text("Install this package?", "安装此软件包？");
                snprintf(
                    text,
                    sizeof(text),
                    gui_text(
                        "Download up to %llu B   •   About %llu B of extra space",
                        "最多下载 %llu 字节   •   约需额外 %llu 字节空间"
                    ),
                    p->download,
                    p->space
                );
                paragraph(&b, text, OK_THEME_TEXT);
                paragraph(
                    &b,
                    gui_text(
                        "Space includes the download, before filesystem overhead.",
                        "空间包含下载文件，不含文件系统开销。"
                    ),
                    OK_THEME_MUTED
                );
            }
            p->details->x = 54;
            p->details->y = b.y + 3;
            p->details->width = 512;
            p->details->height = y + 300 - p->details->y;
        }
        else if (p->page == PASSWORD)
        {
            title = gui_text("Administrator’s password", "管理员口令");
            paragraph(&b, gui_text("Authorise this change only.", "仅授权此次更改。"), OK_THEME_TEXT);
        }
        else if (p->page == AUTHORIZING)
        {
            title = gui_text("Checking password…", "正在检查口令…");
        }
        else if (p->page == CLOSING)
        {
            title = gui_text("Close when the change finishes?", "更改完成后关闭？");
            paragraph(
                &b,
                gui_text(
                    "Keep this window open until the package manager stops safely.",
                    "窗口将保留到软件包管理器安全停止。"
                ),
                OK_THEME_TEXT
            );
        }
        else if (p->page == CHANGING)
        {
            title = p->stop ? gui_text("Stopping at the next safe point…", "将在下一个安全点停止…") : p->phase;
            snprintf(
                text,
                sizeof(text),
                gui_text("%d of %d complete   %s", "已完成 %d / %d   %s"),
                p->done,
                p->total,
                p->active
            );
            paragraph(&b, text, OK_THEME_TEXT);
            gui_fill(c, 54, y + 146, 512, 6, OK_THEME_AGED);
            gui_fill(c, 54, y + 146, 512 * p->done / p->total, 6, OK_THEME_CINNABAR);
            status = p->closing ? gui_text("Closing when finished", "完成后关闭")
                                : gui_text(
                                      "Stopping waits for a download or a change already in progress.",
                                      "停止前会等待当前下载或更改完成。"
                                  );
        }
        gui_draw_text(c, p->chrome->title, 104, y + 63, title, strlen(title), OK_THEME_INK);
    }
    gui_ui_draw(&p->ui, c);
    gui_chrome_status(p->chrome, c, c->width, c->height, status ? status : "");
    gui_chrome_draw(p->chrome, c, c->width, c->height, NULL);
}
