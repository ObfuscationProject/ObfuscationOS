/* The log viewer's core (logs.h). */
#include "logs.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Status texts and paths are cut to their buffers on purpose. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#define TOP (GUI_CONTENT_Y + 8 + 26 + 8) /* below the toolbar row */
#define PAD 6

static int line_height(const logs_app* app)
{
    return gui_fontset_line_height(app->fonts) + 2;
}

/* A look that finds nothing new changes nothing, and asks for no frame. */
static void set_label(gui_widget* label, const char* text)
{
    if (strcmp(label->text, text))
    {
        gui_set_text(label, text);
    }
}

static int hex_value(const char* text, size_t digits, unsigned long long* value)
{
    *value = 0;
    for (size_t index = 0; index < digits; ++index)
    {
        char c = text[index];
        int nibble = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (nibble < 0)
        {
            return -1;
        }
        *value = (*value << 4) | (unsigned)nibble;
    }
    return 0;
}

size_t logs_decode_line(const char* line, size_t length, char* out, size_t capacity)
{
    if (!capacity)
    {
        return 0;
    }
    unsigned long long sequence, ms, pid;
    /* OKLR1 SEQ16 MS16 PID8 UID8 GID8 LEN PAYLOAD #SUM8: the sequence at 6,
     * milliseconds at 23, PID at 40, three decimal length digits at 67 and
     * the hexadecimal payload at 71 (apps/logging/protocol.c, lg_record). */
    if (length >= 71 && !memcmp(line, "OKLR1 ", 6) && !hex_value(line + 6, 16, &sequence)
        && !hex_value(line + 23, 16, &ms) && !hex_value(line + 40, 8, &pid) && line[67] >= '0' && line[67] <= '9'
        && line[68] >= '0' && line[68] <= '9' && line[69] >= '0' && line[69] <= '9')
    {
        size_t payload = (size_t)((line[67] - '0') * 100 + (line[68] - '0') * 10 + (line[69] - '0'));
        if (71 + 2 * payload <= length)
        {
            int used = snprintf(out, capacity, "#%llu  %llu.%03llus  pid %llu: ", sequence, ms / 1000, ms % 1000, pid);
            size_t at = used > 0 && (size_t)used < capacity ? (size_t)used : 0;
            for (size_t index = 0; index < payload && at + 1 < capacity; ++index)
            {
                unsigned long long byte;
                if (hex_value(line + 71 + 2 * index, 2, &byte))
                {
                    break;
                }
                out[at++] = byte >= 0x20 && byte != 0x7f ? (char)byte : '.';
            }
            out[at] = 0;
            return at;
        }
    }
    if (length >= 22 && !memcmp(line, "OKLB1 ", 6) && !hex_value(line + 6, 16, &sequence))
    {
        int used = snprintf(
            out,
            capacity,
            gui_text("-- log continues after record #%llu --", "—— 日志从第 %llu 条之后继续 ——"),
            sequence
        );
        return used > 0 ? strlen(out) : 0;
    }
    size_t at = 0;
    for (size_t index = 0; index < length && at + 1 < capacity; ++index)
    {
        out[at++] = line[index] == '\t' ? ' ' : (unsigned char)line[index] < 0x20 ? '.' : line[index];
    }
    out[at] = 0;
    return at;
}

static size_t logs_plain_line(const char* line, size_t length, char* out, size_t capacity)
{
    size_t at = 0;
    for (size_t index = 0; index < length && at + 1 < capacity; ++index)
    {
        out[at++] = line[index] == '\t' ? ' ' : (unsigned char)line[index] < 0x20 ? '.' : line[index];
    }
    out[at] = 0;
    return at;
}

static void clear_lines(logs_app* app)
{
    for (int index = 0; index < app->line_count; ++index)
    {
        free(app->lines[index]);
        app->ui.dirty = 1;
    }
    app->line_count = 0;
}

/* Each decoded line fits one slot in the match index. */
#define LINE_BYTES 1024

static void show_match(logs_app* app)
{
    gui_find* bar = &app->find;
    gui_find_count(bar);
    if (bar->count)
    {
        int line = (int)(bar->offsets[bar->current] / LINE_BYTES);
        gui_scroll_to(app->text, PAD + line * line_height(app) - app->text->height / 2);
        app->ui.dirty = 1;
    }
}

