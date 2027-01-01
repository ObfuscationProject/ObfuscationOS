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

static int line_height(const editor* ed)
{
    return gui_fontset_line_height(ed->fonts) + 2;
}

static void set_message(editor* ed, const char* message)
{
    ed->disk_prompt = ed->new_armed = ed->replace_armed = 0;
    gui_document_close(ed->replacement);
    ed->replacement = NULL;
    ed->quit_armed = 0;
    ed->open_armed[0] = 0;
    if (ed->quit_after_save)
    {
        message = gui_text(
            "Waiting for disk. Esc stays, Ctrl+Shift+Q forces quit",
            "正在等待磁盘。Esc 取消退出，Ctrl+Shift+Q 强制退出"
        );
    }
    snprintf(ed->message, sizeof(ed->message), "%s", message);
}

static int update_status(editor* ed)
{
    static const char* names[] = {"UTF-8", "UTF-8 BOM", "UTF-16LE", "UTF-16BE", "GB18030"};
    char text[224];
    snprintf(
        text,
        sizeof(text),
        "%s%s  %s  %s%s",
        ed->message,
        ed->dirty ? gui_text("  [modified]", "  [已修改]") : "",
        ed->mixed  ? gui_text("Mixed", "混合")
        : ed->crlf ? "CRLF"
                   : "LF",
        names[ed->encoding],
        ed->wrapped ? gui_text("  Wrap", "  换行") : ""
    );
    return gui_set_text(ed->status, text);
}

static void refuse(editor* ed, const char* message)
{
    ed->quit_after_save = 0;
    snprintf(ed->refused, sizeof(ed->refused), "%s", message);
    set_message(ed, message);
    update_status(ed);
}

static int pair_at(const editor* ed, size_t at)
{
    return at + 1 < ed->length && ed->data[at] == '\r' && ed->data[at + 1] == '\n';
}

static unsigned block_at(const editor_index* idx, size_t offset)
{
    unsigned low = 0, high = idx ? idx->count : 0;
    while (high > low + 1)
    {
        unsigned mid = (low + high) / 2;
        if (idx->blocks[mid].at <= offset)
        {
            low = mid;
        }
        else
        {
            high = mid;
        }
    }
    return low;
}

static int line_index(const editor* ed, size_t offset)
{
    unsigned block = block_at(ed->index, offset);
    int line = ed->index ? (int)ed->index->blocks[block].lines : 0;
    for (size_t i = ed->index ? ed->index->blocks[block].at : 0; i < offset; ++i)
    {
        line += ed->data[i] == '\n';
    }
    return line;
}

/* Keep 1-2 KiB checkpoints. Move the suffix's coordinates without reading
 * the text again, and split only the span touched by the splice. */
static void index_splice(editor_index* idx, const char* data, size_t length, size_t from, size_t to, size_t inserted)
{
    if (!idx)
    {
        return;
    }
    unsigned first = block_at(idx, from), end = block_at(idx, to) + 1;
    if (first)
    {
        --first;
    }
    if (end < idx->count)
    {
        ++end;
    }
    size_t old_end = end < idx->count ? idx->blocks[end].at : length - inserted + (to - from);
    size_t finish = old_end - (to - from) + inserted, start = idx->blocks[first].at;
    unsigned spans = (unsigned)((finish - start + 2047) / 2048);
    if (!spans)
    {
        spans = 1;
    }
    unsigned tail = idx->count - end;
    memmove(idx->blocks + first + spans, idx->blocks + end, tail * sizeof(idx->blocks[0]));
    unsigned lines = idx->blocks[first].lines;
    for (unsigned k = 0; k < spans; ++k)
    {
        size_t stop = start + (finish - start) / (spans - k);
        idx->blocks[first + k].at = (unsigned)start;
        idx->blocks[first + k].lines = lines;
        while (start < stop)
        {
            lines += data[start++] == '\n';
        }
    }
    idx->count = first + spans + tail;
    if (tail)
    {
        unsigned delta = lines - idx->blocks[first + spans].lines;
        for (unsigned i = first + spans; i < idx->count; ++i)
        {
            idx->blocks[i].at += (unsigned)(inserted - (to - from));
            idx->blocks[i].lines += delta;
        }
    }
}

static int line_count(editor* ed)
{
    ed->indexed = 1;
    return line_index(ed, ed->length) + 1;
}

static size_t line_offset(const editor* ed, int line)
{
    if (line <= 0)
    {
        return 0;
    }
    const editor_index* idx = ed->index;
    unsigned low = 0, high = idx ? idx->count : 0;
    while (high > low + 1)
    {
        unsigned mid = (low + high) / 2;
        if (idx->blocks[mid].lines < (unsigned)line)
        {
            low = mid;
        }
        else
        {
            high = mid;
        }
    }
    size_t at = idx ? idx->blocks[low].at : 0;
    int current = idx ? (int)idx->blocks[low].lines : 0;
    while (at < ed->length && current < line)
    {
        const char* end = memchr(ed->data + at, '\n', ed->length - at);
        if (!end)
        {
            return ed->length;
        }
        at = (size_t)(end - ed->data) + 1;
        ++current;
    }
    return at;
}

static size_t line_start(const editor* ed, size_t offset)
{
    return line_offset(ed, line_index(ed, offset));
}

static size_t line_end(const editor* ed, size_t offset)
{
    size_t next = line_offset(ed, line_index(ed, offset) + 1);
    if (!next || next <= offset || ed->data[next - 1] != '\n')
    {
        return ed->length;
    }
    return next >= 2 && ed->data[next - 2] == '\r' ? next - 2 : next - 1;
}

static size_t previous_boundary(const editor* ed, size_t offset)
{
    return offset >= 2 && pair_at(ed, offset - 2) ? offset - 2 : gui_cluster_previous(ed->data, ed->length, offset);
}

static size_t next_boundary(const editor* ed, size_t offset)
{
    return pair_at(ed, offset) ? offset + 2 : gui_cluster_next(ed->data, ed->length, offset);
}

/* Only continuations need storage. Logical line numbers still come from
 * the block index, including in a document made entirely of newlines. */
static size_t breaks_before(const editor* ed, size_t value, int by_row)
{
    size_t low = 0, high = ed->wrap.count;
    while (low < high)
    {
        size_t mid = low + (high - low) / 2;
        const editor_break* b = &ed->wrap.breaks[mid];
        if ((by_row ? b->row : b->at) < value)
        {
            low = mid + 1;
        }
        else
        {
            high = mid;
        }
    }
    return low;
}

static int row_index(const editor* ed, size_t at)
{
    return line_index(ed, at) + (int)breaks_before(ed, at + 1, 0);
}

static size_t row_offset(const editor* ed, int row)
{
    if (row <= 0)
    {
        return 0;
    }
    size_t i = breaks_before(ed, row, 1);
    if (i < ed->wrap.count && ed->wrap.breaks[i].row == (unsigned)row)
    {
        return ed->wrap.breaks[i].at;
    }
    return line_offset(ed, row - (int)i);
}

static size_t row_end(const editor* ed, size_t start)
{
    size_t i = breaks_before(ed, start + 1, 0);
    size_t end = line_end(ed, start);
    return i < ed->wrap.count && ed->wrap.breaks[i].at < end ? ed->wrap.breaks[i].at : end;
}

static int continuation(const editor* ed, size_t at)
{
    return at && at < ed->length && ed->data[at - 1] != '\n' && ed->data[at] != '\n' && !pair_at(ed, at);
}

static int add_break(editor_wrap* wrap, size_t at, size_t row)
{
    if (wrap->count == wrap->capacity)
    {
        size_t capacity = wrap->capacity ? wrap->capacity * 2 : 64;
        editor_break* next = realloc(wrap->breaks, capacity * sizeof(*next));
        if (!next)
        {
            return -1;
        }
        wrap->capacity = capacity;
        wrap->breaks = next;
    }
    wrap->breaks[wrap->count++] = (editor_break){at, row};
    return 0;
}

/* Cache nominal advances instead of shaping off-screen rows. Round up
 * for fractional advances, and keep combining sequences together. */
static int advance_width(editor* ed, uint32_t c)
{
    unsigned key = c % 512;
    if (!ed->widths[key] || ed->glyphs[key] != c)
    {
        ed->glyphs[key] = c;
        ed->widths[key] = gui_fontset_advance(ed->fonts, c) + 1;
    }
    return ed->widths[key];
}

static int flow(editor* ed, editor_wrap* out, size_t start, size_t stop, int row)
{
    const char* text = ed->data;
    int width = ed->wrap.width;
    size_t space = start;
    int x = 0;
    for (size_t at = start; at < stop;)
    {
        if (text[at] == '\n' || pair_at(ed, at))
        {
            at += text[at] == '\n' ? 1 : 2;
            start = space = at;
            ++row;
            x = 0;
            continue;
        }
        uint32_t c = (unsigned char)text[at];
        size_t next = at + 1;
        if (c >= 128 || (next < stop && (unsigned char)text[next] >= 128))
        {
            gui_utf8_next(text + at, stop - at, &c);
            size_t limit = stop - at > 1024 ? at + 1024 : stop;
            while (limit < stop && ((unsigned char)text[limit] & 0xc0) == 0x80)
            {
                --limit;
            }
            next = gui_cluster_next(text, limit, at);
        }
        int w = advance_width(ed, c);
        if (at > start && (x + w > width || next - start > 1024))
        {
            at = space > start ? space : at;
            if (add_break(out, at, ++row))
            {
                return -1;
            }
            start = space = at;
            x = 0;
            continue;
        }
        x += w;
        at = next;
        if (c == ' ' || c == '\t')
        {
            space = at;
        }
    }
    return 0;
}

static void wrap_failed(editor* ed)
{
    ed->wrap.count = ed->wrap.width = ed->wrapped = 0;
    set_message(ed, gui_text("Not enough memory for wrap", "内存不足，无法自动换行"));
    update_status(ed);
}

/* Reflow edited lines. On a very long line retain distant soft breaks as
 * anchors, so even inserting at the start only measures a small window. */
static void reflow(editor* ed, size_t from, size_t to, size_t inserted, int old_lines)
{
    editor_wrap* wrap = &ed->wrap;
    size_t start = line_start(ed, from), end = line_end(ed, from + inserted);
    size_t first = breaks_before(ed, start, 0);
    size_t last = breaks_before(ed, end - inserted + (to - from) + 1, 0);
    if (from - start > 4096)
    {
        size_t i = breaks_before(ed, from - 2048, 0);
        if (i > first)
        {
            first = i;
            start = wrap->breaks[first - 1].at;
        }
    }
    size_t anchor = breaks_before(ed, to + 4096, 0);
    if (anchor < last)
    {
        last = anchor;
        end = wrap->breaks[last].at - (to - from) + inserted;
    }
    editor_wrap part = {0};
    if (flow(ed, &part, start, end, line_index(ed, start) + (int)first))
    {
        goto failed;
    }
    size_t total = wrap->count - (last - first) + part.count;
    if (total > wrap->capacity)
    {
        editor_break* next = realloc(wrap->breaks, 2 * total * sizeof(*next));
        if (!next)
        {
            goto failed;
        }
        wrap->breaks = next;
        wrap->capacity = 2 * total;
    }
    if (last < wrap->count)
    {
        memmove(wrap->breaks + first + part.count, wrap->breaks + last, (wrap->count - last) * sizeof(editor_break));
        int delta = line_index(ed, ed->length) - old_lines + (int)part.count - (int)(last - first);
        for (size_t i = first + part.count; i < total; ++i)
        {
            wrap->breaks[i].at += inserted - (to - from);
            wrap->breaks[i].row += delta;
        }
    }
    if (part.count)
    {
        memcpy(wrap->breaks + first, part.breaks, part.count * sizeof(editor_break));
    }
    wrap->count = total;
    free(part.breaks);
    return;
failed:
    free(part.breaks);
    wrap_failed(ed);
}

static int column_of(const editor* ed, size_t offset)
{
    int column = 0;
    for (size_t at = line_start(ed, offset); at < offset;)
    {
        at = at + 1 < offset && (unsigned char)ed->data[at] < 128 && (unsigned char)ed->data[at + 1] < 128
                 ? at + 1
                 : next_boundary(ed, at);
        ++column;
    }
    return column;
}

static size_t offset_at_column(const editor* ed, size_t start, int column)
{
    size_t end = line_end(ed, start), at = start;
    for (int step = 0; step < column && at < end; ++step)
    {
        at = at + 1 < end && (unsigned char)ed->data[at] < 128 && (unsigned char)ed->data[at + 1] < 128
                 ? at + 1
                 : next_boundary(ed, at);
    }
    return at;
}

static int reserve(editor* ed, size_t extra)
{
    if (ed->length + extra + 1 <= ed->capacity)
    {
        return 0;
    }
    if (ed->length + extra > EDITOR_MAX_DOCUMENT)
    {
        return -1;
    }
    size_t grown = (ed->length + extra + 1) * 2;
    char* next = realloc(ed->data, grown);
    if (!next)
    {
        return -1;
    }
    ed->data = next;
    ed->capacity = grown;
    return 0;
}

/* ---- changes and their history --------------------------------------------- */

enum
{
    CHANGE_OTHER,
    CHANGE_TYPED,
    CHANGE_BACKSPACE,
    CHANGE_DELETE
};

static void drop_change(editor* ed, editor_change* change)
{
    ed->history_bytes -= change->removed_length + change->inserted_length;
    free(change->removed);
    free(change->inserted);
    memset(change, 0, sizeof(*change));
}

static void clear_reservation(editor* ed)
{
    free(ed->reserved.removed);
    free(ed->reserved.inserted);
    ed->reserved = (editor_change){0};
}

static void forget_changes(editor* ed)
{
    clear_reservation(ed);
    for (int index = 0; index < ed->change_count; ++index)
    {
        drop_change(ed, &ed->changes[index]);
    }
    ed->change_count = ed->change_at = 0;
    ed->saved_at = ed->dirty ? -1 : 0;
    ed->saving_at = ed->queued_at = -1;
    ed->sealed = 1;
}

static void forget_oldest(editor* ed)
{
    drop_change(ed, &ed->changes[0]);
    memmove(ed->changes, ed->changes + 1, (size_t)(ed->change_count - 1) * sizeof(*ed->changes));
    memset(&ed->changes[--ed->change_count], 0, sizeof(*ed->changes));
    --ed->change_at;
    if (ed->saving_at >= 0)
    {
        --ed->saving_at;
    }
    if (ed->queued_at >= 0)
    {
        --ed->queued_at;
    }
    if (ed->saved_at >= 0)
    {
        --ed->saved_at; /* -1 when the saved state is out of reach */
    }
}

static char* copy_bytes(const char* data, size_t length)
{
    char* copy = malloc(length + 1);
    if (copy)
    {
        memcpy(copy, data, length);
        copy[length] = 0;
    }
    return copy;
}

/* `into` becomes first + second. */
static int join_bytes(char** into, const char* first, size_t first_length, const char* second, size_t second_length)
{
    char* joined = malloc(first_length + second_length + 1);
    if (!joined)
    {
        return -1;
    }
    memcpy(joined, first, first_length);
    memcpy(joined + first_length, second, second_length);
    joined[first_length + second_length] = 0;
    free(*into);
    *into = joined;
    return 0;
}

