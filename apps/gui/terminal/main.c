/*
 * wlterm: the desktop terminal (WT3.3), a Wayland client on okgui.
 *
 *   wlterm [--cols N] [--rows N] [--font-size PX] [--font-dir DIR] [-- PROGRAM [ARGS...]]
 *
 * Opens a PTY pair (/dev/ptmx), starts PROGRAM (default /bin/sh, the musl
 * BusyBox shell) as a session leader with the slave as its controlling
 * terminal and the window's size in TIOCSWINSZ, feeds the master's output
 * through the VT model (vt.c) and draws the grid (view.c). Keys go to the
 * master in xterm encoding; Shift+PageUp/PageDown and the wheel scroll the
 * scrollback. Ctrl+Shift+F or right click searches it. The mouse selects text (double click: a word, triple: a
 * line), Ctrl+Shift+C copies it and Ctrl+Shift+V pastes, bracketed when the
 * program asked for that (Ctrl+Insert and Shift+Insert do the same).
 * The terminal exits with status 0 when the program's side of the PTY
 * closes.
 *
 * Markers (scripts/test_desktop_apps.py and the hosted reference renderer,
 * tests/desktop/reference.c, replay them):
 *   OK_TERM ready cols=C rows=R font=PX cell=WxH window=WxH pid=P program=PATH pty=PATH title=HEX
 *   OK_TERM pty offset=O hex=...          every chunk read from the master
 *   OK_TERM find=...                     the search controls in the following frame
 *   OK_TERM frame=N consumed=B view=V cursor=X,Y focus=F select=L,C-L,C|- digest=0x...
 *                                         a presented frame, the bytes and the selection it shows
 *   OK_TERM preedit=HEX|- caret=B,E     what an input method composes at the cursor, before the
 *                                         first frame that shows it
 *   OK_TERM row=R text=HEX wide=C,C|-     rows that changed in that frame
 *   OK_TERM key=sent                     a key sent to the master
 *   OK_TERM commit bytes=N                an input method's text accepted for the program
 *   OK_TERM private=0|1                   Ctrl+Shift+P: keys never go to an input method
 *   OK_TERM copy bytes=N fnv=0x... result=E
 *   OK_TERM paste bytes=N sent=N bracketed=B | paste error=E
 *   OK_TERM child=exited status=S
 *   OK_TERM fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "gui.h"
#include "search.h"
#include "select.h"
#include "view.h"
#include "vt.h"

#ifdef OK_GUI_NATIVE
#include <ok/uapi/window.h>
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>

/* Bytes waiting for a program that does not read its terminal: a paste and
 * some typing; more is refused. */
#define QUEUE_LIMIT (2u * GUI_PASTE_LIMIT)

struct terminal
{
    gui_window* window;
    gui_chrome chrome;
    gui_fontset* mono;
    vt term;
    term_view view;
    term_search search;
    char drawn_find[2 * GUI_ENTRY_LIMIT + 2 * sizeof(gui_preedit) + 256];
    term_picture picture;
    unsigned long long requested_bytes;
    int master;
    pid_t child; /* 0 before it starts, -1 once it has been reaped */
    int child_status, finished;
    int leaving; /* the user confirmed closing: polls left for the program to end */
    /* The kernel ends a field when its program hides the line or gives the
     * terminal away. Converted text goes to that field or nowhere. */
    int windows;
    uint64_t bound, pending_field;
    int hidden;        /* the last request for a field was refused */
    int private_input; /* the user keeps the input method out */
    unsigned warning, drawn_warning, shown_warning;
    int asking, drawn_language;
    int scrollback, font_size;
    term_select select;
    /* output for the PTY that it has not taken yet */
    char* queue;
    size_t queue_length, queue_done, queue_capacity;
    int queue_watched;
    const char* default_title; /* the registry's name for "terminal" */
    /* the frame being presented: what draw() showed */
    unsigned long long drawn_bytes;
    int drawn_view, drawn_x, drawn_y, drawn_focus;
    term_select drawn_select;
    gui_preedit preedit, drawn_preedit, reported_preedit;
    unsigned text_field;
    char pending_commit[256]; /* what the kernel takes at once */
    int retry_ms;
    size_t pending_length, before_commit, reserved;
    char (*drawn_rows)[VT_ROW_BYTES];
    char* row_report;
    size_t row_report_length;
    int failed;
};

/* The timer that waits for a program runs every 50 ms. */
#define LEAVE_POLLS 40
/* Reads of the output a program left behind, 2 KiB each. */
#define LAST_READS 256

static int child_pipe[2] = {-1, -1};

static int fail(const char* step)
{
    gui_message("OK_TERM fail=%s errno=%d\n", step, errno);
    return 1;
}

/* The title bar's document part: the program's own title, if it set one. */
static const char* document_of(const struct terminal* terminal)
{
    return terminal->private_input   ? gui_text("Private input", "私密输入")
           : terminal->term.title[0] ? terminal->term.title
                                     : NULL;
}

/* The native frame outside the canvas, or the name in the task list. */
static void name_window(struct terminal* terminal)
{
#ifdef OK_GUI_SERVER_FRAME
    gui_window_set_document(terminal->window, terminal->chrome.name, document_of(terminal));
#else
    gui_window_set_title(terminal->window, terminal->term.title[0] ? terminal->term.title : terminal->default_title);
#endif
}

