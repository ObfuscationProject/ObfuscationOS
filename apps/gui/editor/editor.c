/* The text editor's core (editor.h). */
#include "editor.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Inside the chrome: the toolbar row, then the text, then the status bar. */
#define TOP (GUI_CONTENT_Y + 8)
#define TOOLBAR (TOP + 26 + 8)
#define STATUSBAR (OK_THEME_STATUS_HEIGHT + GUI_CONTENT_X)
#define TEXT_PAD 6

static int line_height(const editor *ed) { return gui_fontset_line_height(ed->fonts) + 2; }

static void set_message(editor *ed, const char *message)
{
    snprintf(ed->message, sizeof(ed->message), "%s", message);
}

static void update_status(editor *ed)
{
    char text[200];
    snprintf(text, sizeof(text), "%s%s", ed->message, ed->dirty ? "  [modified]" : "");
    gui_set_text(ed->status, text);
}

static size_t line_start(const editor *ed, size_t offset)
{
    while (offset > 0 && ed->data[offset - 1] != '\n')
        --offset;
    return offset;
}

static size_t line_end(const editor *ed, size_t offset)
{
    while (offset < ed->length && ed->data[offset] != '\n')
        ++offset;
    return offset;
}

static int line_index(const editor *ed, size_t offset)
{
    int line = 0;
    for (size_t index = 0; index < offset; ++index)
        line += ed->data[index] == '\n';
    return line;
}

static int line_count(const editor *ed) { return line_index(ed, ed->length) + 1; }

static size_t previous_boundary(const editor *ed, size_t offset)
{
    while (offset > 0) {
        --offset;
        if (((unsigned char)ed->data[offset] & 0xc0u) != 0x80u)
            break;
    }
    return offset;
}

static size_t next_boundary(const editor *ed, size_t offset)
{
    uint32_t codepoint;
    return offset < ed->length ? offset + gui_utf8_next(ed->data + offset, ed->length - offset, &codepoint) : offset;
}

static int column_of(const editor *ed, size_t offset)
{
    int column = 0;
    for (size_t at = line_start(ed, offset); at < offset; at = next_boundary(ed, at))
        ++column;
    return column;
}

static size_t offset_at_column(const editor *ed, size_t start, int column)
{
    size_t end = line_end(ed, start), at = start;
    for (int step = 0; step < column && at < end; ++step)
        at = next_boundary(ed, at);
    return at;
}

static int reserve(editor *ed, size_t extra)
{
    if (ed->length + extra + 1 <= ed->capacity)
        return 0;
    if (ed->length + extra > EDITOR_MAX_DOCUMENT)
        return -1;
    size_t grown = (ed->length + extra + 1) * 2;
    char *next = realloc(ed->data, grown);
    if (!next)
        return -1;
    ed->data = next;
    ed->capacity = grown;
    return 0;
}

static void insert(editor *ed, const char *text, size_t length)
{
    if (reserve(ed, length)) {
        set_message(ed, "Document too large");
        return;
    }
    memmove(ed->data + ed->caret + length, ed->data + ed->caret, ed->length - ed->caret + 1);
    memcpy(ed->data + ed->caret, text, length);
    ed->length += length;
    ed->caret += length;
    ed->dirty = 1;
    ed->quit_armed = 0;
}

static void erase(editor *ed, size_t from, size_t to)
{
    if (from >= to)
        return;
    memmove(ed->data + from, ed->data + to, ed->length - to + 1);
    ed->length -= to - from;
    ed->caret = from;
    ed->dirty = 1;
    ed->quit_armed = 0;
}

static void keep_caret_visible(editor *ed)
{
    gui_widget *text = ed->text;
    text->content_height = line_count(ed) * line_height(ed) + 2 * TEXT_PAD;
    int top = TEXT_PAD + line_index(ed, ed->caret) * line_height(ed);
    int view = text->height - 4;
    if (top < text->offset)
        gui_scroll_to(text, top - TEXT_PAD);
    else if (top + line_height(ed) > text->offset + view)
        gui_scroll_to(text, top + line_height(ed) + TEXT_PAD - view);
    else
        gui_scroll_to(text, text->offset); /* clamp after a shrink */
}