/* A run of typed characters, of Backspace or of Delete is one change. */
static int join_change(editor* ed, int kind, size_t from, size_t to, const char* text, size_t length)
{
    editor_change* last = ed->change_at ? &ed->changes[ed->change_at - 1] : NULL;
    if (!last || ed->sealed || last->kind != kind || last->inserted_length + last->removed_length >= 65536)
    {
        return 0;
    }
    if (kind == CHANGE_TYPED && from == to && from == last->at + last->inserted_length && text[0] != '\n'
        && text[0] != '\r')
    {
        if (join_bytes(&last->inserted, last->inserted, last->inserted_length, text, length))
        {
            return 0;
        }
        last->inserted_length += length;
        ed->history_bytes += length;
        return 1;
    }
    if (kind == CHANGE_BACKSPACE && to == last->at)
    {
        if (join_bytes(&last->removed, ed->data + from, to - from, last->removed, last->removed_length))
        {
            return 0;
        }
        last->at = from;
    }
    else if (kind == CHANGE_DELETE && from == last->at)
    {
        if (join_bytes(&last->removed, last->removed, last->removed_length, ed->data + from, to - from))
        {
            return 0;
        }
    }
    else
    {
        return 0;
    }
    last->removed_length += to - from;
    ed->history_bytes += to - from;
    return 1;
}

/* -1: no memory to undo it with, and nothing changed. */
static int record(editor* ed, int kind, size_t from, size_t to, const char* text, size_t length)
{
    /* A conversion that was prepared continues a typed run in its own memory. */
    if (ed->ui.reserved && ed->reserved.kind == CHANGE_TYPED)
    {
        editor_change* last = &ed->changes[ed->change_at - 1];
        memcpy(ed->reserved.inserted + last->inserted_length, text, length);
        last->inserted_length += length;
        ed->reserved.inserted[last->inserted_length] = 0;
        free(last->inserted);
        last->inserted = ed->reserved.inserted;
        ed->reserved.inserted = NULL;
        ed->history_bytes += length;
        return 0;
    }
    /* After an undo the history is sealed, so what is joined here is its end. */
    if (!ed->ui.reserved && join_change(ed, kind, from, to, text, length))
    {
        return 0;
    }
    editor_change change = {
        .at = from,
        .removed_length = to - from,
        .inserted_length = length,
        .caret = ed->caret,
        .mark = ed->mark,
        .marked = ed->marked,
        .kind = kind
    };
    if (ed->reserved.removed && ed->reserved.removed_length == to - from && ed->reserved.inserted_length == length)
    {
        change.removed = ed->reserved.removed;
        change.inserted = ed->reserved.inserted;
        ed->reserved = (editor_change){0};
        memcpy(change.removed, ed->data + from, to - from);
        change.removed[to - from] = 0;
        memcpy(change.inserted, text, length);
        change.inserted[length] = 0;
    }
    else
    {
        change.removed = copy_bytes(ed->data + from, to - from);
        change.inserted = copy_bytes(text, length);
    }
    if (!change.removed || !change.inserted)
    {
        free(change.removed);
        free(change.inserted);
        return -1;
    }
    while (ed->change_count > ed->change_at) /* a change after an undo ends the redo */
    {
        drop_change(ed, &ed->changes[--ed->change_count]);
    }
    if (ed->saving_at > ed->change_at)
    {
        ed->saving_at = -1;
    }
    if (ed->queued_at > ed->change_at)
    {
        ed->queued_at = -1;
    }
    if (ed->saved_at > ed->change_at)
    {
        ed->saved_at = -1;
    }
    if (ed->change_count == EDITOR_MAX_CHANGES)
    {
        forget_oldest(ed);
    }
    ed->changes[ed->change_count++] = change;
    ed->change_at = ed->change_count;
    ed->history_bytes += change.removed_length + change.inserted_length;
    ed->sealed = kind == CHANGE_OTHER || (kind == CHANGE_TYPED && (text[0] == '\n' || text[0] == '\r'));
    while (ed->history_bytes > EDITOR_MAX_HISTORY && ed->change_count > 1)
    {
        forget_oldest(ed);
    }
    return 0;
}

/* An edit reserves before recording. Undo and redo revisit lengths that already fit. */
static void splice(editor* ed, size_t from, size_t to, const char* text, size_t length)
{
    int old_lines = ed->wrap.width ? line_index(ed, ed->length) : 0;
    memmove(ed->data + from + length, ed->data + to, ed->length - to + 1);
    memcpy(ed->data + from, text, length);
    ++ed->ui.revision;
    ed->length = ed->length - (to - from) + length;
    if (ed->pending && !ed->request.save)
    {
        ed->edited_during_load = 1;
    }
    index_splice(ed->index, ed->data, ed->length, from, to, length);
    if (ed->wrap.width)
    {
        reflow(ed, from, to, length, old_lines);
    }
    syntax_change(&ed->code, ed->data, ed->length, from, to - from, length);
    ed->indexed = ed->measured = 0;
    /* A drag still held selects from the caret on: the text of its press moved. */
    ed->caret = ed->press_from = ed->press_to = gui_cluster_ceil(ed->data, ed->length, from + length);
    ed->marked = 0;
    ed->quit_armed = ed->new_armed = 0;
    ed->open_armed[0] = 0;
}

/* Every edit: [from, to) becomes text, with an undo entry. */
static void change(editor* ed, int kind, size_t from, size_t to, const char* text, size_t length)
{
    if (from == to && !length)
    {
        return;
    }
    if (length > to - from && ed->length + (length - (to - from)) > EDITOR_MAX_DOCUMENT)
    {
        refuse(ed, gui_text("Document too large", "文档太大"));
        return;
    }
    if (length > to - from && reserve(ed, length - (to - from)))
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    /* An edit that cannot be undone is not made: a following Undo and Save
     * would write what the user took back. */
    if (record(ed, kind, from, to, text, length))
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    /* The edit withdraws a question that waits for a second key. */
    if (!ed->pending && (!ed->dirty || ed->quit_armed || ed->open_armed[0] || ed->new_armed || ed->replace_armed))
    {
        set_message(ed, "");
    }
    splice(ed, from, to, text, length);
    ed->dirty = 1;
}

void editor_selection(const editor* ed, size_t* from, size_t* to)
{
    *from = *to = ed->caret;
    if (!ed->marked)
    {
        return;
    }
    if (ed->mark < ed->caret)
    {
        *from = ed->mark;
    }
    else
    {
        *to = ed->mark;
    }
}

static void replace_selection(editor* ed, int kind, const char* text, size_t length)
{
    size_t from, to;
    editor_selection(ed, &from, &to);
    /* Typing over a selection starts a new run with the selection as its undo state. */
    if (from != to)
    {
        ed->sealed = 1;
    }
    change(ed, kind, from, to, text, length);
}

/* Moves the caret; with `extend` the selection follows. */
static void move_caret(editor* ed, size_t caret, int extend)
{
    if (extend && !ed->marked)
    {
        ed->mark = ed->caret;
    }
    ed->marked = extend;
    ed->caret = caret;
    ed->sealed = 1;
}

/* Shape a small window even when the whole document is one line. */
static size_t visible_end(const editor* ed, size_t start, size_t end)
{
    return end - start > 1024 ? gui_cluster_floor(ed->data, ed->length, start + 1024) : end;
}

/* A completed pass can make the unchanged suffix visible again. */
int editor_syntax_step(editor* ed)
{
    size_t begin = ed->code.next;
    syntax_step(&ed->code, ed->data, ed->length);
    size_t end = ed->code.next;
    if (end <= begin)
    {
        return 0;
    }
    /* Matching brackets can be offscreen. */
    if (begin <= ed->caret + 65536 && ed->caret <= end + 65536)
    {
        return 1;
    }
    int h = line_height(ed);
    int line = ed->text->offset / h;
    if (line)
    {
        --line;
    }
    int count = ed->text->height / h + 4;
    for (int i = 0; i < count; ++i)
    {
        size_t start = row_offset(ed, line + i);
        if (start >= end)
        {
            break;
        }
        if (!ed->wrapped && start < ed->view_start && ed->view_start <= line_end(ed, start))
        {
            start = ed->view_start;
        }
        if (start < end && start + 1024 > begin)
        {
            return 1;
        }
    }
    return 0;
}

static void keep_caret_visible(editor* ed)
{
    gui_widget* text = ed->text;
    int lines = line_count(ed);
    ed->gutter = 28;
    for (int n = lines; n >= 100; n /= 10)
    {
        ed->gutter += 10;
    }
    int width = text->width - 28 - ed->gutter;
    width = ed->wrapped ? (width > 0 ? width : 1) : 0;
    if (ed->wrap.width != width)
    {
        ed->wrap.width = width;
        ed->wrap.count = 0;
        if (width && flow(ed, &ed->wrap, 0, ed->length, 0))
        {
            wrap_failed(ed);
        }
    }
    text->content_height = (lines + (int)ed->wrap.count) * line_height(ed) + 2 * TEXT_PAD;
    int row = row_index(ed, ed->caret);
    int top = TEXT_PAD + row * line_height(ed);
    size_t start = row_offset(ed, row);
    size_t anchor = ed->find.mode && ed->marked && ed->mark >= start && ed->mark < ed->caret ? ed->mark : ed->caret;
    ed->measured = 0;
    ed->view_start = start;
    if (!ed->wrapped
        && (anchor - start > 1024
            || (anchor - start > 8
                && gui_text_width(ed->fonts, ed->data + start, anchor - start) > text->width - 28 - ed->gutter)))
    {
        size_t at = anchor;
        for (int i = 0; i < 8 && at > start; ++i)
        {
            at = previous_boundary(ed, at);
        }
        ed->view_start = at;
    }
    int view = text->height - 4;
    if (top < text->offset)
    {
        gui_scroll_to(text, top - TEXT_PAD);
    }
    else if (top + line_height(ed) > text->offset + view)
    {
        gui_scroll_to(text, top + line_height(ed) + TEXT_PAD - view);
    }
    else
    {
        gui_scroll_to(text, text->offset); /* clamp after a shrink */
    }
}

static void draw_text(gui_widget* scroll, gui_canvas* canvas, int origin_x, int origin_y, void* user)
{
    editor* ed = user;
    int height = line_height(ed), ascent = gui_fontset_ascent(ed->fonts);
    int dark = ed->dark || ed->ui.dark;
    uint32_t accent = dark ? OK_THEME_GAMBOGE : GUI_ACCENT;
    if (dark)
    {
        gui_fill(canvas, origin_x, scroll->y + 2, scroll->width, scroll->height - 4, OK_THEME_INK);
    }
    size_t bracket = ed->caret;
    size_t match = syntax_match(&ed->code, ed->data, ed->length, &bracket);
    int current = line_index(ed, ed->caret);
    int left = origin_x + ed->gutter + TEXT_PAD;
    int first = (scroll->offset - TEXT_PAD) / height - 1;
    int focused = gui_focused(&ed->ui) == scroll;
    size_t from, to;
    editor_selection(ed, &from, &to);
    int row = first > 0 ? first : 0;
    for (size_t start = row_offset(ed, row);; ++row)
    {
        int line = line_index(ed, start);
        size_t full_end = row_end(ed, start);
        int soft = continuation(ed, full_end);
        int y = origin_y + TEXT_PAD + row * height;
        if (y + height + 2 > canvas->clip_y0 && y < canvas->clip_y1)
        {
            if (line == current)
            {
                gui_fill(canvas, origin_x, y, scroll->width, height, dark ? OK_THEME_DAI : OK_THEME_PAPER);
            }
            gui_fill(canvas, origin_x + ed->gutter, y, 1, height, dark ? OK_THEME_LINE_DARK : OK_THEME_AGED_LINE);
            if (!continuation(ed, start))
            {
                char number[16];
                int digits = snprintf(number, sizeof(number), "%d", line + 1);
                gui_fontset* small = ed->chrome && ed->chrome->status ? ed->chrome->status : ed->fonts;
                int number_x = origin_x + ed->gutter - 5 - gui_text_width(small, number, (size_t)digits);
                gui_draw_text(
                    canvas,
                    small,
                    number_x,
                    y + ascent + 1,
                    number,
                    (size_t)digits,
                    line == current ? accent
                    : dark          ? OK_THEME_NOTE_TEXT
                                    : OK_THEME_MUTED
                );
            }
            if (!ed->wrapped && ed->view_start > start && ed->view_start <= full_end)
            {
                start = ed->view_start;
            }
            size_t end = visible_end(ed, start, full_end);
            size_t a = from < start ? start : from > end ? end : from, b = to > end ? end : to < a ? a : to;
            const int here = focused && ed->caret >= start && ed->caret <= end && !(soft && ed->caret == end);
            char* joined = here && ed->ui.preedit.length
                               ? gui_preedit_splice(&ed->ui.preedit, ed->data + start, end - start, ed->caret - start)
                               : NULL;
            if (joined)
            {
                size_t length = end - start + ed->ui.preedit.length;
                gui_draw_text(
                    canvas,
                    ed->fonts,
                    left,
                    y + ascent + 1,
                    joined,
                    length,
                    dark ? OK_THEME_PAPER_HI : GUI_TEXT
                );
                gui_preedit preedit = ed->ui.preedit;
                preedit.dark = dark;
                int x =
                    gui_preedit_draw(&preedit, canvas, ed->fonts, left, y, height, joined, length, ed->caret - start);
                if (x >= 0)
                {
                    gui_fill(canvas, left + x, y, 1, height, accent);
                }
                free(joined);
            }
            else
            {
                if (match < ed->length)
                {
                    size_t brackets[] = {bracket, match};
                    for (int i = 0; i < 2; ++i)
                    {
                        if (brackets[i] < start || brackets[i] >= end)
                        {
                            continue;
                        }
                        size_t off = brackets[i] - start;
                        int x = gui_text_caret_x(ed->fonts, ed->data + start, end - start, off);
                        int right = gui_text_caret_x(ed->fonts, ed->data + start, end - start, off + 1);
                        gui_fill(canvas, left + x, y, right - x, height, OK_THEME_GAMBOGE);
                    }
                }
                uint32_t inks[1024];
                if (ed->code.tags || dark)
                {
                    static const uint32_t palette[][PROPERTY + 1] = {
                        {GUI_TEXT,
                         OK_THEME_CODE_KEYWORD,
                         OK_THEME_CODE_STRING,
                         OK_THEME_CODE_NUMBER,
                         OK_THEME_MUTED,
                         OK_THEME_CODE_KEYWORD,
                         OK_THEME_CODE_PROPERTY},
                        {OK_THEME_PAPER_HI,
                         OK_THEME_CODE_KEYWORD_DARK,
                         OK_THEME_CODE_STRING_DARK,
                         OK_THEME_CODE_NUMBER_DARK,
                         OK_THEME_NOTE_TEXT,
                         OK_THEME_CODE_KEYWORD_DARK,
                         OK_THEME_CODE_PROPERTY_DARK}
                    };
                    for (size_t i = start; i < end; ++i)
                    {
                        inks[i - start] = dark && match < ed->length && (i == bracket || i == match)
                                              ? OK_THEME_INK
                                              : palette[dark][syntax_at(&ed->code, i)];
                    }
                }
                gui_draw_colored_text(
                    canvas,
                    ed->fonts,
                    left,
                    y + ascent + 1,
                    y,
                    height,
                    ed->data + start,
                    end - start,
                    a - start,
                    b - start,
                    focused && !dark,
                    !soft && end == full_end && from <= end && to > end,
                    ed->code.tags || dark ? inks : NULL
                );
                if (here)
                {
                    int x = gui_text_caret_x(ed->fonts, ed->data + start, end - start, ed->caret - start);
                    gui_fill(canvas, left + x, y, 1, height, accent);
                }
            }
        }
        if (full_end >= ed->length || y >= canvas->clip_y1)
        {
            break;
        }
        start = soft ? full_end : next_boundary(ed, full_end);
    }
}