static void append_report(struct terminal* terminal, const char* line)
{
    size_t length = strlen(line);
    char* next = realloc(terminal->row_report, terminal->row_report_length + length + 1);
    if (!next)
    {
        return;
    }
    memcpy(next + terminal->row_report_length, line, length + 1);
    terminal->row_report = next;
    terminal->row_report_length += length;
}

static void draw(void* user, gui_canvas* canvas)
{
    struct terminal* terminal = user;
    term_view_draw(
        &terminal->view,
        &terminal->term,
        terminal->scrollback,
        &terminal->select,
        canvas,
        document_of(terminal)
    );
    term_search_draw(&terminal->search, &terminal->view, canvas);
    terminal->drawn_warning = 0;
    terminal->drawn_language = 0;
    if (terminal->asking)
    {
        const char* message = gui_text(TERM_CLOSE_WARNING_EN, TERM_CLOSE_WARNING_ZH);
        gui_chrome_status(&terminal->chrome, canvas, canvas->width, canvas->height, message);
        terminal->drawn_language = 1 + gui_names_locale();
        /* A clipped instruction cannot authorize hanging up the program. */
        if (gui_text_width(terminal->chrome.status, message, strlen(message)) + 24 + 2 * OK_THEME_BORDER_WINDOW
            <= canvas->width)
        {
            terminal->drawn_warning = terminal->warning;
        }
    }
    if (!gui_reporting())
    {
        return;
    }
    terminal->drawn_find[0] = 0;
    if (terminal->search.bar.mode)
    {
        const gui_ui* ui = &terminal->search.ui;
        const gui_find* bar = &terminal->search.bar;
        const gui_widget* q = bar->query;
        char query[2 * GUI_ENTRY_LIMIT + 1], preedit[2 * sizeof(gui_preedit) + 1];
        gui_hex(query, q->text, q->length);
        gui_hex(preedit, ui->preedit.text, ui->preedit.length);
        int pressed = -1;
        for (int i = 0; i < ui->count; ++i)
        {
            if (ui->widgets[i].pressed)
            {
                pressed = i;
            }
        }
        snprintf(
            terminal->drawn_find,
            sizeof(terminal->drawn_find),
            "%d %d %d %d %lu %lu %d %d %lu %d %d %s %s",
            gui_names_locale(),
            ui->focus,
            pressed,
            bar->pattern.exact,
            (unsigned long)q->caret,
            (unsigned long)q->mark,
            q->marked,
            q->scroll_x,
            (unsigned long)bar->current,
            ui->preedit.begin,
            ui->preedit.end,
            *preedit ? preedit : "-",
            *query ? query : "-"
        );
    }
    terminal->drawn_select = terminal->select;
    terminal->drawn_preedit = terminal->preedit;
    terminal->drawn_focus = terminal->chrome.focused;
    terminal->drawn_bytes = terminal->term.bytes;
    terminal->drawn_view = terminal->scrollback;
    terminal->drawn_x = terminal->term.x;
    terminal->drawn_y = terminal->term.y;
    for (int row = 0; row < terminal->term.rows; ++row)
    {
        char text[VT_ROW_BYTES], hex[2 * VT_ROW_BYTES + 1], line[2 * VT_ROW_BYTES + 256];
        int wide[VT_MAX_COLS], wide_count;
        size_t length =
            vt_row_text(&terminal->term, terminal->scrollback, row, text, sizeof(text), wide, VT_MAX_COLS, &wide_count);
        if (!strcmp(text, terminal->drawn_rows[row]))
        {
            continue;
        }
        memcpy(terminal->drawn_rows[row], text, length + 1);
        gui_hex(hex, text, length);
        int used = snprintf(line, sizeof(line), "OK_TERM row=%d text=%s wide=", row, hex);
        if (!wide_count)
        {
            used += snprintf(line + used, sizeof(line) - (size_t)used, "-");
        }
        for (int index = 0; index < wide_count && used < (int)sizeof(line) - 16; ++index)
        {
            used += snprintf(line + used, sizeof(line) - (size_t)used, "%s%d", index ? "," : "", wide[index]);
        }
        snprintf(line + used, sizeof(line) - (size_t)used, "\n");
        append_report(terminal, line);
    }
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct terminal* terminal = user;
    terminal->shown_warning = terminal->drawn_warning;
    if (!gui_reporting())
    {
        return;
    }
    char select[96] = "-";
    if (!term_select_empty(&terminal->drawn_select))
    {
        snprintf(
            select,
            sizeof(select),
            "%lld,%d-%lld,%d",
            terminal->drawn_select.from.line,
            terminal->drawn_select.from.col,
            terminal->drawn_select.to.line,
            terminal->drawn_select.to.col
        );
    }
    const gui_preedit* preedit = &terminal->drawn_preedit;
    if (memcmp(preedit, &terminal->reported_preedit, sizeof(*preedit)))
    {
        char hex[2 * sizeof(preedit->text) + 1];
        gui_hex(hex, preedit->text, preedit->length);
        gui_report("OK_TERM preedit=%s caret=%d,%d\n", preedit->length ? hex : "-", preedit->begin, preedit->end);
        terminal->reported_preedit = *preedit;
    }
    if (terminal->drawn_find[0])
    {
        gui_report("OK_TERM find=%s\n", terminal->drawn_find);
    }
    gui_report(
        "OK_TERM frame=%u consumed=%llu view=%d cursor=%d,%d focus=%d select=%s digest=0x%08x warning=%d\n",
        frame,
        terminal->drawn_bytes,
        terminal->drawn_view,
        terminal->drawn_x,
        terminal->drawn_y,
        terminal->drawn_focus,
        select,
        digest,
        terminal->drawn_language
    );
    if (terminal->row_report_length)
    {
        /* One write per row line. */
        char* line = terminal->row_report;
        while (*line)
        {
            char* end = strchr(line, '\n');
            char saved = end[1];
            end[1] = 0;
            gui_report("%s", line);
            end[1] = saved;
            line = end + 1;
        }
        terminal->row_report_length = 0;
        terminal->row_report[0] = 0;
    }
}