static void empty_message(logs_app* app)
{
    app->text->empty_text =
        app->shown        ? NULL
        : app->line_count ? gui_text("No matching lines. Esc clears the filter.", "没有匹配行。按 Esc 清除筛选。")
        : app->error      ? gui_text("Log unavailable. Try another source.", "无法读取日志，请选择其他来源。")
                          : gui_text("Log is empty. Ctrl+R to reload.", "日志为空。按 Ctrl+R 刷新。");
}

static void rebuild(logs_app* app, int follow)
{
    gui_find* bar = &app->find;
    gui_find_clear(bar);
    app->shown = 0;
    for (int i = 0; i < app->line_count; ++i)
    {
        const char* text = app->lines[i];
        size_t length = strlen(text);
        if (bar->mode)
        {
            if (app->filter.length && gui_pattern_next(&app->filter, text, length, 0) == length)
            {
                continue;
            }
            gui_find_scan(bar, text, length, (uint32_t)app->shown * LINE_BYTES);
        }
        app->visible[app->shown++] = i;
    }
    gui_widget* text = app->text;
    empty_message(app);
    text->content_height = app->shown * line_height(app) + 2 * PAD;
    gui_scroll_to(text, follow || !bar->count ? text->content_height : 0);
    if (bar->mode)
    {
        if (follow && bar->count)
        {
            bar->current = bar->count - 1;
        }
        if (follow)
        {
            gui_find_count(bar);
        }
        else
        {
            show_match(app);
        }
    }
}

static void find_action(void* user, enum gui_find_action action)
{
    logs_app* app = user;
    gui_find* bar = &app->find;
    if (action == GUI_FIND_CLOSE)
    {
        gui_find_show(bar, GUI_FIND_CLOSED);
        gui_focus(&app->ui, app->sources);
        app->text->height += app->text->y - TOP;
        app->text->y = app->sources->y = TOP;
        app->sources->height = app->text->height - 34;
        rebuild(app, 1);
    }
    else if (action == GUI_FIND_UPDATE)
    {
        gui_pattern_set(&app->filter, bar->extra, bar->pattern.exact);
        rebuild(app, 0);
    }
    else
    {
        gui_find_step(bar, action == GUI_FIND_PREVIOUS ? -1 : 1);
        show_match(app);
    }
}

static void sync_find(logs_app* app)
{
    gui_find_sync(&app->find);
    if (app->find.mode && strcmp(app->filter.text, app->find.extra->text))
    {
        find_action(app, GUI_FIND_UPDATE);
    }
}

static void open_find(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    logs_app* app = user;
    if (!app->find.mode)
    {
        int height = app->find.height + 34;
        app->text->y = app->sources->y = TOP + height;
        app->text->height -= height;
        app->sources->height = app->text->height - 34;
    }
    gui_find_show(&app->find, GUI_FILTER);
}

static void load(logs_app* app, const char* data, size_t length, int decode)
{
    clear_lines(app);
    size_t start = 0;
    /* The extra byte is the previous newline or part of a line that started earlier. */
    if (length > LOGS_TAIL_BYTES)
    {
        start = length - LOGS_TAIL_BYTES - 1;
        const char* newline = memchr(data + start, '\n', LOGS_TAIL_BYTES + 1);
        if (!newline || newline == data + length - 1)
        {
            /* A single long line still has a tail. Never interpret a fragment as a record. */
            start = length - (newline != NULL) - (LINE_BYTES - 1);
            decode = 0;
        }
        else
        {
            start = (size_t)(newline - data) + 1;
        }
    }
    char decoded[LINE_BYTES];
    for (size_t at = start; at < length;)
    {
        const char* end = memchr(data + at, '\n', length - at);
        size_t line_length = end ? (size_t)(end - (data + at)) : length - at;
        size_t used = decode ? logs_decode_line(data + at, line_length, decoded, sizeof(decoded))
                             : logs_plain_line(data + at, line_length, decoded, sizeof(decoded));
        /* Keep binary bytes and split UTF-8 sequences out of labels and search. */
        for (size_t pos = 0; pos < used;)
        {
            uint32_t cp;
            size_t n = gui_utf8_next(decoded + pos, used - pos, &cp);
            if ((cp >= 127 && cp < 160)
                || (cp == GUI_REPLACEMENT && (n != 3 || memcmp(decoded + pos, "\xef\xbf\xbd", 3))))
            {
                memset(decoded + pos, '.', n);
            }
            pos += n;
        }
        if (app->line_count == LOGS_MAX_LINES)
        {
            free(app->lines[0]);
            memmove(app->lines, app->lines + 1, sizeof(app->lines[0]) * (LOGS_MAX_LINES - 1));
            --app->line_count;
        }
        char* copy = malloc(used + 1);
        if (!copy)
        {
            break;
        }
        memcpy(copy, decoded, used + 1);
        app->lines[app->line_count++] = copy;
        app->ui.dirty = 1;
        at += line_length + (end ? 1 : 0);
    }
}