static void index_matches(editor* ed)
{
    gui_find* bar = &ed->find;
    gui_find_clear(bar);
    if (ed->words->primary)
    {
        gui_find_scan_words(bar, ed->data, ed->length);
    }
    else
    {
        gui_find_scan(bar, ed->data, ed->length, 0);
    }
    size_t from, to;
    editor_selection(ed, &from, &to);
    size_t high = bar->count;
    while (bar->current < high)
    {
        size_t mid = bar->current + (high - bar->current) / 2;
        if (bar->offsets[mid] < from)
        {
            bar->current = mid + 1;
        }
        else
        {
            high = mid;
        }
    }
    if (bar->current == bar->count)
    {
        bar->current = 0;
    }
    gui_find_count(bar);
}

static void after_change(editor* ed)
{
    if (!ed->indexed && (ed->find.mode == GUI_FIND || ed->find.mode == GUI_REPLACE))
    {
        index_matches(ed);
    }
    update_status(ed);
    keep_caret_visible(ed);
    ed->ui.dirty = 1;
}

static void restore(editor* ed, size_t at, size_t length, const char* text, size_t text_length)
{
    splice(ed, at, at + length, text, text_length);
    ed->dirty = ed->change_at != ed->saved_at;
    ed->sealed = 1;
}

static void undo(editor* ed)
{
    if (!ed->change_at)
    {
        set_message(ed, gui_text("Nothing to undo", "没有可撤销的操作"));
    }
    else
    {
        const editor_change* last = &ed->changes[--ed->change_at];
        size_t caret = last->caret, mark = last->mark;
        int marked = last->marked;
        restore(ed, last->at, last->inserted_length, last->removed, last->removed_length);
        ed->caret = caret <= ed->length ? caret : ed->length;
        ed->mark = mark <= ed->length ? mark : ed->length;
        ed->marked = marked;
        set_message(ed, gui_text("Undone", "已撤销"));
    }
    after_change(ed);
}

static void redo(editor* ed)
{
    if (ed->change_at == ed->change_count)
    {
        set_message(ed, gui_text("Nothing to redo", "没有可重做的操作"));
    }
    else
    {
        const editor_change* next = &ed->changes[ed->change_at++];
        restore(ed, next->at, next->removed_length, next->inserted, next->inserted_length);
        if (next->select_lines)
        {
            ed->marked = 1;
            ed->mark = next->select_lines < 0 ? ed->caret : next->at;
            if (next->select_lines < 0)
            {
                ed->caret = next->at;
            }
        }
        set_message(ed, gui_text("Redone", "已重做"));
    }
    after_change(ed);
}

enum operation
{
    KEY,
    EDIT,
    PASTE,
    UNDO,
    REDO,
    CLICK,
    DRAG,
    SAVE,
    CLOSE,
    LOGOUT,
    OPEN_TAB,
    SWITCH_TAB,
    CLOSE_TAB,
    CANCELLED
};

struct editor_input
{
    struct editor_input* next;
    enum operation operation;
    gui_key key;
    gui_text_edit edit;
    int x, y, clicks, target;
    uint64_t number;
};

static void apply_input(editor* ed);

/* Says so, and how to leave without waiting. */
static void wait_to_close(editor* ed, int operation)
{
    ed->quit_after_save = operation;
    ed->forcible = 1;
    set_message(ed, "");
    update_status(ed);
}

static int waiting(const editor* ed)
{
    return ed->pending || ed->queued.save || ed->ui.paste_target >= 0 || ed->first_input;
}

static void submit(editor* ed, struct editor_input op)
{
    size_t length = op.edit.commit_length;
    size_t size = sizeof(op) + length + 1;
    const int closing = op.operation == CLOSE || op.operation == LOGOUT;
    struct editor_input* input =
        length <= EDITOR_MAX_DOCUMENT && size + ed->input_bytes <= EDITOR_MAX_HISTORY ? malloc(size) : NULL;
    if (!input && closing)
    {
        /* A full queue must not keep the window from closing. */
        input = ed->spare;
        ed->spare = NULL;
        if (!input)
        {
            wait_to_close(ed, op.operation); /* that one is queued already */
            return;
        }
    }
    if (!input)
    {
        if (op.operation == SAVE)
        {
            ed->write_error = ENOMEM;
        }
        refuse(ed, gui_text("Cannot buffer input", "无法缓存输入"));
        return;
    }
    *input = op;
    if (op.operation == EDIT || op.operation == OPEN_TAB)
    {
        char* bytes = (char*)(input + 1);
        if (length)
        {
            memcpy(bytes, op.edit.commit, length);
        }
        bytes[length] = 0;
        input->edit.commit = bytes;
        input->edit.preedit = NULL; /* The widget owns the preedit. */
    }
    ed->input_bytes += size;
    if (ed->last_input)
    {
        ed->last_input->next = input;
    }
    else
    {
        ed->first_input = input;
    }
    ed->last_input = input;
    if (closing && (ed->first_input != input || ed->ui.paste_target >= 0))
    {
        wait_to_close(ed, op.operation);
    }
    apply_input(ed);
}

void editor_undo(editor* ed)
{
    submit(ed, (struct editor_input){.operation = UNDO});
}

void editor_redo(editor* ed)
{
    submit(ed, (struct editor_input){.operation = REDO});
}

static int text_key(gui_widget* scroll, const gui_key* key, void* user)
{
    editor* ed = user;
    if (gui_edit_command(key) == GUI_EDIT_PASTE)
    {
        submit(ed, (struct editor_input){.operation = PASTE, .target = (int)(scroll - ed->ui.widgets)});
    }
    else
    {
        submit(ed, (struct editor_input){.operation = KEY, .key = *key});
    }
    return 1;
}

static char* clean_document(editor* ed, const char* text, size_t length, size_t* used)
{
    char* clean = gui_clean_text(text, length, 0, used);
    if (clean && ed->crlf)
    {
        size_t extra = 0;
        for (size_t i = 0; i < *used; ++i)
        {
            extra += clean[i] == '\n';
        }
        size_t end = *used + extra;
        clean[end] = 0;
        for (size_t i = *used; i > 0;)
        {
            char c = clean[--i];
            clean[--end] = c;
            if (c == '\n')
            {
                clean[--end] = '\r';
            }
        }
        *used += extra;
    }
    return clean;
}

static void text_paste(gui_widget* scroll, const char* text, size_t length, void* user)
{
    (void)scroll;
    editor* ed = user;
    size_t used;
    char* clean = clean_document(ed, text, length, &used);
    if (!clean)
    {
        editor_paste_failed(ed, ENOMEM);
        return;
    }
    if (!used)
    {
        /* Also what a program leaves that ends before it wrote its text. */
        free(clean);
        editor_paste_failed(ed, ENOENT);
        return;
    }
    replace_selection(ed, CHANGE_OTHER, clean, used);
    ed->sealed = 1;
    free(clean);
    after_change(ed);
}

/* The document for an input method, and its edits. */
static void text_state(gui_widget* scroll, gui_text_state* out, void* user)
{
    (void)scroll;
    editor* ed = user;
    /* A socket wake or a scroll can leave a very long line unchanged. */
    if (!ed->measured || ed->measured_caret != ed->caret)
    {
        size_t start = row_offset(ed, row_index(ed, ed->caret));
        if (!ed->wrapped && ed->view_start > start && ed->view_start <= ed->caret)
        {
            start = ed->view_start;
        }
        size_t end = visible_end(ed, start, row_end(ed, start));
        ed->caret_x = gui_text_caret_x(ed->fonts, ed->data + start, end - start, ed->caret - start);
        ed->caret_line = row_index(ed, ed->caret);
        ed->measured_caret = ed->caret;
        ed->measured = 1;
    }
    out->text = ed->data;
    out->length = ed->length;
    out->caret = ed->caret;
    out->mark = ed->marked ? ed->mark : ed->caret;
    out->x = TEXT_PAD + ed->gutter + ed->caret_x;
    out->y = TEXT_PAD + ed->caret_line * line_height(ed);
    out->height = line_height(ed);
}

/* What an input method's edit replaces: the text around the caret it names, or
 * else the selection. */
static void edit_range(const editor* ed, const gui_text_edit* edit, size_t* from, size_t* to)
{
    editor_selection(ed, from, to);
    if (edit->before || edit->after)
    {
        *from = gui_cluster_floor(ed->data, ed->length, edit->before < ed->caret ? ed->caret - edit->before : 0);
        *to = gui_cluster_ceil(
            ed->data,
            ed->length,
            edit->after < ed->length - ed->caret ? ed->caret + edit->after : ed->length
        );
    }
}

static void apply_edit(editor* ed, const gui_text_edit* edit)
{
    size_t used, from, to;
    char* clean = clean_document(ed, edit->commit, edit->commit_length, &used);
    if (!clean)
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    if (edit->before || edit->after)
    {
        /* Refusing the insertion must also refuse its surrounding deletion. */
        edit_range(ed, edit, &from, &to);
        change(ed, CHANGE_OTHER, from, to, clean, used);
    }
    else if (used) /* composing alone leaves the selection until there is something in its place */
    {
        replace_selection(ed, CHANGE_TYPED, clean, used);
    }
    free(clean);
    after_change(ed);
}

/* Everything a conversion needs is set aside before the input method is told
 * that it was taken, so it then goes in and can be undone. */
static int reserve_edit(editor* ed, const gui_text_edit* edit)
{
    if (!edit->commit_length && !edit->before && !edit->after)
    {
        return 1;
    }
    if (ed->crlf && edit->commit_length && memchr(edit->commit, '\n', edit->commit_length))
    {
        return 0;
    }
    /* Earlier input goes first, and a document on its way has no place yet. */
    if (ed->first_input || ed->applying || ed->ui.paste_target >= 0 || (ed->pending && !ed->path[0])
        || (ed->queued.save && !ed->queued.data))
    {
        return 0;
    }
    size_t from, to;
    edit_range(ed, edit, &from, &to);
    const size_t removed = to - from;
    if (edit->commit_length > EDITOR_MAX_DOCUMENT - (ed->length - removed)
        || (edit->commit_length > removed && reserve(ed, edit->commit_length - removed)))
    {
        return 0;
    }
    clear_reservation(ed);
    const editor_change* last = ed->change_at ? &ed->changes[ed->change_at - 1] : NULL;
    const size_t prefix = !removed && !ed->sealed && last && last->inserted_length + last->removed_length < 65536
                                  && last->kind == CHANGE_TYPED && from == last->at + last->inserted_length
                              ? last->inserted_length
                              : 0;
    ed->reserved = (editor_change){
        .kind = prefix ? CHANGE_TYPED : CHANGE_OTHER,
        .at = from,
        .caret = ed->caret,
        .mark = ed->mark,
        .marked = ed->marked,
        .removed_length = removed,
        .inserted_length = edit->commit_length,
        .removed = malloc(removed + 1),
        .inserted = malloc(prefix + edit->commit_length + 1)
    };
    if (!ed->reserved.removed || !ed->reserved.inserted)
    {
        clear_reservation(ed);
        return 0;
    }
    if (prefix)
    {
        memcpy(ed->reserved.inserted, last->inserted, prefix);
    }
    if (ed->pending && !ed->request.save)
    {
        ed->edited_during_load = 1; /* the document stays */
    }
    return 1;
}

static int apply_reserved(editor* ed, const gui_text_edit* edit)
{
    if (!edit->commit_length && !edit->before && !edit->after)
    {
        return 1;
    }
    size_t from, to;
    edit_range(ed, edit, &from, &to);
    const editor_change* kept = &ed->reserved;
    if (!kept->removed || kept->at != from || kept->removed_length != to - from
        || kept->inserted_length != edit->commit_length || kept->caret != ed->caret || kept->marked != ed->marked
        || (ed->marked && kept->mark != ed->mark))
    {
        return 0;
    }
    change(ed, from == to ? CHANGE_TYPED : CHANGE_OTHER, from, to, edit->commit, edit->commit_length);
    clear_reservation(ed);
    after_change(ed);
    return 1;
}

static int text_edit(gui_widget* scroll, const gui_text_edit* edit, void* user, int reserve_only)
{
    (void)scroll;
    editor* ed = user;
    if (!edit)
    {
        clear_reservation(ed);
        apply_input(ed); /* what was asked for meanwhile */
        return 1;
    }
    if (reserve_only)
    {
        return reserve_edit(ed, edit);
    }
    if (edit->prepared)
    {
        return apply_reserved(ed, edit);
    }
    if (edit->refused)
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return 1;
    }
    submit(ed, (struct editor_input){.operation = EDIT, .edit = *edit});
    return 1;
}

static int text_command(editor* ed, int command)
{
    size_t from, to;
    editor_selection(ed, &from, &to);
    switch (command)
    {
        case GUI_EDIT_ALL:
            ed->mark = 0;
            ed->marked = 1;
            ed->caret = ed->length;
            ed->sealed = 1;
            ed->ui.dirty = 1;
            return 1; /* the view stays */
        case GUI_EDIT_COPY:
        case GUI_EDIT_CUT:
            if (from == to)
            {
                return 1;
            }
            if (!ed->ui.clipboard.copy || ed->ui.clipboard.copy(ed->ui.clipboard.context, ed->data + from, to - from))
            {
                return -1;
            }
            if (command == GUI_EDIT_CUT)
            {
                change(ed, CHANGE_OTHER, from, to, "", 0);
                after_change(ed);
            }
            return 1;
        case GUI_EDIT_UNDO:
            undo(ed);
            return 1;
        case GUI_EDIT_REDO:
            redo(ed);
            return 1;
        default:
            return 0;
    }
}

/* A soft boundary belongs to the following row. */
static size_t at_x(const editor* ed, size_t start, int x)
{
    size_t end = visible_end(ed, start, row_end(ed, start));
    size_t at = start + gui_text_offset_at(ed->fonts, ed->data + start, end - start, x);
    if (ed->wrapped && at == end && at > start && continuation(ed, end))
    {
        return previous_boundary(ed, end);
    }
    return at;
}

static size_t lines_away(const editor* ed, int lines)
{
    if (ed->wrapped)
    {
        int row = row_index(ed, ed->caret);
        int last = row_index(ed, ed->length);
        int target = row + lines < 0 ? 0 : row + lines > last ? last : row + lines;
        if (row == target)
        {
            return ed->caret;
        }
        size_t here = row_offset(ed, row);
        int x = gui_text_caret_x(ed->fonts, ed->data + here, row_end(ed, here) - here, ed->caret - here);
        return at_x(ed, row_offset(ed, target), x);
    }
    size_t start = line_start(ed, ed->caret);
    size_t initial = start;
    for (; lines < 0 && start > 0; ++lines)
    {
        start = line_start(ed, start - 1);
    }
    for (; lines > 0; --lines)
    {
        size_t end = line_end(ed, start);
        if (end >= ed->length)
        {
            break;
        }
        start = next_boundary(ed, end);
    }
    return start == initial ? ed->caret : offset_at_column(ed, start, column_of(ed, ed->caret));
}

static size_t leading_space(const char* text, size_t start, size_t end)
{
    while (start < end && (text[start] == ' ' || text[start] == '\t'))
    {
        ++start;
    }
    return start;
}