/* Only the native backend can bind text to the program that reads. */
static int accepts_text(const struct terminal* t)
{
#ifdef OK_GUI_NATIVE
    return t->master >= 0 && !t->scrollback && !t->private_input;
#else
    (void)t;
    return 0;
#endif
}

/* Zero, or -1 with errno: EAGAIN when it does not fit yet, ENXIO when the
 * program it was meant for no longer reads. */
static int write_converted(struct terminal* t)
{
#ifdef OK_GUI_NATIVE
    struct ok_window_pty_text record = {
        .size = sizeof(record),
        .master_fd = t->master,
        .length = (uint32_t)t->pending_length,
        .field = t->pending_field
    };
    memcpy(record.text, t->pending_commit, t->pending_length);
    return ioctl(t->windows, OK_WINDOW_IOC_WRITE_PTY_TEXT, &record);
#else
    (void)t;
    errno = ENOTTY;
    return -1;
#endif
}

static void reset_field(struct terminal* terminal);

/* Writes what the PTY takes and watches it for the rest. The window never
 * waits: a program that does not read must not stop its output, the drawing
 * or the clipboard. */
static int flush_queue(struct terminal* t)
{
    int error = 0;
    while (t->queue_done < t->queue_length || t->pending_length)
    {
        if (t->pending_length && !t->before_commit)
        {
            if (!write_converted(t))
            {
                t->pending_length = 0;
                continue;
            }
            if (errno == EINTR)
            {
                continue;
            }
            if (errno == EAGAIN)
            {
                break;
            }
            /* Never as plain bytes, and never to a later field. */
            error = errno;
            t->pending_length = 0;
            if (t->pending_field == t->bound)
            {
                reset_field(t);
            }
            gui_message("OK_TERM write error=%d\n", error);
            continue;
        }
        size_t size = t->pending_length ? t->before_commit : t->queue_length - t->queue_done;
        ssize_t n = write(t->master, t->queue + t->queue_done, size);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0 && errno == EAGAIN)
        {
            break;
        }
        if (n <= 0 || (size_t)n > size)
        {
            error = n < 0 ? errno : EIO;
            if (t->pending_length)
            {
                reset_field(t);
            }
            t->queue_done = t->queue_length;
            gui_message("OK_TERM write error=%d\n", error);
            continue;
        }
        t->queue_done += n;
        if (t->pending_length)
        {
            t->before_commit -= n;
        }
    }
    /* Room for one byte wakes POLLOUT, but a conversion needs all of its own. */
    int converted = t->pending_length && !t->before_commit;
    if (converted || t->retry_ms)
    {
        t->retry_ms = !converted ? 0 : t->retry_ms ? t->retry_ms < 640 ? 2 * t->retry_ms : 640 : 10;
        gui_window_set_timer(t->window, t->retry_ms);
    }
    int waiting = !converted && t->queue_done < t->queue_length;
    if (!converted && !waiting)
    {
        t->queue_done = t->queue_length = 0;
    }
    if (waiting != t->queue_watched)
    {
        gui_window_unwatch(t->window, t->master);
        if (gui_window_watch(t->window, t->master, (short)(waiting ? POLLIN | POLLOUT : POLLIN)))
        {
            return -1;
        }
        t->queue_watched = waiting;
    }
    if (error)
    {
        errno = error;
        return -1;
    }
    return 0;
}

static int send_bytes(struct terminal* terminal, const char* data, size_t length)
{
    if (terminal->master < 0)
    {
        return -1;
    }
    if (terminal->queue_done)
    {
        memmove(terminal->queue, terminal->queue + terminal->queue_done, terminal->queue_length - terminal->queue_done);
        terminal->queue_length -= terminal->queue_done;
        terminal->queue_done = 0;
    }
    if (length > QUEUE_LIMIT || terminal->queue_length + length > QUEUE_LIMIT)
    {
        return -1;
    }
    if (terminal->queue_length + length > terminal->queue_capacity)
    {
        size_t grown = terminal->queue_length + length + 256;
        char* next = realloc(terminal->queue, grown);
        if (!next)
        {
            return -1;
        }
        terminal->queue = next;
        terminal->queue_capacity = grown;
    }
    memcpy(terminal->queue + terminal->queue_length, data, length);
    terminal->queue_length += length;
    return flush_queue(terminal);
}

static void refresh(struct terminal* terminal)
{
    gui_damage changed = {0};
    term_view_damage(
        &terminal->view,
        &terminal->term,
        terminal->scrollback,
        &terminal->select,
        &terminal->picture,
        &changed
    );
    if (changed.count)
    {
        terminal->requested_bytes = terminal->term.bytes;
        gui_window_damage(terminal->window, &changed);
    }
    else if (terminal->requested_bytes != terminal->term.bytes)
    {
        gui_report("OK_TERM unchanged=%llu drawn=%llu\n", terminal->term.bytes, terminal->requested_bytes);
    }
}

static void reset_field(struct terminal* terminal)
{
    ++terminal->text_field;
    terminal->pending_length = terminal->reserved = 0;
    if (terminal->preedit.length)
    {
        terminal->preedit = (gui_preedit){0};
        refresh(terminal);
    }
}

