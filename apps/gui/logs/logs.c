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
        return used > 0 ? (size_t)used : 0;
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

static void keep_bottom(logs_app* app)
{
    gui_widget* text = app->text;
    text->content_height = app->line_count * line_height(app) + 2 * PAD;
    gui_scroll_to(text, text->content_height);
}

static void load(logs_app* app, const char* data, size_t length, int decode)
{
    clear_lines(app);
    size_t start = 0;
    /* A tail read may begin inside a line: drop that partial first line. */
    if (length >= LOGS_TAIL_BYTES)
    {
        const char* newline = memchr(data, '\n', length);
        start = newline ? (size_t)(newline - data) + 1 : length;
    }
    char decoded[1024];
    for (size_t at = start; at < length;)
    {
        const char* end = memchr(data + at, '\n', length - at);
        size_t line_length = end ? (size_t)(end - (data + at)) : length - at;
        size_t used = decode ? logs_decode_line(data + at, line_length, decoded, sizeof(decoded))
                             : logs_plain_line(data + at, line_length, decoded, sizeof(decoded));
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
        r->errors[r->index] = app->io.size(app->io.context, path, &r->size);
        if (r->errors[r->index])
        {
            continue;
        }
        if (r->size == r->previous_size && !strcmp(r->previous, path))
        {
            return;
        }
        r->read = 1;
        r->error = app->io.read(app->io.context, path, &r->data, &r->length);
        return;
    }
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
            gui_text("Cannot read log (errno %d)", "无法读取日志（错误 %d）"),
            start_error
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
                gui_text("%s: read failed (errno %d)", "%s：读取失败（错误 %d）"),
                source->paths[index],
                error
            );
            set_label(app->status, status);
            unavailable(app, "read", error);
            return;
        }
        app->error = 0;
        snprintf(app->path, sizeof(app->path), "%s", source->paths[index]);
        app->size = size;
        app->known_size = 1;
        load(app, r->data, r->length, source->decode);
        free(r->data);
        keep_bottom(app);
        snprintf(
            status,
            sizeof(status),
            gui_text("%s  %llu bytes  %d lines%s", "%s  %llu 字节  %d 行%s"),
            app->path,
            size,
            app->line_count,
            app->follow ? gui_text("  following", "  跟随中") : ""
        );
        set_label(app->status, status);
        set_label(app->title, source->label);
        return;
    }
    clear_lines(app);
    keep_bottom(app);
    app->known_size = 0;
    app->path[0] = 0;
    if (app->current == 0)
    {
        snprintf(
            status,
            sizeof(status),
            "%s",
            gui_text(
                "Kernel log unavailable: no /dev/kmsg or /proc/kmsg, and /tmp/kernel.log is not readable here",
                "没有内核日志：没有 /dev/kmsg 和 /proc/kmsg，/tmp/kernel.log 也读不了"
            )
        );
    }
    else
    {
        snprintf(
            status,
            sizeof(status),
            r->errors[0] == EACCES ? gui_text("Only the administrator may read %s", "只有管理员能读取 %s")
                                   : gui_text("%s: not present", "%s：不存在"),
            source->paths[0]
        );
    }
    set_label(app->status, status);
    set_label(app->title, source->label);
    unavailable(app, "size", r->errors[index - 1]);
}

static void refresh(logs_app* app, int force)
{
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
    }
    app->pending = 1;
    gui_io_submit(app->io.queue, (gui_io_work){read_source, refreshed, app});
}

void logs_select(logs_app* app, int source)
{
    if (source < 0 || source >= app->source_count)
    {
        return;
    }
    if (app->current != source || !app->known_size)
    {
        clear_lines(app);
        keep_bottom(app);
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
    int first = (scroll->offset - PAD) / height - 1;
    for (int line = first < 0 ? 0 : first; line < app->line_count; ++line)
    {
        int y = origin_y + PAD + line * height;
        if (y >= canvas->clip_y1)
        {
            break;
        }
        gui_draw_text(
            canvas,
            app->fonts,
            origin_x + PAD,
            y + ascent + 1,
            app->lines[line],
            strlen(app->lines[line]),
            GUI_TEXT
        );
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
    if (app->source_count == LOGS_MAX_SOURCES)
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
    app->title = gui_label(ui, left + 204, top, right - left - 204, 26, "");
    app->sources = gui_list(ui, left, TOP, 160, bottom - TOP, source_action, app);
    app->text = gui_scroll(ui, left + 168, TOP, right - left - 168, bottom - TOP, draw_text, app);
    app->status =
        gui_label(ui, left, height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!app->status)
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
    clear_lines(app);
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
    if (!key->pressed)
    {
        return;
    }
    if ((key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR)
    {
        switch (key->utf8[0])
        {
            case 'q':
            case 'Q':
                app->quit = 1;
                return;
            case 'f':
            case 'F':
                follow_action(NULL, 0, app);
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
    follow_selection(app);
}

void logs_pointer_button(logs_app* app, int x, int y, unsigned button, int pressed)
{
    if (button == 0x110u && pressed && gui_chrome_hit(app->width, x, y) == GUI_CHROME_CLOSE)
    {
        app->quit = 1;
        return;
    }
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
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