static void indent(editor* ed, size_t from, size_t to)
{
    /* A whitespace-only hostile line must not duplicate megabytes on Enter. */
    size_t start = line_start(ed, from);
    size_t n = leading_space(ed->data, start, from - start > 4096 ? start + 4096 : from) - start;
    size_t last = from;
    while (last > start && from - last < 4096 && (ed->data[last - 1] == ' ' || ed->data[last - 1] == '\t'))
    {
        --last;
    }
    char c = last > start ? ed->data[last - 1] : 0;
    int more = c && (!ed->code.tags || last <= ed->code.next)
               && (c == '{' || c == '(' || c == '[' || (c == ':' && ed->code.language == PYTHON))
               && syntax_at(&ed->code, last - 1) != COMMENT && syntax_at(&ed->code, last - 1) != STRING_LITERAL;
    size_t end = ed->crlf ? 2 : 1;
    char* bytes = malloc(end + n + 4);
    if (!bytes)
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    memcpy(bytes, ed->crlf ? "\r\n" : "\n", end);
    memcpy(bytes + end, ed->data + start, n);
    end += n;
    if (more)
    {
        if (n && ed->data[start] == '\t')
        {
            bytes[end++] = '\t';
        }
        else
        {
            memset(bytes + end, ' ', 4);
            end += 4;
        }
    }
    change(ed, CHANGE_OTHER, from, to, bytes, end);
    free(bytes);
}

/* One replacement preserves selection and mixed line endings through undo. */
static void toggle_comment(editor* ed)
{
    const char* prefix = syntax_comment(ed->code.language);
    if (!prefix)
    {
        set_message(ed, gui_text("JSON has no comments", "JSON 不支持注释"));
        update_status(ed);
        return;
    }
    size_t from, to;
    editor_selection(ed, &from, &to);
    size_t start = line_start(ed, from), stop = line_end(ed, to > from && ed->data[to - 1] == '\n' ? to - 1 : to);
    size_t size = strlen(prefix);
    int html = ed->code.language == MARKDOWN;
    int remove = 1;
    size_t length = 0;
    char* text = NULL;
    for (int pass = 0; pass < 2; ++pass)
    {
        size_t used = 0;
        for (size_t line = start; line <= stop;)
        {
            const char* newline = memchr(ed->data + line, '\n', stop - line);
            size_t next = newline ? (size_t)(newline - ed->data + 1) : stop;
            size_t end = newline ? next - 1 : next;
            if (end > line && ed->data[end - 1] == '\r')
            {
                --end;
            }
            size_t first = leading_space(ed->data, line, end);
            int marked = end - first >= size + (html ? 3 : 0) && !memcmp(ed->data + first, prefix, size)
                         && (!html || !memcmp(ed->data + end - 3, "-->", 3));
            if (!pass)
            {
                if (!marked && (first != end || start == stop))
                {
                    remove = 0;
                }
                if (first != end || start == stop)
                {
                    length += size + 1 + (html ? 4 : 0);
                }
            }
            else
            {
                memcpy(text + used, ed->data + line, first - line);
                used += first - line;
                size_t tail = end;
                if (first < end || start == stop)
                {
                    if (remove)
                    {
                        first += size;
                        if (html)
                        {
                            tail -= 3;
                            if (tail > first && ed->data[tail - 1] == ' ')
                            {
                                --tail;
                            }
                        }
                        if (first < tail && ed->data[first] == ' ')
                        {
                            ++first;
                        }
                    }
                    else
                    {
                        memcpy(text + used, prefix, size);
                        used += size;
                        text[used++] = ' ';
                    }
                    memcpy(text + used, ed->data + first, tail - first);
                    used += tail - first;
                    if (html && !remove)
                    {
                        memcpy(text + used, " -->", 4);
                        used += 4;
                    }
                }
                memcpy(text + used, ed->data + end, next - end);
                used += next - end;
            }
            if (!newline)
            {
                break;
            }
            line = next;
        }
        if (!pass)
        {
            if (!length)
            {
                return;
            }
            if (!remove && length > EDITOR_MAX_DOCUMENT - ed->length)
            {
                refuse(ed, gui_text("Document too large", "文档太大"));
                return;
            }
            text = malloc(stop - start + (remove ? 0 : length) + 1);
            if (!text)
            {
                refuse(ed, gui_text("Out of memory", "内存不足"));
                return;
            }
        }
        else
        {
            unsigned before = ed->ui.revision;
            change(ed, CHANGE_OTHER, start, stop, text, used);
            if (before != ed->ui.revision && from != to)
            {
                ed->mark = start;
                ed->marked = 1;
            }
            free(text);
            after_change(ed);
        }
    }
}

/* Operate on complete lines, excluding a selection's final empty prefix.
 * Keep the result selected so repeated shifts still affect the same lines. */
static void shift_lines(editor* ed, size_t from, size_t to, int remove)
{
    int reverse = ed->caret < ed->mark;
    size_t start = line_start(ed, from);
    size_t end = line_end(ed, to > from && ed->data[to - 1] == '\n' ? to - 1 : to);
    size_t extra = 0;
    for (size_t i = start; !remove && i <= end;)
    {
        extra += ed->data[i] == '\t' ? 1 : 4;
        if (extra > EDITOR_MAX_DOCUMENT - ed->length)
        {
            refuse(ed, gui_text("Document too large", "文档太大"));
            return;
        }
        const char* next = memchr(ed->data + i, '\n', end - i);
        if (!next)
        {
            break;
        }
        i = next - ed->data + 1;
    }
    char* text = malloc(end - start + extra + 1);
    if (!text)
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    size_t used = 0;
    for (size_t i = start; i <= end;)
    {
        if (remove)
        {
            if (i < end && ed->data[i] == '\t')
            {
                ++i;
            }
            else
            {
                for (int j = 0; j < 4 && i < end && ed->data[i] == ' '; ++j)
                {
                    ++i;
                }
            }
        }
        else if (ed->data[i] == '\t')
        {
            text[used++] = '\t';
        }
        else
        {
            memset(text + used, ' ', 4);
            used += 4;
        }
        const char* next = memchr(ed->data + i, '\n', end - i);
        size_t n = next ? (size_t)(next - ed->data) + 1 - i : end - i;
        memcpy(text + used, ed->data + i, n);
        used += n;
        if (!next)
        {
            break;
        }
        i += n;
    }
    if (used != end - start)
    {
        unsigned revision = ed->ui.revision;
        change(ed, CHANGE_OTHER, start, end, text, used);
        if (revision != ed->ui.revision)
        {
            editor_change* step = &ed->changes[ed->change_at - 1];
            step->select_lines = reverse ? -1 : 1;
            ed->marked = 1;
            ed->mark = reverse ? start + used : start;
            ed->caret = reverse ? start : start + used;
            after_change(ed);
        }
    }
    free(text);
}

static int apply_key(editor* ed, const gui_key* key)
{
    gui_widget* scroll = ed->text;
    int command = gui_edit_command(key);
    size_t old_caret = ed->caret, old_length = ed->length;
    if (command)
    {
        return text_command(ed, command);
    }
    int extend = (key->mods & GUI_MOD_SHIFT) != 0, control = (key->mods & GUI_MOD_CTRL) != 0;
    int page = (scroll->height - 4) / line_height(ed) - 1;
    size_t from, to;
    editor_selection(ed, &from, &to);
    int selected = from != to;
    switch (key->sym)
    {
        case GUI_KEY_CHAR:
            if (control && key->utf8[0] == '/')
            {
                if (key->pressed == 1)
                {
                    toggle_comment(ed);
                }
                return 1;
            }
            if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
            {
                return 0;
            }
            replace_selection(ed, CHANGE_TYPED, key->utf8, strlen(key->utf8));
            break;
        case GUI_KEY_TAB:
            if (selected)
            {
                shift_lines(ed, from, to, extend);
            }
            return 1;
        case GUI_KEY_ENTER:
            indent(ed, from, to);
            break;
        case GUI_KEY_BACKSPACE:
            change(
                ed,
                selected ? CHANGE_OTHER : CHANGE_BACKSPACE,
                selected ? from : previous_boundary(ed, ed->caret),
                to,
                "",
                0
            );
            break;
        case GUI_KEY_DELETE:
            change(
                ed,
                selected ? CHANGE_OTHER : CHANGE_DELETE,
                from,
                selected ? to : next_boundary(ed, ed->caret),
                "",
                0
            );
            break;
        case GUI_KEY_LEFT:
        case GUI_KEY_RIGHT:
        {
            int left = key->sym == GUI_KEY_LEFT;
            size_t start = line_start(ed, ed->caret), end = line_end(ed, ed->caret);
            /* Limit shaping work on a long line, retaining context on both
             * sides of the caret and complete clusters at both edges. */
            if (end - start > 1024)
            {
                if (ed->caret - start > 512)
                {
                    start = gui_cluster_ceil(ed->data, ed->length, ed->caret - 512);
                }
                end = visible_end(ed, start, end);
            }
            size_t next;
            if (selected && !extend && (from < start || to > end))
            {
                next = left ? from : to;
            }
            else
            {
                size_t anchor = selected && !extend ? ed->mark : ed->caret;
                next = start
                       + gui_text_step(
                           ed->fonts,
                           ed->data + start,
                           end - start,
                           ed->caret - start,
                           anchor - start,
                           left ? -1 : 1
                       );
                if (next == ed->caret && (!selected || extend) && (next == start || next == end))
                {
                    int backward = start == end ? left : next == start;
                    next = backward ? previous_boundary(ed, next) : next_boundary(ed, next);
                }
            }
            move_caret(ed, next, extend);
            break;
        }
        case GUI_KEY_HOME:
            move_caret(ed, control ? 0 : row_offset(ed, row_index(ed, ed->caret)), extend);
            break;
        case GUI_KEY_END:
        {
            size_t end = control ? ed->length : row_end(ed, ed->caret);
            move_caret(ed, continuation(ed, end) ? previous_boundary(ed, end) : end, extend);
        }
        break;
        case GUI_KEY_UP:
            move_caret(ed, lines_away(ed, -1), extend);
            break;
        case GUI_KEY_DOWN:
            move_caret(ed, lines_away(ed, 1), extend);
            break;
        case GUI_KEY_PAGE_UP:
            move_caret(ed, lines_away(ed, -(page > 0 ? page : 1)), extend);
            break;
        case GUI_KEY_PAGE_DOWN:
            move_caret(ed, lines_away(ed, page > 0 ? page : 1), extend);
            break;
        default:
            return 0;
    }
    if (old_caret == ed->caret && !selected && key->sym != GUI_KEY_CHAR && key->sym != GUI_KEY_ENTER
        && old_length == ed->length)
    {
        keep_caret_visible(ed);
        return 1;
    }
    after_change(ed);
    return 1;
}

/* The byte offset under a point of the text. */
static size_t offset_under(const editor* ed, int x, int y)
{
    if (y < TEXT_PAD)
    {
        y = TEXT_PAD;
    }
    int line = (y - TEXT_PAD) / line_height(ed);
    size_t start = row_offset(ed, line);
    size_t end = row_end(ed, start);
    if (!ed->wrapped && ed->view_start > start && ed->view_start <= end)
    {
        start = ed->view_start;
    }
    return at_x(ed, start, x - TEXT_PAD - ed->gutter);
}

/* What a press of `clicks` selects at an offset: nothing, a word, a line. */
static void unit_at(const editor* ed, int clicks, size_t offset, size_t* from, size_t* to)
{
    *from = *to = offset;
    if (clicks == 2)
    {
        /* Only the line: a word never takes the line end along. */
        size_t start = line_start(ed, offset);
        gui_word_at(ed->data + start, line_end(ed, offset) - start, offset - start, from, to);
        *from += start;
        *to += start;
    }
    else if (clicks >= 3)
    {
        *from = line_start(ed, offset);
        *to = line_end(ed, offset);
        if (*to < ed->length)
        {
            *to = next_boundary(ed, *to); /* with its line end */
        }
    }
}

static void click(editor* ed, int x, int y, int clicks)
{
    gui_ui_text_reset(&ed->ui);
    unit_at(ed, clicks, offset_under(ed, x, y), &ed->press_from, &ed->press_to);
    ed->mark = ed->press_from;
    ed->caret = ed->press_to;
    ed->measured = 0;
    ed->marked = 1;
    ed->sealed = 1;
}

/* The selection from the press to here, by the unit the press chose. */
static void drag(editor* ed, int x, int y, int clicks)
{
    size_t from, to;
    size_t mark = ed->mark, caret = ed->caret;
    unit_at(ed, clicks, offset_under(ed, x, y), &from, &to);
    if (from < ed->press_from)
    {
        ed->mark = ed->press_to;
        ed->caret = from;
    }
    else
    {
        ed->mark = ed->press_from;
        ed->caret = to > ed->press_to ? to : ed->press_to;
    }
    ed->ui.dirty |= mark != ed->mark || caret != ed->caret;
    keep_caret_visible(ed);
}

static void text_click(gui_widget* scroll, int x, int y, void* user)
{
    submit(user, (struct editor_input){.operation = CLICK, .x = x, .y = y, .clicks = scroll->clicks});
}

static void text_drag(gui_widget* scroll, int x, int y, void* user)
{
    submit(user, (struct editor_input){.operation = DRAG, .x = x, .y = y, .clicks = scroll->clicks});
}

static int busy(editor* ed)
{
    if (ed->pending || ed->ui.paste_target >= 0 || ed->first_input)
    {
        set_message(ed, gui_text("File operation in progress", "正在操作文件"));
        update_status(ed);
        return 1;
    }
    return 0;
}

static void run_file(void* data)
{
    editor* ed = data;
    editor_request* r = &ed->request;
    if (r->save)
    {
        char* encoded;
        size_t length;
        r->error = gui_encode_document(r->data, r->length, EDITOR_MAX_DOCUMENT, r->encoding, &encoded, &length);
        if (!r->error)
        {
            if (encoded)
            {
                if (!r->borrowed)
                {
                    free(r->data);
                }
                r->data = encoded;
                r->length = length;
            }
            r->error = ed->io.save(ed->io.context, r->path, r->data, r->length);
        }
        return;
    }
    r->error = ed->io.load(ed->io.context, r->path, &r->data, &r->length);
    if (!r->error)
    {
        r->error = gui_decode_document(&r->data, &r->length, EDITOR_MAX_DOCUMENT, &r->encoding, r->reload);
    }
    if (!r->error)
    {
        int lf = 0, crlf = 0;
        for (size_t i = 0; i < r->length; ++i)
        {
            if (r->data[i] == '\n')
            {
                if (i && r->data[i - 1] == '\r')
                {
                    ++crlf;
                }
                else
                {
                    ++lf;
                }
            }
        }
        r->mixed = lf && crlf;
        r->crlf = crlf && !lf;
        r->index = calloc(1, sizeof(*r->index));
        if (r->index)
        {
            r->index->count = 1;
            index_splice(r->index, r->data, r->length, 0, 0, r->length);
        }
        syntax_reset(&r->code, r->path, r->data, r->length);
    }
}

static void start_save(editor* ed);
static void queue_save(editor* ed, uint64_t number);
static void close_document(editor* ed, const struct editor_input* input);

static void add_tab(editor* ed, const char* path);
static void select_tab(editor* ed, int index);
static int strip_height(const editor* ed);