static void scroll_view(struct terminal* terminal, int view)
{
    if (view > terminal->term.history_count)
    {
        view = terminal->term.history_count;
    }
    if (view < 0)
    {
        view = 0;
    }
    if (view != terminal->scrollback)
    {
        reset_field(terminal);
        if (terminal->search.bar.mode)
        {
            terminal->picture.valid = 0;
        }
        terminal->scrollback = view;
        refresh(terminal);
    }
}

static void copy_selection(struct terminal* terminal)
{
    size_t length;
    char* text = term_select_text(&terminal->select, &terminal->term, &length);
    if (!text)
    {
        return;
    }
    int error = gui_window_copy(terminal->window, text, length) ? errno : 0;
    gui_operation_error("OK_TERM", "copy", error);
    gui_report("OK_TERM copy bytes=%lu fnv=0x%08x result=%d\n", (unsigned long)length, gui_fnv1a(text, length), error);
    free(text);
}

static void search_changed(struct terminal* t)
{
    gui_find_sync(&t->search.bar);
    if (t->search.ui.dirty)
    {
        t->picture.valid = 0;
        gui_window_redraw(t->window);
    }
}

static void open_search(struct terminal* t)
{
    if (t->search.ui.reserved)
    {
        return;
    }
    reset_field(t);
    gui_find_show(&t->search.bar, GUI_FIND);
    search_changed(t);
}

static void paste(void* user, const char* text, size_t length, int error)
{
    struct terminal* terminal = user;
    if (terminal->search.bar.mode)
    {
        if (error)
        {
            terminal->search.ui.paste_target = -1;
        }
        else
        {
            gui_ui_paste(&terminal->search.ui, text, length);
        }
        search_changed(terminal);
        return;
    }
    if (error)
    {
        gui_message("OK_TERM paste error=%d\n", error);
        return;
    }
    size_t sent;
    int bracketed = terminal->term.bracketed_paste;
    char* bytes = term_paste_bytes(text, length, bracketed, &sent);
    scroll_view(terminal, 0);
    if (!bytes || send_bytes(terminal, bytes, sent))
    {
        gui_message("OK_TERM paste error=%d\n", bytes ? EAGAIN : ENOMEM);
    }
    else
    {
        gui_report(
            "OK_TERM paste bytes=%lu sent=%lu bracketed=%d\n",
            (unsigned long)length,
            (unsigned long)sent,
            bracketed
        );
    }
    free(bytes);
}

/* The cursor is where an input method composes; the program's screen is not
 * told to it. */
static int text_state(void* user, gui_text_state* out)
{
    struct terminal* terminal = user;
    const term_view* view = &terminal->view;
    if (terminal->search.bar.mode)
    {
        *out = (gui_text_state){0};
        return gui_ui_text_state(&terminal->search.ui, out);
    }
    if (!accepts_text(terminal))
    {
        return 0;
    }
    int col = terminal->term.x < view->cols ? terminal->term.x : view->cols - 1;
    out->x = GUI_CONTENT_X + TERM_PAD + col * view->cell_width;
    out->y = TERM_HEADER + TERM_PAD + terminal->term.y * view->cell_height;
    out->width = view->cell_width;
    out->height = view->cell_height;
    out->terminal = 1;
    out->field = terminal->text_field;
    return 1;
}

#ifdef OK_GUI_NATIVE
/* Refused while the program reads a hidden line: its keys stay direct. */
static uint64_t begin_field(void* user, int windows, uint32_t window)
{
    struct terminal* t = user;
    struct ok_window_pty_field record = {.size = sizeof(record), .window = window, .master_fd = t->master};
    int result = ioctl(windows, OK_WINDOW_IOC_BEGIN_PTY_FIELD, &record);
    t->hidden = result && errno == ENXIO;
    t->windows = windows;
    t->bound = result ? 0 : record.field;
    return t->bound;
}

/* A line end in a conversion would press Enter in the program. */
static int plain_text(const char* text, size_t length)
{
    for (size_t i = 0; i < length; ++i)
    {
        if ((unsigned char)text[i] < 0x20 || text[i] == 0x7f)
        {
            return 0;
        }
    }
    return 1;
}

static int reserve_commit(void* user, const gui_text_edit* edit)
{
    struct terminal* t = user;
    if (!t->bound || t->reserved)
    {
        return 0;
    }
    if (!edit->commit_length)
    {
        return 1; /* its key, if the program gets it, waits behind a conversion */
    }
    if (t->pending_length || edit->commit_length > sizeof(t->pending_commit)
        || !plain_text(edit->commit, edit->commit_length))
    {
        return 0;
    }
    t->reserved = edit->commit_length;
    return 1;
}

static void cancel_commit(void* user)
{
    ((struct terminal*)user)->reserved = 0;
}

static const gui_text_recipient field = {begin_field, reserve_commit, cancel_commit};
#endif

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct terminal* t = user;
    if (t->search.bar.mode)
    {
        gui_ui_text_edit(&t->search.ui, edit);
        search_changed(t);
        return;
    }
    if (edit->commit_length)
    {
        if (!edit->prepared || t->reserved != edit->commit_length || t->pending_length)
        {
            return;
        }
        memcpy(t->pending_commit, edit->commit, t->reserved);
        t->pending_length = t->reserved;
        t->reserved = 0;
        t->before_commit = t->queue_length - t->queue_done;
        t->pending_field = t->bound;
        if (flush_queue(t))
        {
            return;
        }
        gui_report("OK_TERM commit bytes=%lu\n", (unsigned long)edit->commit_length);
    }
    gui_preedit_set(&t->preedit, edit);
    refresh(t);
    if (edit->applied)
    {
        *edit->applied = 1;
    }
}