/* A log may be missing for as long as the window is open: the reason is
 * reported when it is new, and logs_tick looks again after 1, 2, 4 ... ticks.
 * A log being rotated is back at once that way. */
static void unavailable(logs_app* app, const char* step, int error)
{
    if (error != app->error && app->io.failed)
    {
        app->io.failed(app->io.context, step, error);
    }
    app->pause = !app->error ? 1 : app->pause < LOGS_RETRY_TICKS ? 2 * app->pause : LOGS_RETRY_TICKS;
    app->error = error;
    empty_message(app);
    app->waited = 0;
}

static void refresh(logs_app* app, int force);

static void read_source(void* context)
{
    logs_app* app = context;
    logs_request* r = &app->request;
    for (; r->index < r->source.path_count; ++r->index)
    {
        const char* path = r->source.paths[r->index];
        r->errors[r->index] = app->io.size(app->io.context, path, &r->size, &r->identity);
        if (r->errors[r->index])
        {
            continue;
        }
        const logs_identity *old = &r->previous_identity, *now = &r->identity;
        if (r->size == r->previous_size && !strcmp(r->previous, path) && old->device == now->device
            && old->inode == now->inode && old->generation == now->generation && old->seconds == now->seconds
            && old->nanoseconds == now->nanoseconds)
        {
            return;
        }
        r->read = 1;
        r->error = app->io.read(app->io.context, path, &r->data, &r->length);
        return;
    }
}

/* The same log, longer: whoever stepped back to a match stays on it. Its line
 * may have moved up, because old lines drop off the front. */
static void reload(logs_app* app)
{
    gui_find* bar = &app->find;
    logs_request* r = &app->request;
    int keep = bar->mode && bar->count && !strcmp(app->path, r->source.paths[r->index])
               && (!app->follow || bar->current + 1 < bar->count);
    size_t place = keep ? bar->offsets[bar->current] : 0, column = place % LINE_BYTES;
    int row = (int)(place / LINE_BYTES), scroll = app->text->offset - row * line_height(app);
    char line[LINE_BYTES];
    if (keep)
    {
        snprintf(line, sizeof(line), "%s", app->lines[app->visible[row]]);
    }
    load(app, r->data, r->length, r->source.decode);
    rebuild(app, 1);
    if (!keep || !bar->count)
    {
        return;
    }
    size_t at = bar->count;
    while (at)
    {
        size_t found = bar->offsets[--at];
        int now = (int)(found / LINE_BYTES);
        if (now <= row && found % LINE_BYTES == column && !strcmp(app->lines[app->visible[now]], line))
        {
            row = now;
            break;
        }
    }
    /* Without a hit `at` is the oldest match left. */
    bar->current = at;
    gui_scroll_to(app->text, scroll + row * line_height(app));
    gui_find_count(bar);
}