static void execute(editor* ed, const struct editor_input* input)
{
    switch (input->operation)
    {
        case KEY:
            if (apply_key(ed, &input->key) < 0)
            {
                refuse(ed, gui_text("Copy failed", "复制失败"));
            }
            break;
        case EDIT:
            apply_edit(ed, &input->edit);
            break;
        case PASTE:
            if (ed->pending && !ed->request.save)
            {
                ed->edited_during_load = 1;
            }
            ed->ui.paste_target = input->target;
            if (ed->ui.clipboard.paste)
            {
                ed->ui.clipboard.paste(ed->ui.clipboard.context);
            }
            else
            {
                editor_paste_failed(ed, ENOENT);
            }
            break;
        case UNDO:
            undo(ed);
            break;
        case REDO:
            redo(ed);
            break;
        case CLICK:
            click(ed, input->x, input->y, input->clicks);
            break;
        case DRAG:
            drag(ed, input->x, input->y, input->clicks);
            break;
        case SAVE:
            queue_save(ed, input->number);
            break;
        case SWITCH_TAB:
            select_tab(ed, input->target < 0 ? (ed->tab + ed->tab_count + input->x) % ed->tab_count : input->target);
            break;
        case OPEN_TAB:
            add_tab(ed, input->edit.commit);
            break;
        case CLOSE_TAB:
        case CLOSE:
        case LOGOUT:
            close_document(ed, input);
            break;
        case CANCELLED:
            break;
    }
}

static void apply_input(editor* ed)
{
    /* A foreground save or a local clipboard can complete inside this loop. */
    if (ed->applying)
    {
        return;
    }
    ed->applying = 1;
    for (;;)
    {
        int tabs = ed->first_input
                   && (ed->first_input->operation == SWITCH_TAB || ed->first_input->operation == OPEN_TAB
                       || ed->first_input->operation == CLOSE_TAB);
        if (tabs && ed->pending)
        {
            break;
        }
        /* Without a snapshot the document itself belongs to the waiting save. */
        if (!ed->pending && ed->queued.save
            && (tabs || !ed->queued.data || !ed->first_input || ed->ui.paste_target >= 0))
        {
            start_save(ed);
            continue;
        }
        if (!ed->first_input
            || (ed->pending && !ed->path[0] && ed->first_input->operation != CLOSE
                && ed->first_input->operation != LOGOUT)
            || ed->ui.paste_target >= 0 || ed->ui.reserved || (ed->queued.save && !ed->queued.data))
        {
            break;
        }
        struct editor_input* input = ed->first_input;
        ed->first_input = input->next;
        if (!ed->first_input)
        {
            ed->last_input = NULL;
        }
        ed->input_bytes -= sizeof(*input) + input->edit.commit_length + 1;
        execute(ed, input);
        if (ed->spare)
        {
            free(input);
        }
        else
        {
            ed->spare = input;
        }
    }
    ed->applying = 0;
}

static void remember_folder(editor* ed)
{
    const char* slash = strrchr(ed->path, '/');
    if (!slash)
    {
        strcpy(ed->folder, "./");
        return;
    }
    size_t length = (size_t)(slash + 1 - ed->path);
    memcpy(ed->folder, ed->path, length);
    ed->folder[length] = 0;
}

static void path_mode(editor* ed, int save_as)
{
    ed->save_as = save_as;
    gui_set_text(ed->open_button, save_as ? gui_text("Save", "保存") : gui_text("Open", "打开"));
}

static void cancel_path(editor* ed)
{
    path_mode(ed, 0);
    gui_set_text(ed->path_entry, ed->path);
    set_message(ed, "");
    update_status(ed);
}

static void disk_prompt(editor* ed)
{
    ed->foreign = 1;
    ed->saved_at = -1;
    set_message(
        ed,
        gui_text(
            "Changed on disk. Ctrl+R Reload, Ctrl+K Keep mine",
            "磁盘文件已更改。Ctrl+R 重新载入，Ctrl+K 保留我的修改"
        )
    );
    ed->disk_prompt = !update_status(ed);
    ed->quit_shown = ed->quit_warning++;
}

int editor_is_guide(const char* path)
{
    return !strcmp(path, EDITOR_GUIDE_EN) || !strcmp(path, EDITOR_GUIDE_ZH);
}

/* Both translations use the same numbered headings. Keep the full document searchable. */
static size_t guide_start(const char* data, const char* topic)
{
    static const struct
    {
        const char *id, *heading;
    } pages[] = {
        {"files", "\n3 / "},
        {"editor", "\n17 / "},
        {"terminal", "\n4 / "},
        {"pkg", "\n5 / "},
        {"settings", "\n9 / "},
        {"clock", "\n8 / "},
        {"music", "\n8 / "},
        {"screenshot", "\n10 / "},
        {"tasks", "\n11 / "},
        {"logs", "\n11 / "},
        {"about", "\n13 / "},
        {"disks", "\n14 / "},
        {"calc", "\n15 / "},
        {"viewer", "\n16 / "},
        {"installer", "\n18 / "}
    };

    for (size_t i = 0; topic && i < sizeof(pages) / sizeof(pages[0]); ++i)
    {
        if (!strcmp(topic, pages[i].id))
        {
            const char* heading = strstr(data, pages[i].heading);
            return heading ? (size_t)(heading + 1 - data) : 0;
        }
    }
    return 0;
}

static void loaded(void* context, int start_error)
{
    editor* ed = context;
    ed->pending = 0;
    char message[sizeof(ed->message)];
    int reload = ed->request.reload;
    const char* copy = ed->request.path;
    char* data = ed->request.data;
    ed->request.data = NULL;
    size_t length = ed->request.length;
    int error = start_error ? start_error : ed->request.error;
    if (ed->queued.save)
    {
        gui_document_close(ed->request.target);
        free(data);
        free(ed->request.code.tags);
        free(ed->request.index);
        apply_input(ed);
        return;
    }
    if (ed->edited_during_load)
    {
        gui_document_close(ed->request.target);
        free(data);
        free(ed->request.code.tags);
        free(ed->request.index);
        if (reload)
        {
            disk_prompt(ed);
            apply_input(ed);
            return;
        }
        set_message(ed, gui_text("Open cancelled: document changed", "文档已修改，取消打开"));
        update_status(ed);
        apply_input(ed);
        return;
    }
    int guide = editor_is_guide(copy);
    if (guide && !error && !length)
    {
        error = EINVAL;
    }
    int missing = !guide && error == ENOENT && (!*copy || strcmp(copy, ed->path));
    if (missing)
    {
        error = 0;
        length = 0;
    }
    if (!error && length > EDITOR_MAX_DOCUMENT)
    {
        error = EFBIG;
    }
    if (!error)
    {
        char* terminated = realloc(data, length + 1);
        if (terminated)
        {
            data = terminated;
            data[length] = 0;
        }
        else
        {
            error = ENOMEM;
        }
    }
    int keep_path = reload || strcmp(ed->path_before, ed->path_entry->text);
    if (!error && !keep_path && gui_set_text(ed->path_entry, *copy ? copy : ed->folder))
    {
        error = ENOMEM;
    }
    if (!error)
    {
        /* The same decoded text can have a different on-disk representation. */
        ed->encoding = ed->request.encoding;
    }
    if (error)
    {
        gui_document_close(ed->request.target);
        free(data);
        free(ed->request.code.tags);
        free(ed->request.index);
        if (!ed->path[0])
        {
            if (!keep_path)
            {
                gui_set_text(ed->path_entry, copy);
            }
            ed->quit_after_save = 0;
            /* Keep queued document edits on the text field that received them. */
            int tab = ed->tab;
            apply_input(ed);
            if (ed->tab != tab || ed->pending || ed->path[0])
            {
                return;
            }
            gui_focus(&ed->ui, ed->path_entry);
        }
        snprintf(
            message,
            sizeof(message),
            "%s",
            guide ? gui_text(
                        "Cannot open Help. Check README.txt in the ZIP.",
                        "帮助无法打开，请查看发行包里的 README.txt。"
                    )
            : error == EFBIG
                ? gui_text("File too large. Open a file up to 10 MiB.", "文件过大，请打开不超过 10 MiB 的文本。")
            : error == EILSEQ ? gui_text(
                                    "Cannot open. Choose UTF-8, UTF-16 or GB18030 text.",
                                    "无法打开。请选择 UTF-8、UTF-16 或 GB18030 文本。"
                                )
                              : gui_text("Open failed. Check the name and access.", "打开失败。请检查名称和权限。")
        );
        set_message(ed, message);
        update_status(ed);
        apply_input(ed);
        return;
    }
    /* A shared inode reports our own write too. Keep undo and selection
     * when the reload verified the same bytes. */
    if (reload && !ed->dirty && !ed->foreign && ed->length == length && (!length || !memcmp(ed->data, data, length)))
    {
        gui_document_close(ed->target);
        ed->target = ed->request.target;
        free(data);
        free(ed->request.code.tags);
        free(ed->request.index);
        update_status(ed);
        apply_input(ed);
        return;
    }
    if (ed->path[0] && strcmp(ed->path, copy))
    {
        editor_remember(ed);
    }
    if (ed->path[0])
    {
        ed->ui.paste_target = -1;
        gui_ui_text_reset(&ed->ui);
    }
    gui_document_close(ed->target);
    ed->target = ed->request.target;
    strcpy(ed->path, copy);
    if (*copy)
    {
        remember_folder(ed);
    }
    ed->foreign = 0;
    int offset = ed->text->offset, line = 0, column = 0;
    if (reload)
    {
        line_count(ed);
        line = line_index(ed, ed->caret);
        column = column_of(ed, ed->caret);
    }
    else
    {
        path_mode(ed, 0);
    }
    if (!keep_path)
    {
        ed->path_entry->caret = ed->path_entry->length;
    }
    free(ed->data);
    ed->data = data;
    ed->length = length;
    free(ed->index);
    free(ed->code.tags);
    ed->wrap.count = ed->wrap.width = 0;
    ed->index = ed->request.index;
    ed->code = ed->request.code;
    if (missing)
    {
        ed->index = calloc(1, sizeof(*ed->index));
        if (ed->index)
        {
            ed->index->count = 1;
        }
        ed->code.language = syntax_language(copy);
    }
    ed->mixed = ed->request.mixed;
    ed->crlf = ed->request.crlf;
    ed->capacity = length + 1;
    ed->indexed = ed->measured = 0;
    ++ed->ui.revision;
    if (missing)
    {
        snprintf(message, sizeof(message), "%s", gui_text("New file", "新文件"));
    }
    else
    {
        snprintf(message, sizeof(message), gui_text("Opened %lu bytes", "已打开，%lu 字节"), (unsigned long)length);
    }
    if (reload)
    {
        line_count(ed);
        ed->caret = offset_at_column(ed, line_offset(ed, line), column);
    }
    else if (guide)
    {
        ed->caret = guide_start(data, ed->guide_topic);
        ed->guide_topic = NULL;
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Ctrl+F Find    F3 Next    Ctrl+Q Close", "Ctrl+F 查找    F3 下一处    Ctrl+Q 关闭")
        );
    }
    else
    {
        ed->caret = 0;
        for (int i = 0; *copy && i < EDITOR_RECENT; ++i)
        {
            if (!strcmp(ed->recent[i].path, copy))
            {
                size_t pos = ed->recent[i].caret;
                ed->caret = gui_cluster_floor(ed->data, length, pos > length ? length : pos);
                if (ed->caret && pair_at(ed, ed->caret - 1))
                {
                    --ed->caret;
                }
                break;
            }
        }
    }
    editor_remember(ed);
    ed->press_from = ed->press_to = ed->caret;
    ed->marked = 0;
    ed->dirty = ed->write_error = 0;
    forget_changes(ed);
    set_message(ed, reload ? "" : message);
    update_status(ed);
    if (reload)
    {
        if (ed->find.mode == GUI_FIND || ed->find.mode == GUI_REPLACE)
        {
            index_matches(ed);
        }
        keep_caret_visible(ed);
        gui_scroll_to(ed->text, offset);
        ed->ui.dirty = 1;
        apply_input(ed);
        return;
    }
    if (ed->find.mode)
    {
        ed->words->visible = 0;
        gui_find_show(&ed->find, GUI_FIND_CLOSED);
        ed->text->y = TOOLBAR + strip_height(ed);
        ed->text->height = ed->height - ed->text->y - 8 - STATUSBAR;
    }
    ed->text->offset = 0;
    keep_caret_visible(ed);
    if (guide)
    {
        gui_scroll_to(ed->text, line_index(ed, ed->caret) * line_height(ed));
    }
    const gui_widget* focused = gui_focused(&ed->ui);
    if (!keep_path || !focused || !focused->visible) /* the find bar's fields are gone */
    {
        gui_focus(&ed->ui, ed->text);
    }
    apply_input(ed);
}

static void start_load(editor* ed, const char* path, int reload)
{
    ed->request = (editor_request){.reload = reload, .encoding = reload ? ed->encoding : GUI_UTF8};
    strcpy(ed->request.path, path);
    snprintf(ed->path_before, sizeof(ed->path_before), "%s", ed->path_entry->text);
    ed->pending = 1;
    ed->refused[0] = 0;
    ed->edited_during_load = 0;
    if (!reload && ed->io.queue.submit)
    {
        if (!ed->path[0])
        {
            gui_focus(&ed->ui, ed->text);
        }
        set_message(ed, gui_text("Opening...", "正在打开…"));
        update_status(ed);
    }
    gui_io_submit(ed->io.queue, (gui_io_work){run_file, loaded, ed});
}

void editor_disk_changed(editor* ed)
{
    if (ed->dirty)
    {
        if (!ed->foreign)
        {
            disk_prompt(ed);
        }
        return;
    }
    start_load(ed, ed->path, 1);
}

void editor_open(editor* ed, const char* path)
{
    if (busy(ed))
    {
        return;
    }
    if (!*path || strlen(path) >= sizeof(ed->path))
    {
        set_message(ed, gui_text("Invalid path", "无效路径"));
        update_status(ed);
        return;
    }
    if (ed->dirty && strcmp(ed->open_armed, path))
    {
        set_message(ed, gui_text("Unsaved changes: open again to discard", "有未保存的修改：再次打开以放弃"));
        if (!update_status(ed))
        {
            strcpy(ed->open_armed, path);
            ed->quit_shown = ed->quit_warning++;
        }
        return;
    }

    start_load(ed, path, 0);
}

static void new_document(editor* ed)
{
    if (busy(ed))
    {
        return;
    }
    if (ed->dirty && !ed->new_armed)
    {
        set_message(ed, gui_text("Unsaved changes: New again to discard", "有未保存的修改：再次新建以放弃"));
        ed->new_armed = !update_status(ed);
        ed->quit_shown = ed->quit_warning++;
        return;
    }
    if (ed->new_armed && ed->quit_shown != ed->quit_warning)
    {
        return;
    }
    ed->request = (editor_request){.error = ENOENT};
    snprintf(ed->path_before, sizeof(ed->path_before), "%s", ed->path_entry->text);
    ed->edited_during_load = 0;
    ed->refused[0] = 0;
    loaded(ed, 0);
}

/* Widgets and the input queue stay with the window. Park only document state. */
struct editor_buffer
{
    char path[512], refused[160];
    gui_document* target;
    char* data;
    size_t length, capacity, caret, mark, history_bytes;
    editor_wrap wrap;
    editor_change* changes;
    int marked, change_count, change_at, saved_at, dirty, mixed, crlf, foreign, write_error, offset;
    syntax code;
    enum gui_encoding encoding;
    editor_index* index;
};