/* Ctrl+Shift+P: a password on a remote host, or one drawn as stars, looks
 * like any other text here. The user keeps the input method out of it. */
static int private_key(struct terminal* terminal, const gui_key* key)
{
#ifdef OK_GUI_NATIVE
    unsigned mods = key->mods & (GUI_MOD_SHIFT | GUI_MOD_CTRL | GUI_MOD_ALT);
    if (key->sym != GUI_KEY_CHAR || mods != (GUI_MOD_SHIFT | GUI_MOD_CTRL)
        || (key->utf8[0] != 'p' && key->utf8[0] != 'P'))
    {
        return 0;
    }
    if (key->pressed == 1)
    {
        terminal->private_input = !terminal->private_input;
        reset_field(terminal);
        name_window(terminal);
        gui_window_redraw(terminal->window);
        gui_report("OK_TERM private=%d\n", terminal->private_input);
    }
    return 1;
#else
    (void)terminal, (void)key;
    return 0;
#endif
}

/* Ctrl+Shift+C and V (Ctrl+C belongs to the program), Ctrl+Insert, Shift+Insert. */
static int clipboard_key(struct terminal* terminal, const gui_key* key)
{
    unsigned mods = key->mods & (GUI_MOD_SHIFT | GUI_MOD_CTRL | GUI_MOD_ALT);
    char letter = key->sym == GUI_KEY_CHAR && mods == (GUI_MOD_SHIFT | GUI_MOD_CTRL) ? key->utf8[0] : 0;
    int insert = key->sym == GUI_KEY_INSERT;
    if (letter == 'c' || letter == 'C' || (insert && mods == GUI_MOD_CTRL))
    {
        copy_selection(terminal);
    }
    else if (letter == 'v' || letter == 'V' || (insert && mods == GUI_MOD_SHIFT))
    {
        gui_window_paste(terminal->window);
    }
    else
    {
        return 0;
    }
    return 1;
}

static void close_request(void* user)
{
    struct terminal* terminal = user;
    if (terminal->child > 0 && !terminal->asking)
    {
        terminal->asking = 1;
        if (!++terminal->warning)
        {
            ++terminal->warning;
        }
        terminal->shown_warning = 0;
        gui_window_redraw(terminal->window);
    }
}

static void hangup(struct terminal* terminal);

/* Background programs may keep the terminal's other side open, and a program
 * may ignore the signal: neither keeps the window. */
static void leave(struct terminal* terminal)
{
    if (terminal->child > 0)
    {
        kill(terminal->child, SIGHUP);
    }
    terminal->leaving = LEAVE_POLLS;
    if (terminal->master >= 0)
    {
        hangup(terminal);
    }
}

static int confirm_close(struct terminal* terminal, const gui_key* key)
{
    const unsigned mods = key->mods & (GUI_MOD_SHIFT | GUI_MOD_CTRL | GUI_MOD_ALT);
    const int quit = key->sym == GUI_KEY_CHAR && mods == (GUI_MOD_SHIFT | GUI_MOD_CTRL)
                     && (key->utf8[0] == 'q' || key->utf8[0] == 'Q');
    if (!terminal->asking)
    {
        if (quit && key->pressed == 1)
        {
            close_request(terminal);
        }
        return quit;
    }
    if (key->pressed != 1 || key->sym == GUI_KEY_MODIFIER)
    {
        return 1;
    }
    if (quit)
    {
        if (terminal->shown_warning != terminal->warning)
        {
            return 1;
        }
        leave(terminal);
    }
    terminal->asking = 0;
    gui_window_redraw(terminal->window);
    return quit || key->sym == GUI_KEY_ESCAPE;
}

static void key(void* user, const gui_key* key_event)
{
    struct terminal* terminal = user;
    if (!key_event->pressed || confirm_close(terminal, key_event))
    {
        return;
    }
    if (key_event->sym == GUI_KEY_CHAR
        && (key_event->mods & (GUI_MOD_CTRL | GUI_MOD_SHIFT | GUI_MOD_ALT)) == (GUI_MOD_CTRL | GUI_MOD_SHIFT)
        && (key_event->utf8[0] == 'f' || key_event->utf8[0] == 'F'))
    {
        if (key_event->pressed == 1)
        {
            open_search(terminal);
        }
        return;
    }
    if (terminal->search.bar.mode)
    {
        gui_key edit = *key_event;
        if ((edit.mods & (GUI_MOD_CTRL | GUI_MOD_SHIFT)) == (GUI_MOD_CTRL | GUI_MOD_SHIFT) && edit.sym == GUI_KEY_CHAR)
        {
            if (edit.utf8[0] == 'C' || edit.utf8[0] == 'c')
            {
                copy_selection(terminal);
                return;
            }
            if (edit.utf8[0] == 'V' || edit.utf8[0] == 'v')
            {
                edit.mods &= ~GUI_MOD_SHIFT;
            }
        }
        if (!gui_find_key(&terminal->search.bar, &edit))
        {
            gui_ui_key(&terminal->search.ui, &edit);
        }
        search_changed(terminal);
        return;
    }
    if ((key_event->mods & GUI_MOD_SHIFT) && (key_event->sym == GUI_KEY_PAGE_UP || key_event->sym == GUI_KEY_PAGE_DOWN))
    {
        int step = terminal->term.rows / 2;
        scroll_view(terminal, terminal->scrollback + (key_event->sym == GUI_KEY_PAGE_UP ? step : -step));
        return;
    }
    if (clipboard_key(terminal, key_event) || private_key(terminal, key_event))
    {
        return;
    }
    char bytes[16];
    size_t length = vt_key_bytes(key_event, terminal->term.app_cursor, bytes);
    if (!length)
    {
        return;
    }
    scroll_view(terminal, 0);
    /* A key code and modifiers would give away a hidden line. */
    gui_report("OK_TERM key=sent\n");
    if (send_bytes(terminal, bytes, length))
    {
        gui_message("OK_TERM key write error=%d\n", EAGAIN);
    }
}