static void refreshed(void* context, int start_error)
{
    logs_app* app = context;
    logs_request* r = &app->request;
    app->pending = 0;
    if (app->refresh_again)
    {
        /* A new selection supersedes a slow read. */
        app->refresh_again = 0;
        free(r->data);
        refresh(app, 1);
        return;
    }
    const logs_source* source = &r->source;
    int index = r->index;
    char status[256];
    if (start_error)
    {
        snprintf(
            status,
            sizeof(status),
            "%s",
            gui_text("Cannot read log. Ctrl+R to retry.", "无法读取日志。按 Ctrl+R 重试。")
        );
        set_label(app->status, status);
        unavailable(app, "read", start_error);
        return;
    }
    if (index < source->path_count)
    {
        if (!r->read)
        {
            return;
        }
        int error = r->error;
        unsigned long long size = r->size;
        if (error)
        {
            snprintf(
                status,
                sizeof(status),
                gui_text("%s: read failed. Ctrl+R to retry.", "%s：读取失败。按 Ctrl+R 重试。"),
                source->label
            );
            set_label(app->status, status);
            unavailable(app, "read", error);
            return;
        }
        app->error = 0;
        reload(app);
        free(r->data);
        snprintf(app->path, sizeof(app->path), "%s", source->paths[index]);
        app->size = size;
        app->identity = r->identity;
        app->known_size = 1;
        snprintf(
            status,
            sizeof(status),
            gui_text("%s  %llu bytes  %d lines%s", "%s  %llu 字节  %d 行%s"),
            source->label,
            size,
            app->line_count,
            app->follow ? gui_text("  following", "  跟随中") : ""
        );
        set_label(app->status, status);
        set_label(app->title, source->label);
        return;
    }
    clear_lines(app);
    rebuild(app, 1);
    app->known_size = 0;
    app->path[0] = 0;
    if (app->current == 0)
    {
        snprintf(
            status,
            sizeof(status),
            "%s",
            gui_text(
                "Kernel log unavailable. Choose another source or press Ctrl+R.",
                "内核日志不可用。请选择其他来源或按 Ctrl+R 重试。"
            )
        );
    }
    else
    {
        snprintf(
            status,
            sizeof(status),
            r->errors[0] == EACCES && app->unlock->visible
                ? gui_text("%s needs an administrator password (Ctrl+U).", "%s 需要管理员口令（Ctrl+U）。")
                : gui_text("%s: not present. Choose another source.", "%s：不存在。请选择其他来源。"),
            source->label
        );
    }
    set_label(app->status, status);
    set_label(app->title, source->label);
    unavailable(app, "size", r->errors[index - 1]);
}

static void refresh(logs_app* app, int force)
{
    if (app->checking || app->password->visible)
    {
        return;
    }
    if (app->pending)
    {
        app->refresh_again |= force;
        return;
    }
    logs_request* r = &app->request;
    *r = (logs_request){.source = app->source_list[app->current]};
    if (!force && !app->error && app->known_size && strcmp(app->path, "/dev/kmsg") && strcmp(app->path, "/proc/kmsg"))
    {
        strcpy(r->previous, app->path);
        r->previous_size = app->size;
        r->previous_identity = app->identity;
    }
    app->pending = 1;
    gui_io_submit(app->io.queue, (gui_io_work){read_source, refreshed, app});
}

void logs_select(logs_app* app, int source)
{
    if (app->checking || source < 0 || source >= app->source_count)
    {
        return;
    }
    logs_cancel(app);
    app->unlock->visible = source == 1 || source == 2;
    if (app->current != source || !app->known_size)
    {
        clear_lines(app);
        rebuild(app, 1);
        set_label(app->title, app->source_list[source].label);
        set_label(app->status, gui_text("Opening...", "正在打开…"));
    }
    app->current = source;
    app->sources->selected = source;
    app->last_selected = source;
    app->known_size = 0;
    app->error = 0;
    refresh(app, 1);
}

void logs_tick(logs_app* app)
{
    if (app->follow && (!app->error || ++app->waited >= app->pause))
    {
        refresh(app, 0);
    }
}

static void draw_text(gui_widget* scroll, gui_canvas* canvas, int origin_x, int origin_y, void* user)
{
    logs_app* app = user;
    int height = line_height(app), ascent = gui_fontset_ascent(app->fonts);
    if (!app->shown && app->known_size && !app->error)
    {
        const char* hint = scroll->empty_text;
        gui_draw_text(
            canvas,
            app->fonts,
            origin_x + PAD,
            origin_y + PAD + ascent,
            hint,
            strlen(hint),
            GUI_TEXT_SECONDARY
        );
    }
    int first = (scroll->offset - PAD) / height - 1;
    for (int line = first < 0 ? 0 : first; line < app->shown; ++line)
    {
        int y = origin_y + PAD + line * height;
        if (y >= canvas->clip_y1)
        {
            break;
        }
        const char* text = app->lines[app->visible[line]];
        gui_find* bar = &app->find;
        size_t from = 0, to = 0;
        if (bar->count && (int)(bar->offsets[bar->current] / LINE_BYTES) == line)
        {
            from = bar->offsets[bar->current] % LINE_BYTES;
            to = from + bar->pattern.length;
        }
        int x = origin_x + PAD;
        if (from)
        {
            int dx = gui_text_caret_x(app->fonts, text, strlen(text), to) - (scroll->width - 2 * PAD - 12);
            if (dx > 0)
            {
                x -= dx;
            }
        }
        gui_draw_selected_text(canvas, app->fonts, x, y + ascent + 1, y, height, text, strlen(text), from, to, 1, 0);
    }
}