void editor_remember(editor* ed)
{
    if (!ed->path[0] || editor_is_guide(ed->path))
    {
        return;
    }
    int slot = 0;
    while (slot < EDITOR_RECENT - 1 && strcmp(ed->recent[slot].path, ed->path))
    {
        ++slot;
    }
    memmove(ed->recent + 1, ed->recent, (size_t)slot * sizeof(*ed->recent));
    strcpy(ed->recent[0].path, ed->path);
    ed->recent[0].caret = ed->caret;
}

static void park(editor* ed, struct editor_buffer* b)
{
    editor_remember(ed);
    *b = (struct editor_buffer){
        .target = ed->target,
        .data = ed->data,
        .length = ed->length,
        .capacity = ed->capacity,
        .caret = ed->caret,
        .mark = ed->mark,
        .marked = ed->marked,
        .changes = ed->changes,
        .change_count = ed->change_count,
        .change_at = ed->change_at,
        .saved_at = ed->saved_at,
        .history_bytes = ed->history_bytes,
        .dirty = ed->dirty,
        .encoding = ed->encoding,
        .mixed = ed->mixed,
        .crlf = ed->crlf,
        .foreign = ed->foreign,
        .write_error = ed->write_error,
        .code = ed->code,
        .index = ed->index,
        .offset = ed->text->offset,
        .wrap = ed->wrap
    };
    strcpy(b->path, ed->path);
    strcpy(b->refused, ed->refused);
}

static void release_buffer(struct editor_buffer* b)
{
    if (!b)
    {
        return;
    }
    for (int i = 0; i < b->change_count; ++i)
    {
        free(b->changes[i].removed);
        free(b->changes[i].inserted);
    }
    gui_document_close(b->target);
    free(b->changes);
    free(b->code.tags);
    free(b->index);
    free(b->wrap.breaks);
    free(b->data);
    free(b);
}

static int strip_height(const editor* ed)
{
    return ed->tab_count > 1 && !ed->find.mode ? OK_THEME_STATUS_HEIGHT : 0;
}

static void select_tab(editor* ed, int index)
{
    if (index < 0 || index >= ed->tab_count || index == ed->tab)
    {
        return;
    }
    struct editor_buffer* b = ed->buffers[index];
    if (!b)
    {
        return;
    }
    struct editor_buffer next = *b;
    gui_ui_pointer_cancel(&ed->ui);
    gui_ui_text_reset(&ed->ui);
    ++ed->ui.text_field;
    if (ed->find.mode)
    {
        ed->words->visible = 0;
        gui_find_show(&ed->find, GUI_FIND_CLOSED);
    }
    park(ed, b);
    ed->buffers[ed->tab] = b;
    ed->buffers[index] = NULL;
    ed->tab = index;
    ed->target = next.target;
    ed->data = next.data;
    ed->length = next.length;
    ed->capacity = next.capacity;
    ed->press_from = ed->press_to = ed->caret = next.caret;
    ed->mark = next.mark;
    ed->marked = next.marked;
    ed->changes = next.changes;
    ed->change_count = next.change_count;
    ed->change_at = next.change_at;
    ed->saved_at = next.saved_at;
    ed->history_bytes = next.history_bytes;
    ed->dirty = next.dirty;
    ed->encoding = next.encoding;
    ed->mixed = next.mixed;
    ed->crlf = next.crlf;
    ed->foreign = next.foreign;
    ed->write_error = next.write_error;
    ed->code = next.code;
    ed->wrap = next.wrap;
    ed->index = next.index;
    ed->sealed = 1;
    ed->measured = 0;
    ++ed->ui.revision;
    strcpy(ed->path, next.path);
    strcpy(ed->refused, next.refused);
    if (ed->path[0])
    {
        remember_folder(ed);
    }
    cancel_path(ed);
    ed->path_entry->caret = ed->path_entry->length;
    gui_focus(&ed->ui, ed->text);
    ed->text->y = TOOLBAR + strip_height(ed);
    ed->text->height = ed->height - ed->text->y - 8 - STATUSBAR;
    keep_caret_visible(ed);
    if (ed->wrap.width == next.wrap.width)
    {
        gui_scroll_to(ed->text, next.offset);
    }
    if (ed->foreign)
    {
        disk_prompt(ed);
    }
    else if (ed->refused[0])
    {
        set_message(ed, ed->refused);
        update_status(ed);
    }
    ed->ui.dirty = 1;
}

static void add_tab(editor* ed, const char* path)
{
    if (*path)
    {
        for (int i = 0; i < ed->tab_count; ++i)
        {
            if (!strcmp(i == ed->tab ? ed->path : ed->buffers[i]->path, path))
            {
                select_tab(ed, i);
                gui_focus(&ed->ui, ed->text);
                return;
            }
        }
        if (!ed->path[0] && !ed->length && !ed->dirty && !ed->change_count && !ed->refused[0])
        {
            start_load(ed, path, 0);
            return;
        }
    }
    if (ed->tab_count == EDITOR_TABS)
    {
        set_message(ed, gui_text("Close a tab first", "请先关闭一个标签页"));
        update_status(ed);
        return;
    }
    struct editor_buffer* b = calloc(1, sizeof(*b));
    if (!b || !(b->changes = calloc(EDITOR_MAX_CHANGES, sizeof(*ed->changes))) || !(b->data = calloc(1, 1))
        || !(b->index = calloc(1, sizeof(*b->index))))
    {
        release_buffer(b);
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    b->capacity = b->index->count = 1;
    ed->buffers[ed->tab_count++] = b;
    select_tab(ed, ed->tab_count - 1);
    if (*path)
    {
        start_load(ed, path, 0);
    }
}

void editor_open_tab(editor* ed, const char* path)
{
    if (strlen(path) >= sizeof(ed->path))
    {
        set_message(ed, gui_text("Invalid path", "无效路径"));
        update_status(ed);
        return;
    }
    submit(ed, (struct editor_input){.operation = OPEN_TAB, .edit = {.commit = path, .commit_length = strlen(path)}});
}

static void drop_tab(editor* ed)
{
    int old = ed->tab;
    select_tab(ed, old ? old - 1 : 1);
    release_buffer(ed->buffers[old]);
    --ed->tab_count;
    memmove(ed->buffers + old, ed->buffers + old + 1, (size_t)(ed->tab_count - old) * sizeof(*ed->buffers));
    ed->buffers[ed->tab_count] = NULL;
    if (ed->tab > old)
    {
        --ed->tab;
    }
    ed->text->y = TOOLBAR + strip_height(ed);
    ed->text->height = ed->height - ed->text->y - 8 - STATUSBAR;
    gui_scroll_to(ed->text, ed->text->offset);
}

static int unsaved_tab(const editor* ed)
{
    for (int i = 0; i < ed->tab_count; ++i)
    {
        const struct editor_buffer* b = ed->buffers[i];
        if (b && (b->dirty || b->refused[0] || b->write_error))
        {
            return i;
        }
    }
    return -1;
}

static void saved(void* context, int start_error)
{
    editor* ed = context;
    ed->pending = 0;
    int error = start_error ? start_error : ed->request.error;
    if (ed->request.data != ed->data)
    {
        free(ed->request.data);
    }
    ed->request.data = NULL;
    char message[sizeof(ed->message)];
    if (ed->request.save_as)
    {
        if (error == EEXIST && !ed->request.confirmed && !strcmp(ed->request.path, ed->path_entry->text))
        {
            ed->quit_after_save = 0;
            set_message(ed, gui_text("File exists. Enter replaces it, Esc cancels", "文件已存在。回车替换，Esc 取消"));
            ed->replacement = ed->request.target;
            ed->replace_revision = ed->ui.revision;
            ed->replace_armed = !update_status(ed);
            ed->quit_shown = ed->quit_warning++;
            apply_input(ed);
            return;
        }
        if (!error)
        {
            gui_document_close(ed->target);
            ed->target = ed->request.target;
            strcpy(ed->path, ed->request.path);
            if (ed->code.language != syntax_language(ed->path))
            {
                syntax_reset(&ed->code, ed->path, ed->data, ed->length);
            }
            remember_folder(ed);
            path_mode(ed, 0);
            gui_set_text(ed->path_entry, ed->path);
            gui_focus(&ed->ui, ed->text);
        }
        else
        {
            gui_document_close(ed->request.target);
        }
    }
    if (error == 0)
    {
        ed->foreign = 0;
        ed->saved_at = ed->saving_at;
        ed->dirty = ed->saved_at != ed->change_at;
    }
    else if (!ed->request.save_as)
    {
        /* A regular save may have replaced the document before directory sync failed. */
        if (error == ESTALE || error == EEXIST)
        {
            ed->foreign = 1;
        }
        ed->saved_at = -1;
        ed->dirty = 1;
    }
    if (ed->request.number != ed->requested)
    {
        update_status(ed);
        apply_input(ed);
        return;
    }
    ed->write_error = error;
    if (!error && ed->refused[0])
    {
        snprintf(message, sizeof(message), "%s", ed->refused);
    }
    else if (!error)
    {
        if (ed->quit_after_save && !ed->dirty && !ed->first_input && ed->ui.paste_target < 0 && unsaved_tab(ed) < 0)
        {
            ed->quit = 1;
        }
        snprintf(
            message,
            sizeof(message),
            ed->dirty
                ? gui_text("New edits still need saving. %lu bytes written.", "已写入 %lu 字节。最新修改仍需保存。")
                : gui_text("Saved. %lu bytes", "已保存，共 %lu 字节"),
            (unsigned long)ed->request.length
        );
    }
    else if (error == EMLINK || error == ENOTRECOVERABLE)
    {
        snprintf(
            message,
            sizeof(message),
            "%s",
            error == EMLINK
                ? gui_text("Hard links: cannot save safely. Use Save As.", "硬链接文件无法安全保存，请另存为。")
                : gui_text(
                      "Write failed. Keep .okedit-backup-*, use Save As.",
                      "写入失败。请保留 .okedit-backup-* 并另存为。"
                  )
        );
    }
    else if (error == ESTALE || error == EEXIST)
    {
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Save conflict. Use Ctrl+Shift+S for a copy.", "文件已更改，请按 Ctrl+Shift+S 另存一份。")
        );
    }
    else if (error == EFBIG)
    {
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Save failed. Encoded file exceeds 10 MiB.", "保存失败。编码后文件超过 10 MiB。")
        );
    }
    else
    {
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Save failed. Check space or use Save As.", "保存失败。请检查空间或另存为。")
        );
    }
    ed->quit_after_save = 0;
    set_message(ed, message);
    update_status(ed);
    apply_input(ed);
}

static void start_save(editor* ed)
{
    ed->request = ed->queued;
    ed->queued = (editor_request){0};
    ed->saving_at = ed->queued_at;
    ed->pending = 1;
    gui_io_queue queue = ed->io.queue;
    if (!ed->request.data)
    {
        ed->request.borrowed = 1;
        ed->request.data = ed->data;
        queue.submit = NULL;
    }
    gui_io_submit(queue, (gui_io_work){run_file, saved, ed});
}

static void queue_save(editor* ed, uint64_t number)
{
    ed->sealed = 1;
    if (!ed->path[0] && !ed->save_as)
    {
        ed->write_error = ENOENT;
        refuse(ed, gui_text("Open a document before saving", "请先打开文档"));
        return;
    }
    /* Coalesce requests at the keystroke, never at completion. */
    free(ed->queued.data);
    ed->queued = (editor_request){
        .save = 1,
        .encoding = ed->encoding,
        .number = number,
        .length = ed->length,
        .data = copy_bytes(ed->data, ed->length)
    };
    if (ed->save_as)
    {
        ed->queued.save_as = 1;
        strcpy(ed->queued.path, ed->path_entry->text);
        if (ed->replace_armed && ed->replace_revision == ed->ui.revision)
        {
            ed->queued.confirmed = 1;
            ed->queued.target = ed->replacement;
            ed->replacement = NULL;
        }
    }
    else
    {
        strcpy(ed->queued.path, ed->path);
    }
    ed->queued_at = ed->change_at;
    if (ed->io.queue.submit)
    {
        set_message(ed, gui_text("Saving...", "正在保存…"));
        update_status(ed);
    }
}

static void save_as(editor* ed)
{
    if (busy(ed))
    {
        return;
    }
    if (gui_set_text(ed->path_entry, ed->folder))
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    path_mode(ed, 1);
    ed->path_entry->caret = ed->path_entry->length;
    gui_focus(&ed->ui, ed->path_entry);
    set_message(ed, gui_text("Save as: enter a name or Esc to cancel", "另存为：输入文件名，Esc 取消"));
    update_status(ed);
}

void editor_save(editor* ed)
{
    if (ed->save_as && ed->path[0] && gui_focused(&ed->ui) == ed->text && !ed->pending)
    {
        cancel_path(ed);
    }
    if (ed->foreign && !ed->save_as)
    {
        /* Pin the new destination and use the normal Save As confirmation. */
        if (busy(ed))
        {
            return;
        }
        if (gui_set_text(ed->path_entry, ed->path))
        {
            refuse(ed, gui_text("Out of memory", "内存不足"));
            return;
        }
        path_mode(ed, 1);
        gui_focus(&ed->ui, ed->path_entry);
    }
    if (ed->save_as)
    {
        if (busy(ed))
        {
            return;
        }
        size_t length = ed->path_entry->length;
        if (!length || length >= sizeof(ed->path) || ed->path_entry->text[length - 1] == '/')
        {
            set_message(ed, gui_text("Invalid path", "无效路径"));
            update_status(ed);
            return;
        }
        if (ed->replace_armed && ed->quit_shown != ed->quit_warning)
        {
            return;
        }
    }
    else if (!ed->path[0] && !ed->pending)
    {
        save_as(ed);
        return;
    }
    submit(ed, (struct editor_input){.operation = SAVE, .number = ++ed->requested});
}

int editor_saving(const editor* ed)
{
    if ((ed->pending && ed->request.save) || ed->queued.save)
    {
        return 1;
    }
    for (const struct editor_input* input = ed->first_input; input; input = input->next)
    {
        if (input->operation == SAVE)
        {
            return 1;
        }
    }
    return 0;
}

static void close_document(editor* ed, const struct editor_input* input)
{
    if (editor_saving(ed))
    {
        wait_to_close(ed, input->operation);
        return;
    }
    /* Logging out asks like closing does: what was typed since the last save
     * is not the session's to discard while there is a window to ask in. */
    ed->quit_after_save = 0;
    unsigned confirmed = (unsigned)input->number;
    int tab = input->operation == CLOSE_TAB;
    if (ed->quit_armed && ed->closing_tab != tab)
    {
        ed->quit_armed = 0;
    }
    ed->closing_tab = tab;
    if (!ed->first_input
        && ((!ed->dirty && !ed->refused[0] && !ed->write_error)
            || (ed->quit_armed && confirmed && confirmed == ed->quit_warning)))
    {
        int other = unsaved_tab(ed);
        if (tab && ed->tab_count > 1)
        {
            drop_tab(ed);
            return;
        }
        if (other < 0)
        {
            ed->quit = 1;
            return;
        }
        /* Show each unsaved document before accepting its own confirmation. */
        if (ed->quit_armed)
        {
            if (ed->tab < other)
            {
                --other;
            }
            drop_tab(ed);
        }
        select_tab(ed, other);
    }
    if (!ed->quit_armed)
    {
        set_message(
            ed,
            tab ? gui_text("Unsaved changes. Ctrl+W again discards this tab", "未保存更改。再按 Ctrl+W 放弃此标签页")
            : ed->refused[0]
                ? gui_text("Input refused. Esc stays, Ctrl+Q discards", "输入被拒绝。Esc 保留，Ctrl+Q 放弃")
                : gui_text("Unsaved changes: Ctrl+Q again to discard", "有未保存的修改：再按 Ctrl+Q 放弃")
        );
        if (!update_status(ed)) /* only a question that is on the screen is answered */
        {
            ed->quit_shown = ed->quit_warning++;
            ed->quit_armed = 1;
        }
    }
}

