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

#define TERM_TABS 6

struct tab_set
{
    struct terminal *items[TERM_TABS], *active, *drawn;
    term_search* search;
    int count, width, height, timer_ms;
    unsigned mods;
    term_cache cache;
};

struct terminal
{
    struct tab_set* tabs;
    int shell, mouse_button, pending_frame, sync_ticks, retry_ticks;
    unsigned mouse_epoch;
    int mouse_col, mouse_row, mouse_position;
    unsigned clip_drawn, clip_shown;
    char preview[sizeof(((vt*)0)->links[0])];
    int link_drawn, link_shown;
    char directory[512];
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
    int marking;
    term_edge anchor, point;
    term_select select;
    /* output for the PTY that it has not taken yet */
    char* queue;
    size_t queue_length, queue_done, queue_capacity;
    int queue_watched;
    const char* default_title; /* the registry's name for "terminal" */
    /* the frame being presented: what draw() showed */
    unsigned long long drawn_bytes;
    int drawn_view, drawn_x, drawn_y, drawn_focus, drawn_blink;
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

static struct terminal* current(void* user)
{
    struct terminal* t = user;
    return t->tabs ? t->tabs->active : t;
}

static term_search* ui_bar(struct terminal* t)
{
    return t->tabs ? t->tabs->search : &t->search;
}

static void schedule(struct terminal* t, int interval)
{
    if (!t->tabs)
    {
        gui_window_set_timer(t->window, interval);
    }
    else if (interval && t->tabs->timer_ms != 16)
    {
        t->tabs->timer_ms = 16;
        gui_window_set_timer(t->window, 16);
    }
}

static void layout(struct tab_set* tabs, int width, int height);
static int tab_key(struct terminal* t, const gui_key* key);
static void tab_press(struct terminal* t, int x, int middle);
static void draw_tabs(struct terminal* t, gui_canvas* canvas);

static int fail(const char* step)
{
    gui_message("OK_TERM fail=%s errno=%d\n", step, errno);
    return 1;
}

/* The title bar's document part: the program's own title, if it set one. */
static const char* document_of(const struct terminal* terminal)
{
    const char* title = (terminal->pending_frame || terminal->term.synchronized) && terminal->picture.valid
                            ? terminal->picture.title
                            : terminal->term.title;
    return terminal->private_input ? gui_text("Private input", "私密输入") : title[0] ? title : NULL;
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

static int whole_status(const struct terminal* t, const gui_canvas* canvas, const char* message)
{
    return gui_status_complete(canvas, gui_text_width(t->chrome.status, message, strlen(message)));
}

/* The source cell and the link ring can both change while the question is up. */
static int draw_link(struct terminal* t, gui_canvas* canvas)
{
    gui_fontset* font = t->chrome.status;
    const char* question = gui_text("Copy this link? Ctrl+Shift+Y / Esc", "复制此链接？Ctrl+Shift+Y / Esc");
    int x = OK_THEME_BORDER_WINDOW + 12, width = canvas->width - 2 * x;
    int y = TERM_HEADER + t->view.tab_height + TERM_PAD;
    int bottom = canvas->height - OK_THEME_BORDER_WINDOW - OK_THEME_STATUS_HEIGHT;
    int h = gui_fontset_line_height(font);
    gui_fill(
        canvas,
        GUI_CONTENT_X,
        y - TERM_PAD,
        canvas->width - 2 * GUI_CONTENT_X,
        bottom - y + TERM_PAD,
        OK_THEME_PAPER
    );
    const char* p = t->preview;
    size_t left = strlen(p);
    while (left && width > 0 && y + h <= bottom)
    {
        size_t n = gui_text_offset_at(font, p, left, width);
        while (n && gui_text_width(font, p, n) > width)
        {
            n = gui_cluster_previous(p, left, n);
        }
        if (!n || gui_draw_text(canvas, font, x, y + gui_fontset_ascent(font), p, n, GUI_TEXT) <= 0)
        {
            break;
        }
        p += n;
        left -= n;
        y += h;
    }
    if (left || gui_text_width(font, question, strlen(question)) + 2 * x > canvas->width)
    {
        gui_chrome_status(
            &t->chrome,
            canvas,
            canvas->width,
            canvas->height,
            gui_text("Enlarge window to see link / Esc", "放大窗口以查看链接 / Esc")
        );
        return 0;
    }
    gui_chrome_status(&t->chrome, canvas, canvas->width, canvas->height, question);
    return t->link_shown || (canvas->bounds.y <= TERM_HEADER + t->view.tab_height && whole_status(t, canvas, question));
}

static void draw(void* user, gui_canvas* canvas)
{
    struct terminal* terminal = current(user);
    if (terminal->tabs)
    {
        terminal->tabs->drawn = terminal;
        if (canvas->width != terminal->view.width || canvas->height != terminal->view.height)
        {
            layout(terminal->tabs, canvas->width, canvas->height);
        }
    }
    term_picture* before = &terminal->picture;
    const vt* grid = &terminal->term;
    if (!before->valid && before->cells && !grid->synchronized)
    {
        /* A new size, tab or search draws the whole window. Output that comes
         * before the next PTY tick must not show in a later small repaint. */
        gui_damage all = {0};
        char title[sizeof(before->title)];
        memcpy(title, before->title, sizeof(title));
        term_view_damage(&terminal->view, grid, terminal->scrollback, &terminal->select, before, &all);
        memcpy(before->title, title, sizeof(title)); /* the tick still renames the window */
    }
    vt frozen;
    int back = terminal->scrollback;
    /* An input event can repaint a small area before the next PTY tick. */
    if ((grid->synchronized || terminal->pending_frame) && before->valid && before->cells)
    {
        frozen = *grid;
        frozen.screen = before->cells;
        frozen.x = before->x;
        frozen.y = before->y;
        frozen.cursor_visible = before->cursor;
        frozen.cursor_shape = before->shape;
        frozen.history_total = before->first;
        frozen.bytes = before->bytes;
        grid = &frozen;
        back = 0;
    }
    if (terminal->tabs)
    {
        terminal->view.cache = &terminal->tabs->cache;
    }
    const term_select* selection = grid == &frozen ? &before->selection : &terminal->select;
    term_view view = terminal->view;
    if (grid == &frozen)
    {
        view.preedit = &before->preedit;
        view.blink_off = before->blink_off;
    }
    term_view_draw(&view, grid, back, selection, canvas, document_of(terminal));
    draw_tabs(terminal, canvas);
    term_search_draw(ui_bar(terminal), &terminal->view, canvas);
    terminal->clip_drawn = 0;
    terminal->link_drawn = 0;
    if (terminal->preview[0] && !terminal->asking)
    {
        terminal->link_drawn = draw_link(terminal, canvas);
    }
    else if (terminal->term.clipboard_pending && !terminal->asking && !terminal->term.synchronized)
    {
        const char* prompt = gui_text("Replace clipboard? Ctrl+Shift+Y / Esc", "替换剪贴板？Ctrl+Shift+Y / Esc");
        gui_chrome_status(&terminal->chrome, canvas, canvas->width, canvas->height, prompt);
        if (terminal->clip_shown == terminal->term.clipboard_pending || whole_status(terminal, canvas, prompt))
        {
            terminal->clip_drawn = terminal->term.clipboard_pending;
        }
    }
    else if (terminal->marking && !terminal->asking)
    {
        gui_chrome_status(
            &terminal->chrome,
            canvas,
            canvas->width,
            canvas->height,
            gui_text(
                "Select   Shift+arrows extend   Enter copies or previews a link   Esc exits",
                "选择   Shift+方向键扩选   Enter 复制或预览链接   Esc 退出"
            )
        );
    }
    terminal->drawn_warning = 0;
    terminal->drawn_language = 0;
    if (terminal->asking)
    {
        const char* message = gui_text(TERM_CLOSE_WARNING_EN, TERM_CLOSE_WARNING_ZH);
        gui_chrome_status(&terminal->chrome, canvas, canvas->width, canvas->height, message);
        terminal->drawn_language = 1 + gui_names_locale();
        /* A clipped instruction cannot authorize hanging up the program. */
        if (terminal->shown_warning == terminal->warning || whole_status(terminal, canvas, message))
        {
            terminal->drawn_warning = terminal->warning;
        }
    }
    if (!gui_reporting())
    {
        return;
    }
    terminal->drawn_find[0] = 0;
    if (ui_bar(terminal)->bar.mode)
    {
        const gui_ui* ui = &ui_bar(terminal)->ui;
        const gui_find* bar = &ui_bar(terminal)->bar;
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
    terminal->drawn_select = *selection;
    terminal->drawn_preedit = grid == &frozen ? before->preedit : terminal->preedit;
    terminal->drawn_focus = terminal->chrome.focused;
    terminal->drawn_blink = view.blink_off;
    terminal->drawn_bytes = grid->bytes;
    terminal->drawn_view = grid == &frozen ? before->back : back;
    terminal->drawn_x = grid->x;
    terminal->drawn_y = grid->y;
    for (int row = 0; row < grid->rows; ++row)
    {
        char text[VT_ROW_BYTES], hex[2 * VT_ROW_BYTES + 1], line[2 * VT_ROW_BYTES + 256];
        int wide[VT_MAX_COLS], wide_count;
        size_t length = vt_row_text(grid, back, row, text, sizeof(text), wide, VT_MAX_COLS, &wide_count);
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
    struct terminal* terminal = current(user);
    if (terminal->tabs && terminal->tabs->drawn != terminal)
    {
        return;
    }
    terminal->clip_shown = terminal->clip_drawn;
    terminal->link_shown = terminal->link_drawn;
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
        "OK_TERM frame=%u consumed=%llu view=%d cursor=%d,%d focus=%d select=%s digest=0x%08x warning=%d%s\n",
        frame,
        terminal->drawn_bytes,
        terminal->drawn_view,
        terminal->drawn_x,
        terminal->drawn_y,
        terminal->drawn_focus,
        select,
        digest,
        terminal->drawn_language,
        terminal->drawn_blink ? " blink=off" : ""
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
    return t->master >= 0 && !t->marking && !t->scrollback && !t->private_input && !t->preview[0];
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
        schedule(t, t->retry_ms);
        t->retry_ticks = (t->retry_ms + 15) / 16;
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
    /* A queued press must leave room for its release. */
    size_t reserve = terminal->mouse_button ? 40 : 0;
    if (length > QUEUE_LIMIT || terminal->queue_length + length + reserve > QUEUE_LIMIT)
    {
        return -1;
    }
    if (terminal->queue_length + length + reserve > terminal->queue_capacity)
    {
        size_t grown = terminal->queue_length + length + reserve + 256;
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
    if (terminal->term.synchronized || (terminal->tabs && terminal->tabs->active != terminal))
    {
        return;
    }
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
        if (ui_bar(terminal)->bar.mode)
        {
            terminal->picture.valid = 0;
        }
        terminal->scrollback = view;
        if (terminal->tabs && terminal->term.cursor_blink)
        {
            terminal->view.blink_off = 0;
            schedule(terminal, 16);
        }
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
    gui_find_sync(&ui_bar(t)->bar);
    if (ui_bar(t)->ui.dirty)
    {
        t->picture.valid = 0;
        gui_window_redraw(t->window);
    }
}

static void stop_marking(struct terminal* t);

static void open_search(struct terminal* t)
{
    if (ui_bar(t)->ui.reserved)
    {
        return;
    }
    stop_marking(t);
    reset_field(t);
    gui_find_show(&ui_bar(t)->bar, GUI_FIND);
    search_changed(t);
}

static void paste(void* user, const char* text, size_t length, int error)
{
    struct terminal* terminal = current(user);
    if (ui_bar(terminal)->bar.mode)
    {
        if (error)
        {
            ui_bar(terminal)->ui.paste_target = -1;
        }
        else
        {
            gui_ui_paste(&ui_bar(terminal)->ui, text, length);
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
    if (!sent)
    {
        gui_message("OK_TERM paste error=%d\n", bytes ? ENOENT : ENOMEM);
        free(bytes);
        return;
    }
    scroll_view(terminal, 0);
    if (send_bytes(terminal, bytes, sent))
    {
        gui_message("OK_TERM paste error=%d\n", EAGAIN);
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
    struct terminal* terminal = current(user);
    const term_view* view = &terminal->view;
    if (ui_bar(terminal)->bar.mode)
    {
        *out = (gui_text_state){0};
        return gui_ui_text_state(&ui_bar(terminal)->ui, out);
    }
    if (!accepts_text(terminal))
    {
        return 0;
    }
    int col = terminal->term.x < view->cols ? terminal->term.x : view->cols - 1;
    out->x = GUI_CONTENT_X + TERM_PAD + col * view->cell_width;
    out->y = TERM_HEADER + view->tab_height + TERM_PAD + terminal->term.y * view->cell_height;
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
    struct terminal* t = current(user);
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
    struct terminal* t = current(user);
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
    current(user)->reserved = 0;
}

static const gui_text_recipient field = {begin_field, reserve_commit, cancel_commit};
#endif

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct terminal* t = current(user);
    if (ui_bar(t)->bar.mode)
    {
        gui_ui_text_edit(&ui_bar(t)->ui, edit);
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
        if (key->pressed == 1)
        {
            copy_selection(terminal);
        }
    }
    else if (letter == 'v' || letter == 'V' || (insert && mods == GUI_MOD_SHIFT))
    {
        if (key->pressed == 1)
        {
            gui_window_paste(terminal->window);
        }
    }
    else
    {
        return 0;
    }
    return 1;
}

static void leave(struct terminal* terminal);

static void close_request(void* user)
{
    struct terminal* terminal = current(user);
    terminal->preview[0] = 0;
    if (terminal->shell && terminal->child > 0 && tcgetpgrp(terminal->master) == terminal->child)
    {
        leave(terminal);
        return;
    }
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
    terminal->leaving = terminal->tabs ? 125 : LEAVE_POLLS;
    if (terminal->master >= 0)
    {
        hangup(terminal);
    }
    else
    {
        schedule(terminal, 50);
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
    return quit || key->sym == GUI_KEY_ESCAPE || key->sym == GUI_KEY_ENTER;
}

static void zoom(struct terminal* t, int steps);

static void inspect_link(struct terminal* t, const char* uri)
{
    strcpy(t->preview, uri);
    t->link_drawn = t->link_shown = 0;
    t->clip_drawn = t->clip_shown = 0;
    reset_field(t);
    gui_window_redraw(t->window);
}

static void stop_marking(struct terminal* t)
{
    if (t->marking)
    {
        t->marking = 0;
        term_select_clear(&t->select);
        reset_field(t);
        gui_window_redraw(t->window);
    }
}

/* Use the same absolute lines and half-open cell range as pointer selection.
 * Include the moving cell at either end so even a single cell shows focus. */
static int mark_key(struct terminal* t, const gui_key* key)
{
    unsigned mods = key->mods & (GUI_MOD_CTRL | GUI_MOD_SHIFT | GUI_MOD_ALT | GUI_MOD_SUPER);
    int chord = mods == (GUI_MOD_CTRL | GUI_MOD_SHIFT);
    int toggle = chord && key->code == 50; /* Ctrl+Shift+M */
    vt* grid = &t->term;
    long long bottom = (long long)grid->history_total;
    long long first = bottom - grid->history_count, last = bottom + grid->rows - 1;
    if (!t->marking)
    {
        if (!toggle)
        {
            return 0;
        }
        if (key->pressed != 1 || t->reserved || t->mouse_button || t->select.dragging || grid->synchronized)
        {
            return 1;
        }
        reset_field(t);
        t->marking = 1;
        gui_window_redraw(t->window);
        t->point = (term_edge){bottom - t->scrollback + grid->y, grid->x};
    }
    else if (toggle || key->sym == GUI_KEY_ESCAPE || (chord && key->code == 46) || key->sym == GUI_KEY_ENTER)
    {
        if (key->pressed != 1)
        {
            return 1;
        }
        const vt_cell* line = vt_line(grid, t->point.line);
        const char* uri = key->sym == GUI_KEY_ENTER && line ? vt_link(grid, line + t->point.col) : NULL;
        if (!uri && !toggle && key->sym != GUI_KEY_ESCAPE)
        {
            copy_selection(t);
        }
        stop_marking(t);
        if (uri)
        {
            inspect_link(t, uri);
        }
        return 1;
    }
    else
    {
        switch (key->sym)
        {
            case GUI_KEY_LEFT:
                --t->point.col;
                break;
            case GUI_KEY_RIGHT:
                ++t->point.col;
                break;
            case GUI_KEY_UP:
                --t->point.line;
                break;
            case GUI_KEY_DOWN:
                ++t->point.line;
                break;
            case GUI_KEY_HOME:
                t->point.col = 0;
                break;
            case GUI_KEY_END:
                t->point.col = grid->cols - 1;
                break;
            case GUI_KEY_PAGE_UP:
                t->point.line -= grid->rows;
                break;
            case GUI_KEY_PAGE_DOWN:
                t->point.line += grid->rows;
                break;
            default:
                return 1;
        }
    }
    term_edge* point = &t->point;
    point->line = point->line < first ? first : point->line > last ? last : point->line;
    point->col = point->col < 0 ? 0 : point->col >= grid->cols ? grid->cols - 1 : point->col;
    const vt_cell* line = vt_line(grid, point->line);
    if (point->col && !line[point->col].width)
    {
        point->col += key->sym == GUI_KEY_RIGHT && point->col + 1 < grid->cols ? 1 : -1;
    }
    if (toggle || !(mods & GUI_MOD_SHIFT) || t->anchor.line < first || t->anchor.line > last)
    {
        t->anchor = *point;
    }
    int backwards = point->line < t->anchor.line || (point->line == t->anchor.line && point->col < t->anchor.col);
    term_select* sel = &t->select;
    sel->from = backwards ? *point : t->anchor;
    sel->to = backwards ? t->anchor : *point;
    sel->to.col += vt_line(grid, sel->to.line)[sel->to.col].width;
    term_select_release(sel, grid);
    long long top = bottom - t->scrollback;
    if (point->line < top)
    {
        scroll_view(t, (int)(bottom - point->line));
    }
    else if (point->line >= top + grid->rows)
    {
        scroll_view(t, (int)(last - point->line));
    }
    refresh(t);
    return 1;
}

static void key(void* user, const gui_key* key_event)
{
    struct terminal* terminal = current(user);
    if (!key_event->pressed)
    {
        return;
    }
    if ((terminal->preview[0] || terminal->term.clipboard_pending) && !terminal->asking)
    {
        if (key_event->pressed != 1 || key_event->sym == GUI_KEY_MODIFIER)
        {
            return;
        }
        if (key_event->sym == GUI_KEY_CHAR && (key_event->utf8[0] == 'Y' || key_event->utf8[0] == 'y')
            && (key_event->mods & (GUI_MOD_ALT | GUI_MOD_CTRL | GUI_MOD_SHIFT)) == (GUI_MOD_CTRL | GUI_MOD_SHIFT))
        {
            if (terminal->preview[0])
            {
                if (terminal->link_shown)
                {
                    gui_window_copy(terminal->window, terminal->preview, strlen(terminal->preview));
                }
            }
            else if (terminal->clip_shown == terminal->term.clipboard_pending)
            {
                gui_window_copy(terminal->window, terminal->term.clipboard, terminal->term.clipboard_length);
            }
        }
        if (!terminal->preview[0])
        {
            terminal->term.clipboard_pending = 0;
        }
        terminal->preview[0] = terminal->link_drawn = terminal->link_shown = 0;
        terminal->clip_shown = terminal->clip_drawn = 0;
        gui_window_redraw(terminal->window);
        return;
    }
    if (confirm_close(terminal, key_event) || tab_key(terminal, key_event))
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
    if (ui_bar(terminal)->bar.mode)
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
        if (!gui_find_key(&ui_bar(terminal)->bar, &edit))
        {
            gui_ui_key(&ui_bar(terminal)->ui, &edit);
        }
        search_changed(terminal);
        return;
    }
    if (mark_key(terminal, key_event))
    {
        return;
    }
    if (terminal->tabs && (key_event->mods & GUI_MOD_CTRL) && !(key_event->mods & (GUI_MOD_ALT | GUI_MOD_SUPER))
        && ((key_event->code == 12 && !(key_event->mods & GUI_MOD_SHIFT)) || key_event->code == 13))
    {
        if (key_event->pressed == 1)
        {
            zoom(terminal, key_event->code == 12 ? 1 : -1);
        }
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
    if (terminal->term.newline && key_event->sym == GUI_KEY_ENTER)
    {
        bytes[length++] = '\n';
    }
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
        pid_t done;
        do
        {
            done = waitpid(terminal->child, &status, WNOHANG);
        } while (done < 0 && errno == EINTR);
        if (!done)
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
    if (terminal->tabs)
    {
        return;
    }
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
    /* SIGCHLD still wakes us after the last slave closes. Only an
     * explicit close has a deadline for a child that ignores SIGHUP. */
    schedule(terminal, terminal->leaving ? 50 : 0);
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
    while (write(child_pipe[1], "", 1) < 0 && errno == EINTR)
    {
    }
    errno = saved;
}

/* The shell ended. Its last output is read; a background program that still
 * holds the terminal would otherwise keep the window for good. */
static void child_ended(struct terminal* terminal)
{
    if (!collect_child(terminal))
    {
        return;
    }
    if (terminal->master < 0)
    {
        reap_child(terminal);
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

                /* A view into the scrollback stays on its lines. */
                if (terminal->scrollback)
                {
                    terminal->scrollback += (int)(terminal->term.history_total - scrolled);
                    if (terminal->scrollback > terminal->term.history_count)
                    {
                        terminal->scrollback = terminal->term.history_count;
                    }
                }
                char reply[VT_REPLIES];
                size_t length = vt_take_response(&terminal->term, reply, sizeof(reply));
                if (length)
                {
                    send_bytes(terminal, reply, length);
                }
            }
            if (terminal->tabs)
            {
                terminal->pending_frame = 1;
                schedule(terminal, 16);
                if (terminal->tabs->active != terminal || terminal->term.synchronized)
                {
                    return;
                }
            }
            if (!terminal->tabs && strcmp(title, terminal->term.title))
            {
                name_window(terminal);
            }
            if (!terminal->tabs && ui_bar(terminal)->bar.mode && ui_bar(terminal)->bar.pattern.length)
            {
                term_search_refresh(ui_bar(terminal));
                search_changed(terminal);
            }
            if (terminal->hidden)
            {
                /* The program went on: its line may be a visible one now. */
                terminal->hidden = 0;
                ++terminal->text_field;
            }
            if (!terminal->tabs)
            {
                if (term_select_check(&terminal->select, &terminal->term))
                {
                    stop_marking(terminal);
                }
                refresh(terminal);
            }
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

/* A drag belongs to the reporting session that received its press. */
static void mouse_session(struct terminal* t)
{
    if (t->mouse_epoch != t->term.mouse_epoch)
    {
        t->mouse_epoch = t->term.mouse_epoch;
        t->mouse_button = t->mouse_position = 0;
    }
}

static void release_mouse(struct terminal* t)
{
    mouse_session(t);
    int button = t->mouse_button;
    t->mouse_button = t->mouse_position = 0;
    if (!button)
    {
        return;
    }
    int col = t->mouse_col, row = t->mouse_row;
    if (col >= t->term.cols)
    {
        col = t->term.cols - 1;
    }
    if (row < 0)
    {
        row = 0;
    }
    if (row >= t->term.rows)
    {
        row = t->term.rows - 1;
    }
    char bytes[40];
    size_t n = vt_mouse(&t->term, col, row, button - 1, 0, 1, t->tabs->mods & ~GUI_MOD_SHIFT, bytes);
    if (n)
    {
        send_bytes(t, bytes, n);
    }
}

static void focus(void* user, int focused)
{
    struct terminal* terminal = current(user);
    if (!focused)
    {
        stop_marking(terminal);
        release_mouse(terminal);
        terminal->preview[0] = 0;
    }
    if (terminal->chrome.focused == focused)
    {
        return;
    }
    if (terminal->term.focus_events)
    {
        send_bytes(terminal, focused ? "\033[I" : "\033[O", 3);
    }
    terminal->chrome.focused = focused;
    terminal->view.blink_off = 0;
    if (terminal->tabs && terminal->term.cursor_blink)
    {
        schedule(terminal, 16);
    }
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
    struct terminal* terminal = current(user);
    release_mouse(terminal);
    if (ui_bar(terminal)->bar.mode)
    {
        gui_ui_pointer_cancel(&ui_bar(terminal)->ui);
        search_changed(terminal);
    }
    if (terminal->select.dragging)
    {
        term_select_release(&terminal->select, &terminal->term);
    }
}

static int report_mouse(struct terminal* t, int x, int y, int button, int motion)
{
    mouse_session(t);
    if (!t->tabs || t->scrollback || ui_bar(t)->bar.mode || t->preview[0])
    {
        return 0;
    }
    int row, col, edge;
    term_view_cell(&t->view, x, y, &row, &col, &edge);
    char bytes[40];
    size_t n = vt_mouse(&t->term, col, row, button, motion, 0, t->tabs->mods, bytes);
    if (!n)
    {
        return 0;
    }
    if (motion)
    {
        if (t->mouse_position && col == t->mouse_col && row == t->mouse_row)
        {
            return 1;
        }
        /* Leave space for releases and keys when the reader stalls. */
        if (t->queue_length - t->queue_done >= 4096)
        {
            return 1;
        }
    }
    int press = !motion && button < 64;
    if (press)
    {
        t->mouse_button = button + 1;
    }
    if (send_bytes(t, bytes, n))
    {
        if (press)
        {
            t->mouse_button = 0;
        }
    }
    else if (button < 64)
    {
        t->mouse_col = col;
        t->mouse_row = row;
        t->mouse_position = 1;
    }
    return 1;
}

static void new_tab(struct terminal* parent);

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct terminal* terminal = current(user);
    if (!pressed && terminal->mouse_button)
    {
        int edge;
        term_view_cell(&terminal->view, x, y, &terminal->mouse_row, &terminal->mouse_col, &edge);
        release_mouse(terminal);
        return;
    }
    if (terminal->preview[0])
    {
        if (pressed)
        {
            terminal->preview[0] = 0;
            gui_window_redraw(terminal->window);
        }
        return;
    }
    if (pressed)
    {
        stop_marking(terminal);
    }
    if (pressed && terminal->mouse_button)
    {
        release_mouse(terminal);
    }
    if (terminal->tabs && pressed && y >= TERM_HEADER && y < TERM_HEADER + terminal->view.tab_height
        && !ui_bar(terminal)->bar.mode)
    {
        tab_press(terminal, x, button == 0x112u);
        return;
    }
    if (pressed && terminal->tabs && y >= TERM_HEADER + terminal->view.tab_height && !ui_bar(terminal)->bar.mode)
    {
        int left = GUI_CONTENT_X + TERM_PAD;
        if ((terminal->tabs->mods & GUI_MOD_CTRL) && button == 0x110u && !terminal->asking && x >= left
            && x < left + terminal->view.cell_width * terminal->term.cols)
        {
            int row, col, edge;
            term_view_cell(&terminal->view, x, y, &row, &col, &edge);
            if (row >= 0 && row < terminal->term.rows)
            {
                const char* uri =
                    vt_link(&terminal->term, vt_view_cell(&terminal->term, terminal->scrollback, row, col));
                if (uri)
                {
                    inspect_link(terminal, uri);
                    return;
                }
            }
        }
        int code = button == 0x110u ? 0 : button == 0x112u ? 1 : 2;
        if (report_mouse(terminal, x, y, code, 0))
        {
            return;
        }
        if (button == 0x112u)
        {
            new_tab(terminal);
            return;
        }
    }
    if (button == 0x111u && pressed && y >= TERM_HEADER)
    {
        open_search(terminal);
        return;
    }
    if (button != 0x110u)
    {
        return;
    }
    if (ui_bar(terminal)->bar.mode && (!pressed || y >= TERM_HEADER))
    {
        gui_ui_pointer_button(&ui_bar(terminal)->ui, x, y, button, pressed);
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
    struct terminal* terminal = current(user);
    if (ui_bar(terminal)->bar.mode)
    {
        if (ui_bar(terminal)->ui.drag >= 0)
        {
            gui_ui_pointer_motion(&ui_bar(terminal)->ui, x, y);
            search_changed(terminal);
        }
        return;
    }
    mouse_session(terminal);
    if (!terminal->select.dragging
        && report_mouse(terminal, x, y, terminal->mouse_button ? terminal->mouse_button - 1 : 3, 1))
    {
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
    struct terminal* terminal = current(user);
    if (terminal->tabs && (terminal->tabs->mods & GUI_MOD_CTRL))
    {
        zoom(terminal, steps);
    }
    else if (!report_mouse(terminal, x, y, steps < 0 ? 64 : 65, 0))
    {
        scroll_view(terminal, terminal->scrollback - 3 * steps);
    }
}

static void shell_defaults(void)
{
    /* Ash excludes bracketed escapes from the prompt width. */
    setenv("LANG", "C.UTF-8", 0);
    /* A small image has BusyBox's vi only. */
    const char* editor = access("/bin/vim", X_OK) ? "vi" : "vim";
    setenv("EDITOR", editor, 0);
    setenv("VISUAL", editor, 0);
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
    if (child_pipe[0] < 0 && (pipe2(child_pipe, O_CLOEXEC | O_NONBLOCK) || sigaction(SIGCHLD, &ended, NULL)))
    {
        return fail("SIGCHLD"), -1;
    }
    terminal->shell =
        !program[1]
        && (!strcmp(program[0], "/bin/sh") || !strcmp(program[0], "/bin/ash") || !strcmp(program[0], "/bin/bash"));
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
        if (terminal->directory[0])
        {
            const char* cwd = terminal->directory;
            if (chdir(cwd))
            {
                cwd = getenv("HOME");
                int home = cwd && *cwd == '/' && !chdir(cwd);
                if (!home)
                {
                    cwd = "/";
                    if (chdir(cwd))
                    {
                        _exit(126);
                    }
                }
                const char* line =
                    home ? gui_text("Previous folder unavailable. Using home.\n", "原目录不可用，已切换到主目录。\n")
                         : gui_text(
                               "Previous folder and home unavailable. Using /.\n",
                               "原目录和主目录不可用，已切换到根目录。\n"
                           );
                (void)!write(STDOUT_FILENO, line, strlen(line));
            }
            setenv("PWD", cwd, 1);
        }
        setenv("TERM", "wlterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        if (terminal->shell && !getenv("PS1"))
        {
            setenv(
                "PS1",
                geteuid() ? "\\[\033]7;file://$PWD\007\033[33m\\]$ \\[\033[0m\\]"
                          : "\\[\033]7;file://$PWD\007\033[33m\\]# \\[\033[0m\\]",
                0
            );
        }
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

static void layout(struct tab_set* tabs, int width, int height)
{
    term_cache_free(&tabs->cache);
    tabs->width = width;
    tabs->height = height;
    int strip = tabs->count > 1 ? OK_THEME_STATUS_HEIGHT : 0;
    for (int i = 0; i < tabs->count; ++i)
    {
        struct terminal* t = tabs->items[i];
        t->clip_drawn = t->clip_shown = t->drawn_warning = t->shown_warning = 0;
        t->link_drawn = t->link_shown = 0;
        term_view view;
        term_view_init(&view, &t->chrome, t->mono, 0, 0);
        int cols = (width - view.width) / view.cell_width;
        int rows = (height - view.height - strip) / view.cell_height;
        cols = cols < 2 ? 2 : cols > VT_MAX_COLS ? VT_MAX_COLS : cols;
        rows = rows < 2 ? 2 : rows > VT_MAX_ROWS ? VT_MAX_ROWS : rows;
        if (cols != t->term.cols || rows != t->term.rows)
        {
            if (vt_resize(&t->term, cols, rows))
            {
                continue;
            }
            t->marking = 0;
            term_select_clear(&t->select);
            t->scrollback = 0;
            free(t->picture.cells);
            t->picture = (term_picture){.cells = calloc((size_t)rows * cols, sizeof(vt_cell))};
            struct winsize size = {
                .ws_col = cols,
                .ws_row = rows,
                .ws_xpixel = cols * view.cell_width,
                .ws_ypixel = rows * view.cell_height
            };
            if (t->master >= 0)
            {
                ioctl(t->master, TIOCSWINSZ, &size);
            }
        }
        view.cols = cols;
        view.rows = rows;
        view.width = width;
        view.height = height;
        view.tab_height = strip;
        view.preedit = &t->preedit;
        t->view = view;
        t->picture.valid = 0;
    }
    if (tabs->search->bar.mode)
    {
        term_search_refresh(tabs->search);
    }
}

static void zoom(struct terminal* t, int steps)
{
    int size = t->font_size - steps;
    if (size < 8)
    {
        size = 8;
    }
    if (size > 40)
    {
        size = 40;
    }
    if (size == t->font_size)
    {
        return;
    }
    gui_fontset* mono = gui_font_data_open(t->chrome.data, GUI_FACE_MONO, size);
    if (!mono)
    {
        return;
    }
    if (t->mono != t->chrome.content)
    {
        gui_fontset_close(t->mono);
    }
    t->mono = mono;
    t->font_size = size;
    layout(t->tabs, t->view.width, t->view.height);
    gui_window_redraw(t->window);
}

static void activate(struct terminal* t)
{
    struct tab_set* tabs = t->tabs;
    struct terminal* old = tabs->active;
    if (old == t)
    {
        return;
    }
    stop_marking(old);
    release_mouse(old);
    term_search* s = tabs->search;
    if (s->bar.mode)
    {
        gui_find_show(&s->bar, GUI_FIND_CLOSED);
        gui_focus(&s->ui, NULL);
    }
    gui_ui_pointer_cancel(&s->ui);
    gui_ui_text_reset(&s->ui);
    ++s->ui.text_field;
    old->asking = old->clip_drawn = old->clip_shown = old->shown_warning = old->drawn_warning = 0;
    old->preview[0] = 0;
    old->select.dragging = 0;
    if (old->term.focus_events && old->chrome.focused)
    {
        send_bytes(old, "\033[O", 3);
    }
    reset_field(old);
    t->text_field = old->text_field + 1;
    t->bound = 0;
    t->chrome.focused = old->chrome.focused;
    term_cache_free(&tabs->cache);
    tabs->active = t;
    t->view.blink_off = 0;
    if (t->term.cursor_blink)
    {
        schedule(t, 16);
    }
    tabs->drawn = NULL;
    s->term = &t->term;
    s->selection = &t->select;
    s->back = &t->scrollback;
    if (t->term.focus_events && t->chrome.focused)
    {
        send_bytes(t, "\033[I", 3);
    }
    t->picture.valid = 0;
    name_window(t);
    gui_window_redraw(t->window);
}

static void free_tab(struct terminal* t)
{
    if (t->master >= 0)
    {
        close(t->master);
    }
    if (t->mono && t->mono != t->chrome.content)
    {
        gui_fontset_close(t->mono);
    }
    vt_free(&t->term);
    free(t->picture.cells);
    free(t->drawn_rows);
    free(t->row_report);
    free(t->queue);
    /* The first tab also holds the window callback context. */
    if (&t->search != t->tabs->search)
    {
        free(t);
    }
}

static void new_tab(struct terminal* parent)
{
    struct tab_set* tabs = parent->tabs;
    if (tabs->count == TERM_TABS || parent->reserved || tabs->search->ui.reserved)
    {
        return;
    }
    struct terminal* t = calloc(1, sizeof(*t));
    if (!t)
    {
        return;
    }
    t->master = -1;
    t->tabs = tabs;
    t->window = parent->window;
    t->chrome = parent->chrome;
    t->default_title = parent->default_title;
    t->private_input = parent->private_input;
    t->font_size = parent->font_size;
    t->mono = parent->mono == parent->chrome.content ? parent->mono
                                                     : gui_font_data_open(t->chrome.data, GUI_FACE_MONO, t->font_size);
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cwd", (int)parent->child);
    ssize_t n = readlink(path, t->directory, sizeof(t->directory));
    if (n > 0 && n < (ssize_t)sizeof(t->directory))
    {
        t->directory[n] = 0;
    }
    else
    {
        strcpy(t->directory, parent->term.directory[0] ? parent->term.directory : parent->directory);
    }
    int cols = parent->term.cols, rows = parent->term.rows;
    if (tabs->count == 1 && rows > 3)
    {
        rows -= (OK_THEME_STATUS_HEIGHT + parent->view.cell_height - 1) / parent->view.cell_height;
    }
    if (!t->mono || vt_init(&t->term, cols, rows))
    {
        goto fail;
    }
    term_view_init(&t->view, &t->chrome, t->mono, cols, rows);
    t->picture.cells = calloc((size_t)cols * rows, sizeof(vt_cell));
    if (gui_reporting() && !(t->drawn_rows = calloc(VT_MAX_ROWS, sizeof(*t->drawn_rows))))
    {
        goto fail;
    }
    char* program[] = {"/bin/sh", NULL};
    t->child = spawn(t, program);
    if (t->child < 0)
    {
        goto fail;
    }
    if (gui_window_watch(t->window, t->master, POLLIN))
    {
        kill(t->child, SIGHUP);
        goto fail;
    }
    tabs->items[tabs->count++] = t;
    activate(t);
    layout(tabs, tabs->width, tabs->height);
    return;
fail:
    free_tab(t);
}

static int tab_key(struct terminal* t, const gui_key* key)
{
    if (!t->tabs || !(key->mods & GUI_MOD_CTRL) || (key->mods & GUI_MOD_ALT))
    {
        return 0;
    }
    int shift = key->mods & GUI_MOD_SHIFT;
    if (shift && key->sym == GUI_KEY_CHAR && (key->utf8[0] == 't' || key->utf8[0] == 'T'))
    {
        if (key->pressed == 1)
        {
            new_tab(t);
        }
        return 1;
    }
    if (key->sym != GUI_KEY_TAB && key->sym != GUI_KEY_PAGE_UP && key->sym != GUI_KEY_PAGE_DOWN)
    {
        return 0;
    }
    struct tab_set* tabs = t->tabs;
    if (key->pressed == 1 && !t->reserved && !tabs->search->ui.reserved)
    {
        int step = (key->sym == GUI_KEY_PAGE_UP || (key->sym == GUI_KEY_TAB && shift)) ? -1 : 1;
        for (int i = 0; i < tabs->count; ++i)
        {
            if (tabs->items[i] == t)
            {
                activate(tabs->items[(i + step + tabs->count) % tabs->count]);
            }
        }
    }
    return 1;
}

static int tab_width(struct tab_set* tabs)
{
    int w = (tabs->width - OK_THEME_STATUS_HEIGHT - 2 * GUI_CONTENT_X) / tabs->count;
    return w > 0 ? w : 1;
}

static void tab_press(struct terminal* t, int x, int middle)
{
    struct tab_set* tabs = t->tabs;
    if (t->reserved || tabs->search->ui.reserved)
    {
        return;
    }
    int i = (x - GUI_CONTENT_X) / tab_width(tabs);
    if (i >= tabs->count)
    {
        new_tab(t);
    }
    else if (i >= 0)
    {
        activate(tabs->items[i]);
        if (middle)
        {
            close_request(tabs->items[i]);
        }
    }
}

static void draw_tabs(struct terminal* t, gui_canvas* canvas)
{
    int h = t->view.tab_height;
    if (!h || canvas->clip_y0 >= TERM_HEADER + h)
    {
        return;
    }
    struct tab_set* tabs = t->tabs;
    int w = tab_width(tabs);
    int x = GUI_CONTENT_X, y = TERM_HEADER;
    gui_fill(canvas, x, y, tabs->width - 2 * x, h, OK_THEME_DAI);
    for (int i = 0; i < tabs->count; ++i, x += w)
    {
        struct terminal* item = tabs->items[i];
        char label[160];
        snprintf(label, sizeof(label), "%d  %s", i + 1, document_of(item) ? document_of(item) : item->default_title);
        if (item == t)
        {
            gui_fill(canvas, x, y + h - 3, w, 3, OK_THEME_CINNABAR);
        }
        gui_canvas_clip(canvas, x + 2, y, w - 4, h);
        gui_draw_text(
            canvas,
            t->chrome.status,
            x + 5,
            y + 16,
            label,
            strlen(label),
            item == t ? OK_THEME_PAPER_HI : OK_THEME_NOTE_TEXT
        );
        gui_canvas_unclip(canvas);
    }
    gui_draw_text(canvas, t->chrome.title, x + 5, y + 17, "+", 1, OK_THEME_GAMBOGE);
}

static void sweep(struct tab_set* tabs)
{
    for (int i = tabs->count - 1; i >= 0; --i)
    {
        struct terminal* t = tabs->items[i];
        if (!t->finished)
        {
            continue;
        }
        if (tabs->count == 1)
        {
            gui_window_quit(t->window, 0);
            return;
        }
        if (t == tabs->active)
        {
            activate(tabs->items[i ? i - 1 : 1]);
        }
        if (tabs->drawn == t)
        {
            tabs->drawn = NULL;
        }
        --tabs->count;
        memmove(tabs->items + i, tabs->items + i + 1, (size_t)(tabs->count - i) * sizeof(t));
        free_tab(t);
        layout(tabs, tabs->width, tabs->height);
        gui_window_redraw(tabs->active->window);
    }
}

static void tab_ready(void* user, int fd, short events)
{
    struct tab_set* tabs = current(user)->tabs;
    if (fd == child_pipe[0])
    {
        char buf[64];
        while (read(fd, buf, sizeof(buf)) > 0)
        {
        }
    }
    for (int i = 0; i < tabs->count; ++i)
    {
        if (fd == child_pipe[0] || fd == tabs->items[i]->master)
        {
            ready(tabs->items[i], fd, events);
        }
    }
    sweep(tabs);
}

/* Coalesce PTY floods before scanning selections, search results or damage. */
static void tab_timer(void* user)
{
    struct tab_set* tabs = current(user)->tabs;
    int again = 0;
    for (int i = 0; i < tabs->count; ++i)
    {
        struct terminal* t = tabs->items[i];
        if (!t->retry_ms || --t->retry_ticks <= 0)
        {
            timer(t);
        }
        if (t->pending_frame && t->term.synchronized && ++t->sync_ticks >= 63)
        {
            t->term.synchronized = 0;
        }
        if (t->pending_frame && !t->term.synchronized)
        {
            t->view.blink_off = 0;
            t->pending_frame = t->sync_ticks = 0;
            if (term_select_check(&t->select, &t->term))
            {
                stop_marking(t);
            }
            if (strcmp(t->term.title, t->picture.title) && tabs->count > 1)
            {
                gui_window_redraw(t->window);
            }
            if (t == tabs->active)
            {
                if (strcmp(t->term.title, t->picture.title))
                {
                    name_window(t);
                }
                if (tabs->search->bar.mode && tabs->search->bar.pattern.length)
                {
                    term_search_refresh(tabs->search);
                    search_changed(t);
                }
                if (!t->preview[0] && t->term.clipboard_pending != t->clip_shown)
                {
                    gui_window_redraw(t->window);
                }
                refresh(t);
            }
            else
            {
                strcpy(t->picture.title, t->term.title);
            }
        }
        again |= t->pending_frame || t->retry_ms || t->leaving;
    }
    /* Only an explicitly blinking, focused cursor needs an idle wakeup.
     * An arriving PTY burst switches the window straight back to 16 ms. */
    struct terminal* active = tabs->active;
    int blink =
        active->chrome.focused && active->term.cursor_visible && active->term.cursor_blink && !active->scrollback;
    int interval = again ? 16 : blink ? 500 : 0;
    if (interval == 500 && tabs->timer_ms == 500)
    {
        active->view.blink_off = !active->view.blink_off;
        refresh(active);
    }
    if (interval != tabs->timer_ms || !interval)
    {
        tabs->timer_ms = interval;
        gui_window_set_timer(active->window, interval);
    }
    sweep(tabs);
}

int main(int argc, char** argv)
{
    static struct terminal terminal;
    struct tab_set tabs = {.items = {&terminal}, .count = 1, .active = &terminal, .search = &terminal.search};
    terminal.tabs = &tabs;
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
                "%s",
                gui_text(
                    "usage: wlterm [--cols N] [--rows N] [--font-size PX] [--font-dir DIR] [-- PROGRAM ARGS]\n",
                    "用法：wlterm [--cols 列数] [--rows 行数] [--font-size 像素] [--font-dir 目录] [-- 程序 参数]\n"
                )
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
        terminal.drawn_rows = calloc(VT_MAX_ROWS, sizeof(*terminal.drawn_rows));
    }
    if (gui_reporting() && !terminal.drawn_rows)
    {
        return fail("memory");
    }
    gui_damage initial = {0};
    term_view_damage(&terminal.view, &terminal.term, 0, &terminal.select, &terminal.picture, &initial);
    tabs.width = terminal.view.width;
    tabs.height = terminal.view.height;
    gui_window_handlers handlers = {
        .resizable = 1,
        .pointer_mods = &tabs.mods,
        .text_cursor = 1,
        .widgets = &terminal.search.ui,
        .draw = draw,
        .key = key,
        .ready = tab_ready,
        .timer = tab_timer,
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
    term_cache_free(&tabs.cache);
    term_search_free(&terminal.search);
    for (int i = 0; i < tabs.count; ++i)
    {
        free_tab(tabs.items[i]);
    }
    gui_chrome_close(&terminal.chrome);
    gui_report("OK_TERM exit=%d\n", status);
    return status;
}