/* Whether the program has ended; its status is kept. */
static int collect_child(struct terminal* terminal)
{
    if (terminal->child > 0)
    {
        int status = 0;
        pid_t done = waitpid(terminal->child, &status, WNOHANG);
        if (!done || (done < 0 && errno == EINTR))
        {
            return 0;
        }
        terminal->child = -1;
        terminal->child_status = done < 0 ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }
    return terminal->child < 0;
}

static void reap_child(void* user)
{
    struct terminal* terminal = user;
    if (terminal->master >= 0 || !terminal->child || terminal->finished)
    {
        return;
    }
    if (!collect_child(terminal))
    {
        if (!terminal->leaving || --terminal->leaving)
        {
            return;
        }
        gui_message("OK_TERM child=left pid=%d\n", (int)terminal->child);
    }
    else if (terminal->child_status || gui_reporting())
    {
        gui_message("OK_TERM child=exited status=%d\n", terminal->child_status);
    }
    terminal->finished = 1;
    gui_window_set_timer(terminal->window, 0);
    gui_window_quit(terminal->window, 0);
}

/* The child can outlive its last slave descriptor. */
static void hangup(struct terminal* terminal)
{
    gui_window_unwatch(terminal->window, terminal->master);
    close(terminal->master);
    terminal->master = -1;
    terminal->queue_length = terminal->queue_done = 0;
    terminal->retry_ms = 0;
    reset_field(terminal);
    gui_window_set_timer(terminal->window, 50);
    reap_child(terminal);
}

static void timer(void* user)
{
    struct terminal* terminal = user;
    if (terminal->retry_ms)
    {
        flush_queue(terminal);
    }
    else
    {
        reap_child(terminal);
    }
}

static void ready(void* user, int fd, short revents);

static void child_signal(int number)
{
    (void)number;
    int saved = errno;
    (void)!write(child_pipe[1], "", 1);
    errno = saved;
}

/* The shell ended. Its last output is read; a background program that still
 * holds the terminal would otherwise keep the window for good. */
static void child_ended(struct terminal* terminal)
{
    char bytes[16];
    while (read(child_pipe[0], bytes, sizeof(bytes)) > 0)
    {
    }
    if (!collect_child(terminal))
    {
        return;
    }
    for (int turn = 0; turn < LAST_READS && terminal->master >= 0; ++turn)
    {
        struct pollfd output = {.fd = terminal->master, .events = POLLIN};
        if (poll(&output, 1, 0) <= 0)
        {
            break;
        }
        ready(terminal, terminal->master, output.revents);
    }
    if (terminal->master >= 0)
    {
        hangup(terminal);
    }
}

static void ready(void* user, int fd, short revents)
{
    struct terminal* terminal = user;
    if (fd == child_pipe[0])
    {
        child_ended(terminal);
        return;
    }
    if (fd != terminal->master)
    {
        return;
    }
    if (revents & POLLOUT)
    {
        flush_queue(terminal);
    }
    if (revents & POLLIN)
    {
        uint8_t input[2048];
        ssize_t got = read(terminal->master, input, sizeof(input));
        if (got > 0)
        {
            char title[sizeof(terminal->term.title)];
            strcpy(title, terminal->term.title);
            /* Drain replies at the same intervals even on a large read. */
            for (size_t offset = 0; offset < (size_t)got; offset += 512)
            {
                const uint8_t* data = input + offset;
                size_t bytes = (size_t)got - offset;
                if (bytes > 512)
                {
                    bytes = 512;
                }
                if (gui_reporting())
                {
                    char hex[2 * 512 + 1];
                    gui_hex(hex, data, bytes);
                    gui_report("OK_TERM pty offset=%llu hex=%s\n", terminal->term.bytes, hex);
                }
                unsigned long long scrolled = terminal->term.history_total;
                vt_write(&terminal->term, data, bytes);
                term_select_check(&terminal->select, &terminal->term);
                /* A view into the scrollback stays on its lines. */
                if (terminal->scrollback)
                {
                    scroll_view(terminal, terminal->scrollback + (int)(terminal->term.history_total - scrolled));
                }
                char reply[128];
                size_t length = vt_take_response(&terminal->term, reply, sizeof(reply));
                if (length)
                {
                    send_bytes(terminal, reply, length);
                }
            }
            if (strcmp(title, terminal->term.title))
            {
                name_window(terminal);
            }
            if (terminal->search.bar.mode && terminal->search.bar.pattern.length)
            {
                term_search_refresh(&terminal->search);
                search_changed(terminal);
            }
            if (terminal->hidden)
            {
                /* The program went on: its line may be a visible one now. */
                terminal->hidden = 0;
                ++terminal->text_field;
            }
            refresh(terminal);
            return;
        }
        if (got < 0 && (errno == EAGAIN || errno == EINTR))
        {
            return;
        }
        /* 0 or EIO: the slave side closed. */
        hangup(terminal);
        return;
    }
    if (revents & (POLLHUP | POLLERR | POLLNVAL))
    {
        hangup(terminal);
    }
}