void editor_request_quit(editor* ed)
{
    submit(ed, (struct editor_input){.operation = CLOSE});
}

void editor_logout(editor* ed)
{
    submit(ed, (struct editor_input){.operation = LOGOUT});
}

static void show_find(editor* ed, enum gui_find_mode mode)
{
    gui_find* bar = &ed->find;
    if (mode && ((ed->pending && !ed->request.save) || ed->first_input || ed->ui.paste_target >= 0))
    {
        busy(ed);
        return;
    }
    ed->sealed = 1;
    ed->text->y = TOOLBAR
                  + (mode                ? bar->height
                     : ed->tab_count > 1 ? OK_THEME_STATUS_HEIGHT
                                         : 0)
                  + (mode == GUI_REPLACE ? 34 : 0);
    ed->text->height = ed->height - ed->text->y - 8 - STATUSBAR;
    ed->words->visible = mode == GUI_FIND || mode == GUI_REPLACE;
    gui_find_show(bar, mode);
    if (!mode)
    {
        gui_focus(&ed->ui, ed->text);
    }
    keep_caret_visible(ed);
}

static void go_to(editor* ed)
{
    const char* number = ed->find.query->text;
    int line = 0, total = line_count(ed);
    while (*number >= '0' && *number <= '9' && line <= total)
    {
        line = line * 10 + (*number++ - '0');
    }
    if (*number || line < 1 || line > total)
    {
        char range[80];
        snprintf(range, sizeof(range), gui_text("Enter a line from 1 to %d", "请输入 1 到 %d 之间的行号"), total);
        set_message(ed, range);
        update_status(ed);
        gui_focus(&ed->ui, ed->find.query);
        return;
    }
    move_caret(ed, line_offset(ed, line - 1), 0);
    set_message(ed, "");
    update_status(ed);
    show_find(ed, GUI_FIND_CLOSED);
}

/* Build the changed span once. No partial replacement or per-hit splicing. */
static void replace_matches(editor* ed, int all)
{
    gui_find* bar = &ed->find;
    size_t n = all ? bar->count : 1;
    size_t first = all ? 0 : bar->current;
    size_t from = bar->offsets[first], width = bar->pattern.length;
    size_t to = bar->offsets[first + n - 1] + width;
    size_t insert = bar->extra->length;
    if (insert > width && insert - width > (EDITOR_MAX_DOCUMENT - ed->length) / n)
    {
        refuse(ed, gui_text("Document too large", "文档太大"));
        return;
    }
    size_t length = to - from - width * n + insert * n;
    char* bytes = malloc(length + 1);
    if (!bytes)
    {
        refuse(ed, gui_text("Out of memory", "内存不足"));
        return;
    }
    size_t start = from, used = 0;
    for (size_t i = first; i < first + n; ++i)
    {
        size_t at = bar->offsets[i];
        memcpy(bytes + used, ed->data + start, at - start);
        used += at - start;
        memcpy(bytes + used, bar->extra->text, insert);
        used += insert;
        start = at + width;
    }
    bytes[used] = 0;
    change(ed, CHANGE_OTHER, from, to, bytes, used);
    free(bytes);
    after_change(ed);
}

/* The caret can leave the current match by a click. */
static int on_match(const editor* ed)
{
    const gui_find* bar = &ed->find;
    size_t from, to;
    editor_selection(ed, &from, &to);
    return bar->count && from == bar->offsets[bar->current] && to == from + bar->pattern.length;
}

static void find_action(void* user, enum gui_find_action action)
{
    editor* ed = user;
    gui_find* bar = &ed->find;
    if (action == GUI_FIND_CLOSE)
    {
        show_find(ed, GUI_FIND_CLOSED);
        return;
    }
    if (action == GUI_FIND_UPDATE)
    {
        index_matches(ed);
    }
    if (ed->first_input || ed->ui.paste_target >= 0 || (ed->queued.save && !ed->queued.data))
    {
        busy(ed);
        return;
    }
    if (action == GUI_FIND_GO)
    {
        go_to(ed);
        return;
    }
    if (action == GUI_FIND_UPDATE)
    {
        if (!bar->count)
        {
            move_caret(ed, ed->caret, 0);
            keep_caret_visible(ed);
        }
    }
    else if (action == GUI_FIND_ONE || action == GUI_FIND_ALL)
    {
        if (!bar->count)
        {
            return;
        }
        if (action == GUI_FIND_ONE && !on_match(ed))
        {
            index_matches(ed); /* show what the next press replaces */
        }
        else
        {
            replace_matches(ed, action == GUI_FIND_ALL);
        }
        if (action == GUI_FIND_ALL)
        {
            return;
        }
    }
    else
    {
        int moved = !on_match(ed);
        if (moved)
        {
            index_matches(ed); /* the first match from the caret on */
        }
        if (!moved || action == GUI_FIND_PREVIOUS)
        {
            gui_find_step(bar, action == GUI_FIND_PREVIOUS ? -1 : 1);
        }
    }
    if (bar->count)
    {
        ed->mark = bar->offsets[bar->current];
        ed->marked = ed->sealed = 1;
        ed->caret = ed->mark + bar->pattern.length;
        keep_caret_visible(ed);
    }
    gui_find_count(bar);
    ed->ui.dirty = 1;
}

static void toggle_words(gui_widget* widget, int index, void* user)
{
    (void)index;
    widget->primary = !widget->primary;
    widget->ui->dirty = 1;
    find_action(user, GUI_FIND_UPDATE);
}

static void toggle_view(editor* ed, int wrap)
{
    if (wrap)
    {
        ed->wrapped = !ed->wrapped;
        keep_caret_visible(ed);
        update_status(ed);
    }
    else
    {
        ed->dark = !ed->dark;
        ed->text->ink = ed->dark || ed->ui.dark;
    }
    ed->ui.dirty = 1;
}

static void menu_action(gui_widget* widget, int index, void* user)
{
    (void)widget;
    editor* ed = user;
    if (index == 0)
    {
        editor_save(ed);
    }
    else if (index == 1)
    {
        if (!ed->open_armed[0] || ed->quit_shown == ed->quit_warning)
        {
            editor_open(ed, ed->path);
        }
    }
    else if (index == 5)
    {
        save_as(ed);
    }
    else if (index == 6)
    {
        new_document(ed);
    }
    else if (index == 7 || index == 8)
    {
        toggle_view(ed, index == 7);
    }
    else if (index == 9)
    {
        editor_request_quit(ed);
    }
    else
    {
        show_find(ed, index == 2 ? GUI_FIND : index == 3 ? GUI_REPLACE : GUI_LINE);
    }
}

static void open_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    editor* ed = user;
    if (ed->save_as)
    {
        editor_save(ed);
    }
    else if (ed->path_entry->length)
    {
        editor_open_tab(ed, ed->path_entry->text);
    }
}

int editor_init(editor* ed, gui_fontset* fonts, gui_chrome* chrome, const editor_io* io, int width, int height)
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
    ed->menu_button = gui_button(&ed->ui, left, TOP, 64, 26, gui_text("File", "文件"), NULL, ed);
    ed->path_entry = gui_entry(&ed->ui, left + 64 + 8, TOP, right - 64 - 8 - (left + 64 + 8), 26, "", open_action, ed);
    ed->open_button = gui_button(&ed->ui, right - 64, TOP, 64, 26, gui_text("Open", "打开"), open_action, ed);
    ed->text = gui_scroll(&ed->ui, left, TOOLBAR, right - left, height - TOOLBAR - 8 - STATUSBAR, draw_text, ed);
    /* The status text lives in a hidden label and is drawn in the status bar. */
    ed->status = gui_label(&ed->ui, left, height - STATUSBAR, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!ed->menu_button || !ed->path_entry || !ed->open_button || !ed->text || !ed->status)
    {
        return -1;
    }
    ed->menu = gui_menu(&ed->ui, ed->menu_button, menu_action, ed);
    if (!ed->menu || gui_list_add(ed->menu, gui_text("Save        Ctrl+S", "保存        Ctrl+S"))
        || gui_list_add(ed->menu, gui_text("Reload", "重新载入"))
        || gui_list_add(ed->menu, gui_text("Find        Ctrl+F", "查找        Ctrl+F"))
        || gui_list_add(ed->menu, gui_text("Replace     Ctrl+H", "替换        Ctrl+H"))
        || gui_list_add(ed->menu, gui_text("Go to line  Ctrl+G", "转到行      Ctrl+G"))
        || gui_list_add(ed->menu, gui_text("Save As  Ctrl+Shift+S", "另存为  Ctrl+Shift+S"))
        || gui_list_add(ed->menu, gui_text("New         Ctrl+N", "新建        Ctrl+N"))
        || gui_list_add(ed->menu, gui_text("Soft wrap    Alt+Z", "自动换行    Alt+Z"))
        || gui_list_add(ed->menu, gui_text("Dark paper   Alt+D", "深色背景    Alt+D"))
        || gui_list_add(ed->menu, gui_text("Quit        Ctrl+Q", "退出        Ctrl+Q"))
        || gui_find_init(&ed->find, &ed->ui, left, TOOLBAR, right - left, GUI_REPLACE, find_action, ed))
    {
        return -1;
    }
    gui_find* bar = &ed->find;
    /* Keep the count intact where possible. Compact bars put controls below the field. */
    int space = 64;
    if (bar->previous->y == bar->query->y)
    {
        bar->query->width -= space;
    }
    else if (bar->previous->x - left < space)
    {
        space = bar->previous->x - left;
        bar->count_label->width -= 64 - space;
        if (bar->count_label->width < 0)
        {
            bar->count_label->width = 0;
        }
        bar->count_label->x += 64 - space;
    }
    bar->previous->x -= space;
    bar->next->x -= space;
    bar->match_case->x -= space;
    ed->words = gui_button(
        &ed->ui,
        bar->match_case->x + 48,
        bar->match_case->y,
        56,
        26,
        gui_text("Word", "全词"),
        toggle_words,
        ed
    );
    if (!ed->words)
    {
        return -1;
    }
    ed->words->visible = 0;
    ed->status->visible = 0;
    ed->text->content_key = text_key;
    ed->text->content_click = text_click;
    ed->text->content_drag = text_drag;
    ed->text->content_paste = text_paste;
    ed->text->content_text_state = text_state;
    ed->text->content_text_edit = text_edit;
    ed->changes = calloc(EDITOR_MAX_CHANGES, sizeof(*ed->changes));
    ed->spare = malloc(sizeof(struct editor_input) + 1);
    if (!ed->changes || !ed->spare || reserve(ed, 64))
    {
        return -1;
    }
    ed->data[0] = 0;
    ed->index = calloc(1, sizeof(*ed->index));
    if (ed->index)
    {
        ed->index->count = 1;
    }
    ed->gutter = 28;
    ed->tab_count = 1;
    update_status(ed);
    gui_focus(&ed->ui, ed->text);
    return 0;
}

void editor_free(editor* ed)
{
    for (int i = 0; i < ed->tab_count; ++i)
    {
        release_buffer(ed->buffers[i]);
    }
    gui_document_close(ed->replacement);
    gui_document_close(ed->target);
    gui_find_free(&ed->find);
    gui_ui_free(&ed->ui);
    if (ed->changes)
    {
        forget_changes(ed);
    }
    free(ed->changes);
    ed->changes = NULL;
    free(ed->queued.data);
    free(ed->wrap.breaks);
    free(ed->spare);
    ed->spare = NULL;
    while (ed->first_input)
    {
        struct editor_input* input = ed->first_input;
        ed->first_input = input->next;
        free(input);
    }
    free(ed->index);
    free(ed->code.tags);
    free(ed->data);
    ed->data = NULL;
}

void editor_focus(editor* ed, int focused)
{
    if (!focused)
    {
        ed->sealed = 1;
    }
    if (!focused && ed->ui.menu_open >= 0)
    {
        gui_menu_toggle(&ed->ui, ed->menu);
    }
}

static const char* recent_name(void* context, int row)
{
    editor* ed = context;
    const char* path = ed->recent[row].path;
    const char* base = strrchr(path, '/');
    return base ? base + 1 : path;
}

static void recent_key(editor* ed, const gui_key* key)
{
    int count = 0;
    while (count < EDITOR_RECENT && ed->recent[count].path[0])
    {
        ++count;
    }
    int at = ed->recent_selected;
    int digit = key->sym == GUI_KEY_CHAR && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT)) ? key->utf8[0] - '1' : -1;
    int numbered = digit >= 0 && digit < count;
    if (key->pressed == 1 && (key->sym == GUI_KEY_ESCAPE || key->sym == GUI_KEY_ENTER || numbered))
    {
        ed->recent_open = 0;
        ed->ui.dirty = 1;
        gui_ui_text_reset(&ed->ui);
        if (count && key->sym != GUI_KEY_ESCAPE)
        {
            editor_open_tab(ed, ed->recent[numbered ? digit : at].path);
        }
        return;
    }
    if (!count)
    {
        return;
    }
    int match = gui_prefix_key(&ed->ui.prefix, key, at, count, recent_name, ed);
    switch (key->sym)
    {
        case GUI_KEY_TAB:
            at = (at + (key->mods & GUI_MOD_SHIFT ? count - 1 : 1)) % count;
            break;
        case GUI_KEY_UP:
        case GUI_KEY_LEFT:
            at--;
            break;
        case GUI_KEY_DOWN:
        case GUI_KEY_RIGHT:
            at++;
            break;
        case GUI_KEY_HOME:
        case GUI_KEY_PAGE_UP:
            at = 0;
            break;
        case GUI_KEY_END:
        case GUI_KEY_PAGE_DOWN:
            at = count - 1;
            break;
        default:
            if (match < 0)
            {
                return;
            }
            at = match;
    }
    ed->recent_selected = at < 0 ? 0 : at >= count ? count - 1 : at;
    ed->ui.dirty = 1;
}