static void follow_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    logs_app* app = user;
    app->follow = !app->follow;
    gui_set_text(
        app->follow_button,
        app->follow ? gui_text("Follow: on", "跟随：开") : gui_text("Follow: off", "跟随：关")
    );
    refresh(app, 1);
}

static void reload_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    refresh(user, 1);
}

static void source_action(gui_widget* widget, int index, void* user)
{
    (void)widget;
    logs_select(user, index);
}

void logs_cancel(logs_app* app)
{
    gui_secret_clear(&app->secret);
    if (app->password && app->password->visible)
    {
        app->password->visible = 0;
        app->title->visible = 1;
        gui_focus(&app->ui, app->sources);
        set_label(app->status, gui_text("Cancelled", "已取消"));
    }
}

void logs_snapshot(logs_app* app, const char* data, size_t length, int denied)
{
    app->checking = 0;
    if (!data || length > LOGS_TAIL_BYTES)
    {
        set_label(
            app->status,
            denied ? gui_text("Wrong administrator password.", "管理员口令不对。")
                   : gui_text("Cannot read this log.", "无法读取该日志。")
        );
        return;
    }
    load(app, data, length, 1);
    rebuild(app, 1);
    app->known_size = app->error = 0;
    set_label(app->status, gui_text("Snapshot. Use Ctrl+U to read again.", "日志快照。按 Ctrl+U 重新读取。"));
}

static void unlock(gui_widget* widget, int index, void* user)
{
    (void)index;
    logs_app* app = user;
    if (!app->unlock->visible || app->pending || app->checking || app->find.mode)
    {
        return;
    }
    if (widget == app->password || app->password->visible)
    {
        app->checking = app->authenticate && !app->authenticate(app->io.context, app->current == 2, &app->secret);
        logs_cancel(app);
        set_label(
            app->status,
            app->checking ? gui_text("Checking…", "正在验证…")
                          : gui_text("Cannot request this log.", "无法请求该日志。")
        );
        return;
    }
    app->private = 1;
    app->follow = 0;
    gui_set_text(app->follow_button, gui_text("Follow: off", "跟随：关"));
    app->title->visible = 0;
    app->password->visible = 1;
    gui_focus(&app->ui, app->password);
    set_label(
        app->status,
        gui_text("Administrator password · Enter to read · Esc to cancel", "管理员口令 · 回车读取 · Esc 取消")
    );
}

static void add_source(logs_app* app, const char* label, const char* const* paths, int count, int decode)
{
    if (app->source_count == LOGS_MAX_SOURCES)
    {
        return;
    }
    logs_source* source = &app->source_list[app->source_count++];
    snprintf(source->label, sizeof(source->label), "%s", label);
    for (int index = 0; index < count && index < 3; ++index)
    {
        snprintf(source->paths[index], sizeof(source->paths[index]), "%s", paths[index]);
    }
    source->path_count = count < 3 ? count : 3;
    source->decode = decode;
    gui_list_add(app->sources, label);
}

int logs_add_file(logs_app* app, const char* path)
{
    const char* slash = strrchr(path, '/');
    const char* paths[] = {path};
    if (app->source_count == LOGS_MAX_SOURCES || strlen(path) >= LOGS_PATH_MAX)
    {
        return -1;
    }
    add_source(app, slash ? slash + 1 : path, paths, 1, 0);
    return app->source_count - 1;
}