static void focus(void* user, int focused)
{
    struct terminal* terminal = user;
    if (terminal->chrome.focused == focused)
    {
        return;
    }
    terminal->chrome.focused = focused;
    gui_window_redraw(terminal->window);
}

static void selection_changed(struct terminal* terminal, term_select before)
{
    const term_select* now = &terminal->select;
    if ((!term_select_empty(now) || !term_select_empty(&before))
        && (now->from.line != before.from.line || now->from.col != before.from.col || now->to.line != before.to.line
            || now->to.col != before.to.col))
    {
        refresh(terminal);
    }
}

static void end_drag(void* user)
{
    struct terminal* terminal = user;
    if (terminal->search.bar.mode)
    {
        gui_ui_pointer_cancel(&terminal->search.ui);
        search_changed(terminal);
    }
    if (terminal->select.dragging)
    {
        term_select_release(&terminal->select, &terminal->term);
    }
}

/* The title bar's squares: close asks before hanging up, minimise asks
 * the compositor. On the text, a press starts a selection. */
static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct terminal* terminal = user;
    if (button == 0x111u && pressed && y >= TERM_HEADER)
    {
        open_search(terminal);
        return;
    }
    if (button != 0x110u)
    {
        return;
    }
    if (terminal->search.bar.mode && (!pressed || y >= TERM_HEADER))
    {
        gui_ui_pointer_button(&terminal->search.ui, x, y, button, pressed);
        search_changed(terminal);
        return;
    }
    if (!pressed)
    {
        end_drag(user);
        return;
    }
    switch (gui_chrome_hit(terminal->view.width, x, y))
    {
        case GUI_CHROME_CLOSE:
            close_request(user);
            return;
        case GUI_CHROME_MINIMIZE:
            gui_window_minimize(terminal->window);
            return;
        case GUI_CHROME_TITLE:
            return;
        default:
            break;
    }
    int row, cell, edge;
    term_view_cell(&terminal->view, x, y, &row, &cell, &edge);
    term_select before = terminal->select;
    term_select_press(&terminal->select, &terminal->term, terminal->scrollback, row, cell, edge, pressed);
    selection_changed(terminal, before);
}

static void pointer_motion(void* user, int x, int y)
{
    struct terminal* terminal = user;
    if (terminal->search.bar.mode)
    {
        if (terminal->search.ui.drag >= 0)
        {
            gui_ui_pointer_motion(&terminal->search.ui, x, y);
            search_changed(terminal);
        }
        return;
    }
    if (!terminal->select.dragging)
    {
        return;
    }
    int row, cell, edge;
    term_view_cell(&terminal->view, x, y, &row, &cell, &edge);
    /* Beyond the first or last row the view follows, a line per motion. */
    if (row < 0)
    {
        scroll_view(terminal, terminal->scrollback + 1);
    }
    else if (row >= terminal->term.rows)
    {
        scroll_view(terminal, terminal->scrollback - 1);
    }
    term_select before = terminal->select;
    term_select_drag(&terminal->select, &terminal->term, terminal->scrollback, row, cell, edge);
    selection_changed(terminal, before);
}

static void wheel(void* user, int x, int y, int steps)
{
    (void)x, (void)y;
    struct terminal* terminal = user;
    scroll_view(terminal, terminal->scrollback - 3 * steps);
}

static void shell_defaults(void)
{
    /* Ash excludes bracketed escapes from the prompt width. */
    setenv("LANG", "C.UTF-8", 0);
    setenv("EDITOR", "vim", 0);
    setenv("VISUAL", "vim", 0);
    setenv("PS1", geteuid() ? "\\[\033[33m\\]$ \\[\033[0m\\]" : "\\[\033[33m\\]# \\[\033[0m\\]", 0);
}

static pid_t spawn(struct terminal* terminal, char** program)
{
    terminal->master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (terminal->master < 0)
    {
        return fail("posix_openpt"), -1;
    }
    if (grantpt(terminal->master) || unlockpt(terminal->master))
    {
        return fail("unlockpt"), -1;
    }
    char name[64];
    if (ptsname_r(terminal->master, name, sizeof(name)))
    {
        return fail("ptsname"), -1;
    }
    struct winsize size = {
        .ws_row = (unsigned short)terminal->term.rows,
        .ws_col = (unsigned short)terminal->term.cols,
        .ws_xpixel = (unsigned short)(terminal->term.cols * terminal->view.cell_width),
        .ws_ypixel = (unsigned short)(terminal->term.rows * terminal->view.cell_height)
    };
    if (ioctl(terminal->master, TIOCSWINSZ, &size))
    {
        return fail("TIOCSWINSZ"), -1;
    }
    struct sigaction ended = {.sa_handler = child_signal, .sa_flags = SA_RESTART | SA_NOCLDSTOP};
    if (pipe2(child_pipe, O_CLOEXEC | O_NONBLOCK) || sigaction(SIGCHLD, &ended, NULL))
    {
        return fail("SIGCHLD"), -1;
    }
    pid_t child = fork();
    if (child < 0)
    {
        return fail("fork"), -1;
    }
    if (child == 0)
    {
        setsid();
        int slave = open(name, O_RDWR);
        if (slave < 0)
        {
            _exit(126);
        }
        if (ioctl(slave, TIOCSCTTY, 0))
        {
            _exit(126);
        }
        dup2(slave, 0);
        dup2(slave, 1);
        dup2(slave, 2);
        if (slave > 2)
        {
            close(slave);
        }
        setenv("TERM", "xterm", 1);
        /* BusyBox lets environment sizes override later PTY resizes. */
        unsetenv("COLUMNS");
        unsetenv("LINES");
        shell_defaults();
        signal(SIGPIPE, SIG_DFL);
        execv(program[0], program);
        _exit(127);
    }
    int flags = fcntl(terminal->master, F_GETFL);
    fcntl(terminal->master, F_SETFL, flags | O_NONBLOCK);
    if (gui_reporting())
    {
        char title_hex[2 * 96 + 1];
        gui_hex(
            title_hex,
            terminal->default_title,
            strlen(terminal->default_title) < 96 ? strlen(terminal->default_title) : 96
        );
        gui_report(
            "OK_TERM ready cols=%d rows=%d font=%d cell=%dx%d window=%dx%d pid=%d program=%s pty=%s title=%s\n",
            terminal->term.cols,
            terminal->term.rows,
            terminal->font_size,
            terminal->view.cell_width,
            terminal->view.cell_height,
            terminal->view.width,
            terminal->view.height,
            (int)child,
            program[0],
            name,
            title_hex
        );
    }
    return child;
}