void editor_key(editor* ed, const gui_key* key)
{
    if (ed->ui.reserved)
    {
        return;
    }
    if (!key->pressed)
    {
        return;
    }
    if (ed->recent_open)
    {
        recent_key(ed, key);
        return;
    }
    if (key->pressed == 1 && ed->ui.menu_open < 0 && key->sym == GUI_KEY_TAB
        && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT)) && gui_focused(&ed->ui) == ed->text && ed->marked
        && ed->caret != ed->mark)
    {
        text_key(ed->text, key, ed);
        return;
    }
    if (key->pressed == 1 && ed->ui.menu_open < 0 && key->sym == GUI_KEY_TAB && (key->mods & GUI_MOD_CTRL))
    {
        submit(
            ed,
            (struct editor_input){.operation = SWITCH_TAB, .target = -1, .x = key->mods & GUI_MOD_SHIFT ? -1 : 1}
        );
        return;
    }
    if (key->sym == GUI_KEY_ESCAPE && key->pressed == 1 && ed->ui.menu_open < 0 && !ed->pending
        && (ed->save_as || ed->new_armed))
    {
        cancel_path(ed);
        gui_focus(&ed->ui, ed->text);
        return;
    }
    if (key->sym == GUI_KEY_ESCAPE && key->pressed == 1
        && (ed->quit_after_save || ed->quit_armed || ed->first_input || ed->refused[0]))
    {
        for (struct editor_input* op = ed->first_input; op; op = op->next)
        {
            if (op->operation == CLOSE || op->operation == LOGOUT || op->operation == CLOSE_TAB)
            {
                op->operation = CANCELLED;
            }
        }
        ed->quit_after_save = ed->forcible = 0;
        ed->refused[0] = 0;
        set_message(ed, editor_saving(ed) ? gui_text("Saving...", "正在保存…") : "");
        update_status(ed);
        return;
    }
    if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR && ed->ui.menu_open < 0)
    {
        switch (key->utf8[0])
        {
            case 't':
            case 'T':
                editor_open_tab(ed, "");
                return;
            case 'e':
            case 'E':
                ed->recent_selected = 0;
                ed->ui.prefix.text[0] = 0;
                gui_ui_text_reset(&ed->ui);
                ed->recent_open = ed->ui.dirty = 1;
                return;
            case 'w':
            case 'W':
                submit(ed, (struct editor_input){.operation = CLOSE_TAB, .number = ed->quit_shown});
                return;
            case 'r':
            case 'R':
                if (ed->disk_prompt && ed->quit_shown == ed->quit_warning && !waiting(ed))
                {
                    ed->disk_prompt = 0;
                    start_load(ed, ed->path, 1);
                }
                return;
            case 'k':
            case 'K':
                if (ed->disk_prompt)
                {
                    set_message(ed, "");
                    update_status(ed);
                }
                return;
            case 'f':
            case 'F':
                show_find(ed, GUI_FIND);
                return;
            case 'h':
            case 'H':
                show_find(ed, GUI_REPLACE);
                return;
            case 'g':
            case 'G':
                show_find(ed, GUI_LINE);
                return;
            case 'n':
            case 'N':
                new_document(ed);
                return;
            case 's':
            case 'S':
                if (key->mods & GUI_MOD_SHIFT)
                {
                    save_as(ed);
                    return;
                }
                editor_save(ed);
                return;
            case 'q':
            case 'Q':
                if (ed->forcible && waiting(ed) && (key->mods & GUI_MOD_SHIFT))
                {
                    ed->force_quit = ed->quit = 1;
                    return;
                }
                submit(ed, (struct editor_input){.operation = CLOSE, .number = ed->quit_shown});
                return;
            case 'o':
            case 'O':
                if (ed->save_as)
                {
                    if (busy(ed))
                    {
                        return;
                    }
                    path_mode(ed, 0);
                    set_message(ed, "");
                    update_status(ed);
                }
                gui_focus(&ed->ui, ed->path_entry);
                return;
            default:
                break;
        }
    }
    if (!ed->find.mode && key->sym == GUI_KEY_F3 && key->pressed == 1 && ed->ui.menu_open < 0)
    {
        size_t from, to;
        editor_selection(ed, &from, &to);
        show_find(ed, GUI_FIND);
        if (!(key->mods & GUI_MOD_SHIFT) && (from != ed->mark || to != ed->caret))
        {
            return;
        }
    }
    if (key->pressed == 1 && ed->ui.menu_open < 0 && (key->mods & ~GUI_MOD_CAPS) == GUI_MOD_ALT
        && key->sym == GUI_KEY_CHAR && strchr("zZdD", key->utf8[0]) && key->utf8[0])
    {
        toggle_view(ed, key->utf8[0] == 'z' || key->utf8[0] == 'Z');
        return;
    }
    if (key->pressed == 1 && ed->words->visible && ed->ui.menu_open < 0 && (key->mods & GUI_MOD_ALT)
        && key->sym == GUI_KEY_CHAR && (key->utf8[0] == 'w' || key->utf8[0] == 'W'))
    {
        toggle_words(ed->words, 0, ed);
        return;
    }
    if (gui_find_key(&ed->find, key))
    {
        return;
    }
    if (ed->find.mode && ed->ui.menu_open < 0 && key->pressed == 1)
    {
        int command = gui_edit_command(key);
        if (command == GUI_EDIT_UNDO || command == GUI_EDIT_REDO)
        {
            if (command == GUI_EDIT_UNDO)
            {
                editor_undo(ed);
            }
            else
            {
                editor_redo(ed);
            }
            return;
        }
    }
    if (key->pressed == 1 && key->sym == GUI_KEY_F10)
    {
        gui_menu_toggle(&ed->ui, ed->menu);
        return;
    }
    gui_widget* focused = gui_focused(&ed->ui);
    if (key->pressed == 1 && ed->ui.menu_open < 0 && focused && focused->kind == GUI_ENTRY
        && gui_edit_command(key) == GUI_EDIT_PASTE)
    {
        submit(ed, (struct editor_input){.operation = PASTE, .target = ed->ui.focus});
        return;
    }
    if (ed->ui.menu_open < 0 && focused && focused->kind == GUI_ENTRY && (ed->first_input || ed->ui.paste_target >= 0)
        && (gui_edit_command(key) == GUI_EDIT_COPY || gui_edit_command(key) == GUI_EDIT_CUT))
    {
        busy(ed); /* a paste asked for before must not get this text */
        return;
    }
    if (gui_ui_key(&ed->ui, key) < 0)
    {
        set_message(ed, gui_text("Copy failed", "复制失败"));
        update_status(ed);
    }
    gui_find_sync(&ed->find);
}

/* A matching bracket can be on a distant line. A horizontally clipped
 * line can change which glyphs overhang the line box. */
static int extended_damage(const editor* ed)
{
    return (ed->view_start && ed->data[ed->view_start - 1] != '\n')
           || (ed->caret && strchr("()[]{}", ed->data[ed->caret - 1]))
           || (ed->caret < ed->length && strchr("()[]{}", ed->data[ed->caret]));
}

/* Reflow, scrolling and commands can also change the scrollbar or chrome. */
void editor_key_damage(editor* ed, const gui_key* key, gui_damage* damage)
{
    if (!key->pressed || key->sym == GUI_KEY_MODIFIER || key->sym == GUI_KEY_NONE)
    {
        return;
    }
    int was_dirty = ed->dirty;
    int local = !ed->recent_open && !ed->save_as && !ed->new_armed && !ed->find.mode && gui_focused(&ed->ui) == ed->text
                && ed->ui.menu_open < 0 && !(key->mods & GUI_MOD_CTRL) && key->sym != GUI_KEY_F10
                && key->sym != GUI_KEY_TAB;
    const int w = ed->width, h = ed->height, offset = ed->text->offset, extent = ed->text->content_height;
    char status[224];
    snprintf(status, sizeof(status), "%s", ed->status->text);
    int arrow =
        key->sym == GUI_KEY_UP || key->sym == GUI_KEY_DOWN || key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_RIGHT;
    int moving = local && arrow && !ed->wrapped && !key->mods && !ed->marked && !ed->ui.preedit.length
                 && !ed->first_input && !ed->pending && !extended_damage(ed);
    const size_t before = ed->caret;
    int pending = ed->ui.dirty;
    ed->ui.dirty = 0;
    editor_key(ed, key);
    int changed = ed->ui.dirty;
    ed->ui.dirty |= pending;
    if (!changed)
    {
        return;
    }
    if (!local || (ed->tab_count > 1 && was_dirty != ed->dirty) || ed->find.mode || ed->text->offset != offset
        || ed->text->content_height != extent)
    {
        gui_damage_add(damage, w, h, (gui_rect){0, 0, w, h});
        return;
    }
    const gui_widget* view = ed->text;
    gui_rect body = {view->x + 2, view->y + 2, view->width - 10, view->height - 4};
    /* Moving the caret changes the highlight and number on the old
     * and new lines. Other edits can reflow the view. */
    if (moving && !ed->marked && !extended_damage(ed))
    {
        int first = line_index(ed, before < ed->caret ? before : ed->caret);
        int last = line_index(ed, before < ed->caret ? ed->caret : before);
        int top = body.y + TEXT_PAD + first * line_height(ed) - offset;
        int bottom = body.y + TEXT_PAD + (last + 1) * line_height(ed) - offset + 2;
        if (top < body.y)
        {
            top = body.y;
        }
        if (bottom > body.y + body.height)
        {
            bottom = body.y + body.height;
        }
        body.y = top;
        body.height = bottom - top;
    }
    gui_damage_add(damage, w, h, body);
    if (strcmp(status, ed->status->text))
    {
        gui_damage_add(damage, w, h, (gui_rect){0, h - STATUSBAR, w, STATUSBAR});
    }
}

void editor_pointer_button(editor* ed, int x, int y, unsigned button, int pressed)
{
    if (pressed && ed->recent_open)
    {
        ed->recent_open = 0;
        ed->ui.dirty = 1;
        int i = (y - TOOLBAR) / OK_THEME_STATUS_HEIGHT - 1;
        if (i >= 0 && i < EDITOR_RECENT && ed->recent[i].path[0])
        {
            editor_open_tab(ed, ed->recent[i].path);
        }
        return;
    }
    if (pressed && !ed->ui.reserved && ed->ui.menu_open < 0 && y >= TOOLBAR && y < TOOLBAR + strip_height(ed))
    {
        int w = ed->text->width / ed->tab_count;
        if (w > 0 && x >= ed->text->x)
        {
            int i = (x - ed->text->x) / w;
            if (i < ed->tab_count)
            {
                submit(ed, (struct editor_input){.operation = SWITCH_TAB, .target = i});
                if (button == 0x112u)
                {
                    submit(ed, (struct editor_input){.operation = CLOSE_TAB});
                }
            }
        }
        return;
    }
    if (button == 0x110u && pressed && gui_chrome_hit(ed->width, x, y) == GUI_CHROME_CLOSE)
    {
        editor_request_quit(ed); /* as Ctrl+Q: unsaved changes ask first */
        return;
    }
    gui_ui_pointer_button(&ed->ui, x, y, button, pressed);
}

void editor_pointer_motion(editor* ed, int x, int y)
{
    gui_ui_pointer_motion(&ed->ui, x, y);
}

void editor_paste(editor* ed, const char* text, size_t length)
{
    gui_ui_paste(&ed->ui, text, length);
    gui_find_sync(&ed->find);
    apply_input(ed);
}

int editor_text_state(editor* ed, gui_text_state* out)
{
    return !ed->recent_open && gui_ui_text_state(&ed->ui, out);
}

void editor_text_edit(editor* ed, const gui_text_edit* edit)
{
    if (ed->recent_open)
    {
        return;
    }
    gui_ui_text_edit(&ed->ui, edit);
    gui_find_sync(&ed->find);
}

void editor_paste_failed(editor* ed, int error)
{
    char message[sizeof(ed->message)];
    ed->ui.paste_target = -1;
    if (error == ENOENT)
    {
        snprintf(message, sizeof(message), "%s", gui_text("Nothing to paste", "没有可粘贴的内容"));
    }
    else if (error == EFBIG)
    {
        snprintf(
            message,
            sizeof(message),
            gui_text("Paste failed: more than %u KiB", "粘贴失败：超过 %u KiB"),
            GUI_PASTE_LIMIT / 1024
        );
    }
    else if (error == ETIMEDOUT)
    {
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Paste failed: the other program did not answer", "粘贴失败：对方程序没有回应")
        );
    }
    else
    {
        snprintf(
            message,
            sizeof(message),
            "%s",
            gui_text("Paste failed. Copy the text again.", "粘贴失败。请重新复制文本。")
        );
    }
    refuse(ed, message);
    apply_input(ed);
}

void editor_wheel(editor* ed, int x, int y, int steps)
{
    gui_ui_wheel(&ed->ui, x, y, steps);
}

unsigned editor_drawn_warning(const editor* ed, const gui_canvas* canvas)
{
    if (ed->quit_warning == ed->quit_shown || !ed->chrome || !ed->chrome->status)
    {
        return ed->quit_shown;
    }
    /* The line ending and modified flag follow the instruction. */
    int width = gui_text_width(ed->chrome->status, ed->message, strlen(ed->message));
    return gui_status_complete(canvas, width) ? ed->quit_warning : ed->quit_shown;
}

void editor_draw(editor* ed, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, ed->width, ed->height, GUI_CANVAS_BG);
    gui_fontset* small = ed->chrome && ed->chrome->status ? ed->chrome->status : ed->fonts;
    if (strip_height(ed))
    {
        int w = ed->text->width / ed->tab_count;
        for (int i = 0; i < ed->tab_count; ++i)
        {
            int x = ed->text->x + i * w;
            const struct editor_buffer* b = ed->buffers[i];
            const char* path = b ? b->path : ed->path;
            const char* slash = strrchr(path, '/');
            char label[530];
            snprintf(
                label,
                sizeof(label),
                "%s%s",
                (b ? b->dirty : ed->dirty) ? "* " : "",
                slash   ? slash + 1
                : *path ? path
                        : gui_text("Untitled", "未命名")
            );
            gui_fill(canvas, x, TOOLBAR, w - 1, OK_THEME_STATUS_HEIGHT, b ? OK_THEME_AGED : OK_THEME_PAPER_HI);
            if (!b)
            {
                gui_fill(canvas, x, TOOLBAR, w, 3, OK_THEME_CINNABAR);
            }
            gui_canvas_clip(canvas, x + 4, TOOLBAR, w - 8, OK_THEME_STATUS_HEIGHT);
            gui_draw_text(canvas, small, x + 5, TOOLBAR + 17, label, strlen(label), GUI_TEXT);
            gui_canvas_unclip(canvas);
        }
    }
    gui_ui_draw(&ed->ui, canvas);
    if (ed->recent_open)
    {
        for (int i = -1; i < EDITOR_RECENT && (i < 0 || ed->recent[i].path[0]); ++i)
        {
            int y = TOOLBAR + (i + 1) * OK_THEME_STATUS_HEIGHT;
            char label[530];
            if (i < 0)
            {
                strcpy(
                    label,
                    ed->recent[0].path[0] ? gui_text("Recent files   1–6   Esc", "最近文件   1–6   Esc")
                                          : gui_text(
                                                "No recent files. Esc, then Ctrl+O to open.",
                                                "暂无最近文件。按 Esc 后用 Ctrl+O 打开文件。"
                                            )
                );
            }
            else
            {
                snprintf(label, sizeof(label), "%d  %s", i + 1, ed->recent[i].path);
            }
            gui_fill(
                canvas,
                ed->text->x,
                y,
                ed->text->width,
                OK_THEME_STATUS_HEIGHT,
                i == ed->recent_selected ? OK_THEME_INK
                : i < 0                  ? OK_THEME_AGED
                                         : OK_THEME_PAPER_HI
            );
            gui_canvas_clip(canvas, ed->text->x, y, ed->text->width, OK_THEME_STATUS_HEIGHT);
            gui_draw_text(
                canvas,
                small,
                ed->text->x + 8,
                y + 17,
                label,
                strlen(label),
                i == ed->recent_selected ? OK_THEME_PAPER : GUI_TEXT
            );
            gui_canvas_unclip(canvas);
        }
    }
    gui_chrome_status(ed->chrome, canvas, ed->width, ed->height, ed->status->text);
    if (ed->chrome)
    {
        const char* slash = strrchr(ed->path, '/');
        gui_chrome_draw(ed->chrome, canvas, ed->width, ed->height, slash ? slash + 1 : ed->path);
    }
}