static void draw_text(gui_widget *scroll, gui_canvas *canvas, int origin_x, int origin_y, void *user)
{
    editor *ed = user;
    int height = line_height(ed), ascent = gui_fontset_ascent(ed->fonts);
    int first = (scroll->offset - TEXT_PAD) / height - 1, line = 0;
    int focused = gui_focused(&ed->ui) == scroll;
    for (size_t start = 0;; ++line) {
        size_t end = line_end(ed, start);
        int y = origin_y + TEXT_PAD + line * height;
        if (line >= first && y < canvas->clip_y1) {
            gui_draw_text(canvas, ed->fonts, origin_x + TEXT_PAD, y + ascent + 1, ed->data + start, end - start,
                          GUI_TEXT);
            if (focused && ed->caret >= start && ed->caret <= end) {
                int x = gui_text_caret_x(ed->fonts, ed->data + start, end - start, ed->caret - start);
                gui_fill(canvas, origin_x + TEXT_PAD + x, y, 1, height, GUI_ACCENT);
            }
        }
        if (end >= ed->length || y >= canvas->clip_y1)
            break;
        start = end + 1;
    }
}

static int text_key(gui_widget *scroll, const gui_key *key, void *user)
{
    (void)scroll;
    editor *ed = user;
    size_t start;
    switch (key->sym) {
    case GUI_KEY_CHAR:
        if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
            return 0;
        insert(ed, key->utf8, strlen(key->utf8));
        break;
    case GUI_KEY_TAB:
        return 0; /* focus traversal */
    case GUI_KEY_ENTER: insert(ed, "\n", 1); break;
    case GUI_KEY_BACKSPACE: erase(ed, previous_boundary(ed, ed->caret), ed->caret); break;
    case GUI_KEY_DELETE: erase(ed, ed->caret, next_boundary(ed, ed->caret)); break;
    case GUI_KEY_LEFT: ed->caret = previous_boundary(ed, ed->caret); break;
    case GUI_KEY_RIGHT: ed->caret = next_boundary(ed, ed->caret); break;
    case GUI_KEY_HOME: ed->caret = line_start(ed, ed->caret); break;
    case GUI_KEY_END: ed->caret = line_end(ed, ed->caret); break;
    case GUI_KEY_UP:
        start = line_start(ed, ed->caret);
        if (start > 0)
            ed->caret = offset_at_column(ed, line_start(ed, start - 1), column_of(ed, ed->caret));
        break;
    case GUI_KEY_DOWN: {
        size_t end = line_end(ed, ed->caret);
        if (end < ed->length)
            ed->caret = offset_at_column(ed, end + 1, column_of(ed, ed->caret));
        break;
    }
    default:
        return 0;
    }
    update_status(ed);
    keep_caret_visible(ed);
    return 1;
}

static void text_click(gui_widget *scroll, int x, int y, void *user)
{
    (void)scroll;
    editor *ed = user;
    int line = (y - TEXT_PAD) / line_height(ed);
    size_t start = 0;
    for (int index = 0; index < line && start < ed->length; ++index) {
        size_t end = line_end(ed, start);
        if (end >= ed->length)
            break;
        start = end + 1;
    }
    size_t end = line_end(ed, start);
    ed->caret = start + gui_text_offset_at(ed->fonts, ed->data + start, end - start, x - TEXT_PAD);
}

void editor_open(editor *ed, const char *path)
{
    char *data = NULL;
    size_t length = 0;
    char copy[sizeof(ed->path)];
    snprintf(copy, sizeof(copy), "%s", path); /* path may be ed->path or the entry's text */
    memcpy(ed->path, copy, sizeof(copy));
    path = ed->path;
    gui_set_text(ed->path_entry, ed->path);
    ed->path_entry->caret = ed->path_entry->length;
    int error = ed->io.load(ed->io.context, path, &data, &length);
    char message[sizeof(ed->message)];
    free(ed->data);
    ed->data = NULL;
    ed->length = ed->capacity = 0;
    if (error == 0 && length <= EDITOR_MAX_DOCUMENT) {
        ed->data = data;
        ed->length = length;
        ed->capacity = length;
        reserve(ed, 1);
        snprintf(message, sizeof(message), "Opened %lu bytes", (unsigned long)length);
    } else {
        free(data);
        reserve(ed, 64);
        if (error == ENOENT)
            snprintf(message, sizeof(message), "New file");
        else
            snprintf(message, sizeof(message), "Open failed (errno %d)", error ? error : EFBIG);
    }
    if (ed->data)
        ed->data[ed->length] = 0;
    ed->caret = 0;
    ed->dirty = 0;
    ed->quit_armed = 0;
    set_message(ed, message);
    update_status(ed);
    ed->text->offset = 0;
    keep_caret_visible(ed);
    gui_focus(&ed->ui, ed->text);
}

void editor_save(editor *ed)
{
    char message[sizeof(ed->message)];
    int error = ed->io.save(ed->io.context, ed->path, ed->data, ed->length);
    if (error == 0) {
        ed->dirty = 0;
        snprintf(message, sizeof(message), "Saved (probably). %lu bytes", (unsigned long)ed->length);
    } else {
        snprintf(message, sizeof(message), "Save failed (errno %d)", error);
    }
    set_message(ed, message);
    update_status(ed);
}