int main(int argc, char** argv)
{
    static struct terminal terminal;
    int cols = 80, rows = 18, size = 14;
    const char* font_dir = NULL;
    char* default_program[] = {"/bin/sh", NULL};
    char** program = default_program;
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--cols") && index + 1 < argc)
        {
            cols = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--rows") && index + 1 < argc)
        {
            rows = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--font-size") && index + 1 < argc)
        {
            size = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--font-dir") && index + 1 < argc)
        {
            font_dir = argv[++index];
        }
        else if (!strcmp(argv[index], "--") && index + 1 < argc)
        {
            program = argv + index + 1;
            break;
        }
        else
        {
            fprintf(
                stderr,
                "usage: wlterm [--cols N] [--rows N] [--font-size PX] [--font-dir DIR] [-- PROGRAM ARGS]\n"
            );
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    if (vt_init(&terminal.term, cols, rows))
    {
        errno = EINVAL;
        return fail("size");
    }
    terminal.default_title = gui_display_name("terminal", "Terminal");
    terminal.mono = gui_chrome_open_app(&terminal.chrome, font_dir, terminal.default_title, GUI_FACE_MONO, size);
    terminal.font_size = size;
    if (!terminal.mono)
    {
        return fail("fonts");
    }
    term_view_init(&terminal.view, &terminal.chrome, terminal.mono, cols, rows);
    terminal.view.preedit = &terminal.preedit;
    if (term_search_init(&terminal.search, &terminal.view, &terminal.term, &terminal.select, &terminal.scrollback))
    {
        return fail("search");
    }
    terminal.picture.cells = calloc((size_t)rows * (size_t)cols, sizeof(vt_cell));
    if (gui_reporting())
    {
        terminal.drawn_rows = calloc((size_t)rows, sizeof(*terminal.drawn_rows));
    }
    if (gui_reporting() && !terminal.drawn_rows)
    {
        return fail("memory");
    }
    gui_damage initial = {0};
    term_view_damage(&terminal.view, &terminal.term, 0, &terminal.select, &terminal.picture, &initial);
    gui_window_handlers handlers = {
        .text_cursor = 1,
        .widgets = &terminal.search.ui,
        .draw = draw,
        .key = key,
        .ready = ready,
        .timer = timer,
        .presented = presented,
        .close = close_request,
        .focus = focus,
        .pointer_button = pointer_button,
        .pointer_cancel = end_drag,
        .pointer_motion = pointer_motion,
        .wheel = wheel,
        .paste = paste,
        .text_state = text_state,
        .text_edit = text_edit
    };
#ifdef OK_GUI_NATIVE
    handlers.recipient = &field;
    terminal.private_input = getenv("OK_TERMINAL_PRIVATE") != NULL;
#endif
    terminal.window = gui_window_open(
        terminal.default_title,
        "org.obfuscationos.terminal",
        terminal.view.width,
        terminal.view.height,
        &handlers,
        &terminal
    );
    if (!terminal.window)
    {
        return fail("window");
    }
    terminal.chrome.window = terminal.window;
    terminal.search.ui.clipboard = gui_window_clipboard(terminal.window);
    name_window(&terminal);
    terminal.child = spawn(&terminal, program);
    if (terminal.child < 0)
    {
        return 1;
    }
    if (gui_window_watch(terminal.window, terminal.master, POLLIN)
        || gui_window_watch(terminal.window, child_pipe[0], POLLIN))
    {
        return fail("watch");
    }
    int status = gui_window_run(terminal.window);
    const int ended = status && errno == ENXIO; /* the desktop, not this program */
    if (status && !ended)
    {
        fail("dispatch");
    }
    gui_window_close(terminal.window);
    if (terminal.master >= 0)
    {
        close(terminal.master);
    }
    term_search_free(&terminal.search);
    vt_free(&terminal.term);
    gui_chrome_close(&terminal.chrome);
    free(terminal.picture.cells);
    free(terminal.drawn_rows);
    free(terminal.row_report);
    free(terminal.queue);
    gui_report("OK_TERM exit=%d\n", status);
    return status;
}