int logs_init(logs_app* app, gui_fontset* fonts, gui_chrome* chrome, const logs_io* io, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->fonts = fonts;
    app->chrome = chrome;
    app->io = *io;
    app->width = width;
    app->height = height;
    app->follow = 1;
    gui_ui_init(&app->ui, fonts);
    app->ui.bold = chrome ? chrome->title : NULL;
    gui_ui* ui = &app->ui;
    const int left = GUI_CONTENT_X + 8, right = width - GUI_CONTENT_X - 8, top = GUI_CONTENT_Y + 8;
    const int bottom = height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT - 8;
    app->follow_button = gui_button(ui, left, top, 112, 26, gui_text("Follow: on", "跟随：开"), follow_action, app);
    app->reload_button = gui_button(ui, left + 120, top, 72, 26, gui_text("Reload", "刷新"), reload_action, app);
    app->title = gui_label(ui, left + 204, top, right - left - 276, 26, "");
    if (!gui_button(ui, right - 64, top, 64, 26, gui_text("Find", "查找"), open_find, app))
    {
        return -1;
    }
    app->sources = gui_list(ui, left, TOP, 160, bottom - TOP - 34, source_action, app);
    app->unlock = gui_button(ui, left, bottom - 28, 160, 28, gui_text("Read as admin", "管理员读取"), unlock, app);
    app->password = gui_secret_field(ui, left + 204, top, right - left - 276, 26, &app->secret, unlock, app);
    if (!app->password || !app->unlock)
    {
        return -1;
    }
    app->password->visible = app->unlock->visible = 0;
    app->text = gui_scroll(ui, left + 168, TOP, right - left - 168, bottom - TOP, draw_text, app);
    app->status =
        gui_label(ui, left, height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!app->status || gui_find_init(&app->find, ui, left, TOP, right - left, GUI_FILTER, find_action, app))
    {
        return -1;
    }
    app->status->visible = 0; /* drawn in the status bar */
    static const char* const kernel[] = {"/dev/kmsg", "/proc/kmsg", "/tmp/kernel.log"};
    static const char* const system[] = {"/var/log/system.log"};
    static const char* const previous[] = {"/var/log/system.prev"};
    add_source(app, gui_text("Kernel log", "内核日志"), kernel, 3, 0);
    add_source(app, gui_text("System log", "系统日志"), system, 1, 1);
    add_source(app, gui_text("Previous log", "上次的日志"), previous, 1, 1);
    app->last_selected = -1;
    gui_focus(ui, app->sources);
    return 0;
}

void logs_free(logs_app* app)
{
    gui_secret_clear(&app->secret);
    clear_lines(app);
    gui_find_free(&app->find);
    gui_ui_free(&app->ui);
}

static void follow_selection(logs_app* app)
{
    /* Moving the selection in the source list switches the source. */
    if (app->sources->selected != app->last_selected)
    {
        logs_select(app, app->sources->selected);
    }
}

void logs_key(logs_app* app, const gui_key* key)
{
    if (app->checking)
    {
        return;
    }
    if (app->password->visible)
    {
        if (key->pressed && key->sym == GUI_KEY_ESCAPE)
        {
            logs_cancel(app);
        }
        else
        {
            gui_ui_key(&app->ui, key);
            if (gui_focused(&app->ui) != app->password)
            {
                logs_cancel(app);
            }
        }
        return;
    }
    if (!key->pressed || app->ui.reserved || gui_find_key(&app->find, key))
    {
        return;
    }
    if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR)
    {
        switch (key->utf8[0])
        {
            case 'u':
            case 'U':
                unlock(NULL, 0, app);
                return;
            case 'q':
            case 'Q':
                app->quit = 1;
                return;
            case 'f':
            case 'F':
                if (key->mods & GUI_MOD_SHIFT)
                {
                    follow_action(NULL, 0, app);
                }
                else
                {
                    open_find(NULL, 0, app);
                }
                return;
            case 'l':
            case 'L':
                open_find(NULL, 0, app);
                gui_focus(&app->ui, app->find.extra);
                return;
            case 'r':
            case 'R':
                refresh(app, 1);
                return;
            default:
                break;
        }
    }
    gui_ui_key(&app->ui, key);
    sync_find(app);
    follow_selection(app);
}

void logs_text_edit(logs_app* app, const gui_text_edit* edit)
{
    gui_ui_text_edit(&app->ui, edit);
    sync_find(app);
}

void logs_paste(logs_app* app, const char* text, size_t length)
{
    gui_ui_paste(&app->ui, text, length);
    sync_find(app);
}

void logs_pointer_button(logs_app* app, int x, int y, unsigned button, int pressed)
{
    if (button == 0x110u && pressed && gui_chrome_hit(app->width, x, y) == GUI_CHROME_CLOSE)
    {
        app->quit = 1;
        return;
    }
    if (app->checking)
    {
        return;
    }
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    if (app->password->visible && gui_focused(&app->ui) != app->password && gui_focused(&app->ui) != app->unlock)
    {
        logs_cancel(app);
    }
    follow_selection(app);
}

void logs_wheel(logs_app* app, int x, int y, int steps)
{
    gui_ui_wheel(&app->ui, x, y, steps);
}

void logs_draw(logs_app* app, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, app->width, app->height, GUI_CANVAS_BG);
    gui_ui_draw(&app->ui, canvas);
    gui_chrome_status(app->chrome, canvas, app->width, app->height, app->status->text);
    if (app->chrome)
    {
        gui_chrome_draw(
            app->chrome,
            canvas,
            app->width,
            app->height,
            app->current >= 0 && app->current < app->source_count ? app->source_list[app->current].label : NULL
        );
    }
}