static void request_quit(editor *ed)
{
    if (!ed->dirty || ed->quit_armed) {
        ed->quit = 1;
        return;
    }
    ed->quit_armed = 1;
    set_message(ed, "Unsaved changes: Ctrl+Q again to discard");
    update_status(ed);
}

static void menu_action(gui_widget *widget, int index, void *user)
{
    (void)widget;
    editor *ed = user;
    if (index == 0)
        editor_save(ed);
    else if (index == 1)
        editor_open(ed, ed->path);
    else if (index == 2)
        request_quit(ed);
}

static void open_action(gui_widget *widget, int index, void *user)
{
    (void)widget, (void)index;
    editor *ed = user;
    if (ed->path_entry->length)
        editor_open(ed, ed->path_entry->text);
}

int editor_init(editor *ed, gui_fontset *fonts, gui_chrome *chrome, const editor_io *io, int width, int height)
{
    memset(ed, 0, sizeof(*ed));
    ed->fonts = fonts;
    ed->chrome = chrome;
    ed->io = *io;
    ed->width = width;
    ed->height = height;
    gui_ui_init(&ed->ui, fonts);
    ed->ui.bold = chrome ? chrome->title : NULL;
    const int left = GUI_CONTENT_X + 8, right = width - GUI_CONTENT_X - 8;
    ed->menu_button = gui_button(&ed->ui, left, TOP, 64, 26, "File", NULL, ed);
    ed->path_entry = gui_entry(&ed->ui, left + 64 + 8, TOP, right - 64 - 8 - (left + 64 + 8), 26, "", open_action, ed);
    ed->open_button = gui_button(&ed->ui, right - 64, TOP, 64, 26, "Open", open_action, ed);
    ed->text = gui_scroll(&ed->ui, left, TOOLBAR, right - left, height - TOOLBAR - 8 - STATUSBAR, draw_text, ed);
    /* The status text lives in a hidden label and is drawn in the status bar. */
    ed->status = gui_label(&ed->ui, left, height - STATUSBAR, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!ed->menu_button || !ed->path_entry || !ed->open_button || !ed->text || !ed->status)
        return -1;
    ed->menu = gui_menu(&ed->ui, ed->menu_button, menu_action, ed);
    if (!ed->menu || gui_list_add(ed->menu, "Save        Ctrl+S") || gui_list_add(ed->menu, "Reload") ||
        gui_list_add(ed->menu, "Quit        Ctrl+Q"))
        return -1;
    ed->status->visible = 0;
    ed->text->content_key = text_key;
    ed->text->content_click = text_click;
    if (reserve(ed, 64))
        return -1;
    ed->data[0] = 0;
    gui_focus(&ed->ui, ed->text);
    return 0;
}

void editor_free(editor *ed)
{
    gui_ui_free(&ed->ui);
    free(ed->data);
    ed->data = NULL;
}

void editor_key(editor *ed, const gui_key *key)
{
    if (!key->pressed)
        return;
    if ((key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR && ed->ui.menu_open < 0) {
        switch (key->utf8[0]) {
        case 's': case 'S': editor_save(ed); return;
        case 'q': case 'Q': request_quit(ed); return;
        case 'o': case 'O':
            gui_focus(&ed->ui, ed->path_entry);
            return;
        default: break;
        }
    }
    if (key->sym == GUI_KEY_F10) {
        gui_menu_toggle(&ed->ui, ed->menu);
        return;
    }
    gui_ui_key(&ed->ui, key);
}

void editor_pointer_button(editor *ed, int x, int y, unsigned button, int pressed)
{
    if (button == 0x110u && pressed && gui_chrome_hit(ed->width, x, y) == GUI_CHROME_CLOSE) {
        request_quit(ed); /* as Ctrl+Q: unsaved changes ask first */
        return;
    }
    gui_ui_pointer_button(&ed->ui, x, y, button, pressed);
}

void editor_wheel(editor *ed, int x, int y, int steps)
{
    gui_ui_wheel(&ed->ui, x, y, steps);
}

void editor_draw(editor *ed, gui_canvas *canvas)
{
    gui_fill(canvas, 0, 0, ed->width, ed->height, GUI_CANVAS_BG);
    gui_ui_draw(&ed->ui, canvas);
    gui_chrome_status(ed->chrome, canvas, ed->width, ed->height, ed->status->text);
    if (ed->chrome) {
        const char *slash = strrchr(ed->path, '/');
        gui_chrome_draw(ed->chrome, canvas, ed->width, ed->height, slash ? slash + 1 : ed->path);
    }
}
