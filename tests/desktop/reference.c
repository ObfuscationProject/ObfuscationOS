/*
 * The hosted reference renderer (scope=model): replays what a guest
 * terminal or editor reported and recomputes every frame's digest with the
 * same toolkit and application cores built for the host.
 *
 *   reference SCRIPT FONT_DIR [PPM]
 *
 * SCRIPT (scripts/test_desktop_apps.py writes it from the guest's markers):
 *   terminal COLS ROWS FONT_SIZE TITLE_HEX then
 *   pty HEX                               every chunk the guest read, in order
 *   find LOCALE FOCUS PRESSED EXACT CARET MARK MARKED SCROLL HIT BEGIN END PREEDIT QUERY
 *   preedit HEX|- BEGIN END                what the following frames show at the cursor
 *   frame N CONSUMED VIEW DIGEST FOCUS [blink=off] SELECT   every presented frame (SELECT: L,C-L,C or -)
 * or
 *   editor WIDTH HEIGHT FONT_SIZE         then
 *   open PATH_HEX, language N (1: Chinese), recent OFFSET PATH_HEX for each saved position
 *   load RESULT DATA_HEX|-  /  save RESULT     file results, in order
 *   key CODE MODS PRESSED / button B PRESSED X Y / wheel S X Y
 *   motion X Y / cancel / blur / close / paste HEX|- / pastefail ERRNO
 *   copy ERRNO                            clipboard copy result (0 on success)
 *   text PREEDIT_HEX|- BEGIN END COMMIT_HEX|- BEFORE AFTER     an input method's edit
 *   frame N EVENTS DIGEST
 * or
 *   viewer WIDTH HEIGHT FONT_SIZE, open PATH_HEX, language N, sample HEX (fixture), events and frames
 * or
 *   files WIDTH HEIGHT FONT_SIZE, open PATH_HEX, language N, list RESULT DATA_HEX|-,
 *   reveal NAME_HEX, place INDEX PATH_HEX, cwd PATH_HEX, progress PERCENT,
 *   batch NEXT DONE KEPT GONE LEFT NAME_HEX, owner UID MODE BYTES,
 *   preview COUNT, member DIRECTORY SIZE NAME_HEX, op RESULT, events and frames as above
 * or
 *   logs WIDTH HEIGHT FONT_SIZE, open FILE_HEX (each file source), language N,
 *   size RESULT N [STAMP], read RESULT DATA_HEX|-, select S, tick, events and frames
 * or
 *   packages WIDTH HEIGHT FONT_SIZE TITLE_HEX, language N, sample HEX per record, select STATUS and frames
 * or
 *   calc WIDTH HEIGHT FONT_SIZE TITLE_HEX, language N, input, clipboard results and frames
 * or
 *   tasks WIDTH HEIGHT FONT_SIZE, language N (1: Chinese), sample HEX, op RESULT (kill), events and frames
 *
 * A "refresh" event starts a new listing or checks the open document.
 * With "async", file work waits for "complete", counted like input.
 * A frame can precede the first file result.
 *
 * Output: one line per frame, `frame N reference=0x... guest=0x... match`
 * (or `MISMATCH`), and for the terminal the rows of the last frame as
 * `row R HEX wide=...`. With PPM, the last frame is written there as a
 * binary PPM, which the guest gate compares with QEMU's screendump of the
 * window. Exit status 1 when a frame differs.
 */
#define _POSIX_C_SOURCE 200809L
#include "../../apps/gui/packages/packages.h"
#include "../../apps/gui/screenshot/shot.h"
#include "calc.h"
#include "editor.h"
#include "files.h"
#include "gui.h"
#include "logs.h"
#include "prefs.h"
#include "search.h"
#include "tasks.h"
#include "view.h"
#include "viewer.h"
#include "vt.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int unhex(const char* text, unsigned char** out, size_t* length)
{
    size_t digits = strlen(text);
    if (!strcmp(text, "-"))
    {
        *out = calloc(1, 1);
        *length = 0;
        return *out ? 0 : -1;
    }
    if (digits % 2)
    {
        return -1;
    }
    unsigned char* data = malloc(digits / 2 + 1);
    if (!data)
    {
        return -1;
    }
    for (size_t index = 0; index < digits / 2; ++index)
    {
        unsigned value;
        if (sscanf(text + 2 * index, "%2x", &value) != 1)
        {
            free(data);
            return -1;
        }
        data[index] = (unsigned char)value;
    }
    data[digits / 2] = 0;
    *out = data;
    *length = digits / 2;
    return 0;
}

struct line_list
{
    char** lines;
    size_t count;
};

static int read_lines(const char* path, struct line_list* list)
{
    FILE* stream = fopen(path, "r");
    if (!stream)
    {
        return -1;
    }
    char* line = NULL;
    size_t capacity = 0;
    ssize_t got;
    while ((got = getline(&line, &capacity, stream)) >= 0)
    {
        while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r'))
        {
            line[--got] = 0;
        }
        char** next = realloc(list->lines, (list->count + 1) * sizeof(*next));
        if (!next)
        {
            return -1;
        }
        list->lines = next;
        list->lines[list->count++] = strdup(line);
    }
    free(line);
    fclose(stream);
    return 0;
}

/* "PREEDIT_HEX|- BEGIN END [COMMIT_HEX|- BEFORE AFTER]" */
static int read_edit(const char* text, gui_text_edit* edit, unsigned char* owned[2])
{
    memset(edit, 0, sizeof(*edit));
    char *copy = strdup(text), *preedit = strtok(copy, " "), *begin = strtok(NULL, " "), *end = strtok(NULL, " ");
    char *commit = strtok(NULL, " "), *before = strtok(NULL, " "), *after = strtok(NULL, " ");
    owned[0] = owned[1] = NULL;
    int failed = !end || unhex(preedit, &owned[0], &edit->preedit_length)
                 || (commit && (!after || unhex(commit, &owned[1], &edit->commit_length)));
    if (!failed)
    {
        edit->preedit = (const char*)owned[0];
        edit->commit = commit ? (const char*)owned[1] : "";
        edit->begin = atoi(begin);
        edit->end = atoi(end);
        edit->before = before ? (unsigned)atoi(before) : 0;
        edit->after = after ? (unsigned)atoi(after) : 0;
    }
    free(copy);
    return failed;
}

static void free_edit(unsigned char* owned[2])
{
    free(owned[0]);
    free(owned[1]);
}

static const char* ppm_path;

static void write_ppm(const gui_canvas* canvas)
{
    if (!ppm_path)
    {
        return;
    }
    FILE* stream = fopen(ppm_path, "wb");
    if (!stream)
    {
        return;
    }
    fprintf(stream, "P6\n%d %d\n255\n", canvas->width, canvas->height);
    for (int y = 0; y < canvas->height; ++y)
    {
        for (int x = 0; x < canvas->width; ++x)
        {
            uint32_t pixel = canvas->pixels[(size_t)y * (size_t)canvas->stride + (size_t)x];
            unsigned char rgb[3] = {(unsigned char)(pixel >> 16), (unsigned char)(pixel >> 8), (unsigned char)pixel};
            fwrite(rgb, 1, 3, stream);
        }
    }
    fclose(stream);
}

/* Recompute the hits from the PTY stream. Only the bar's input and focus
 * are supplied by the frame, as for the terminal's selection. */
static int draw_find(
    const char* line,
    const term_view* view,
    const vt* term,
    gui_canvas* canvas,
    int scroll,
    term_select selection
)
{
    int locale, focus, pressed, exact, marked, shift, begin, end, at = 0;
    size_t caret, mark, current;
    if (sscanf(
            line,
            "%d %d %d %d %zu %zu %d %d %zu %d %d %n",
            &locale,
            &focus,
            &pressed,
            &exact,
            &caret,
            &mark,
            &marked,
            &shift,
            &current,
            &begin,
            &end,
            &at
        ) != 11
        || !at)
    {
        return -1;
    }
    gui_names_configure(GUI_NAMES_PLAIN, locale ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
    term_select expected = selection;
    int back = scroll;
    term_search search;
    if (term_search_init(&search, view, term, &selection, &back))
    {
        return -1;
    }
    gui_find* bar = &search.bar;
    gui_ui* ui = &search.ui;
    gui_find_show(bar, GUI_FIND);
    gui_widget* q = bar->query;
    const char* query = strchr(line + at, ' ');
    if (!query)
    {
        return -1;
    }
    unsigned char* bytes;
    size_t length;
    if (unhex(query + 1, &bytes, &length) || length > GUI_ENTRY_LIMIT || caret > length || (marked && mark > length))
    {
        return -1;
    }
    gui_set_text(q, (const char*)bytes);
    free(bytes);
    char* preedit = strndup(line + at, (size_t)(query - (line + at)));
    if (!preedit || unhex(preedit, &bytes, &length))
    {
        return -1;
    }
    free(preedit);
    gui_text_edit edit = {.preedit = (const char*)bytes, .preedit_length = length, .begin = begin, .end = end};
    gui_preedit_set(&ui->preedit, &edit);
    free(bytes);
    if (focus < 0 || focus >= ui->count || pressed >= ui->count)
    {
        return -1;
    }
    ui->focus = focus;
    if (pressed >= 0)
    {
        ui->widgets[pressed].pressed = 1;
    }
    q->caret = caret;
    q->mark = mark;
    q->marked = marked;
    q->scroll_x = shift;
    bar->match_case->primary = exact;
    gui_find_sync(bar);
    if (current && current >= bar->count)
    {
        return -1;
    }
    bar->current = current;
    term_search_select(&search);
    if (expected.from.line != selection.from.line || expected.from.col != selection.from.col
        || expected.to.line != selection.to.line || expected.to.col != selection.to.col)
    {
        return -1;
    }
    back = scroll;
    term_search_draw(&search, view, canvas);
    term_search_free(&search);
    return 0;
}

static int run_terminal(const struct line_list* script, const char* font_dir)
{
    int cols, rows, size, title_at = 0;
    if (sscanf(script->lines[0], "terminal %d %d %d %n", &cols, &rows, &size, &title_at) != 3 || !title_at)
    {
        return 2;
    }
    unsigned char* default_title;
    size_t title_length;
    if (unhex(script->lines[0] + title_at, &default_title, &title_length))
    {
        return 2;
    }
    unsigned char* stream = NULL;
    size_t stream_length = 0;
    for (size_t index = 1; index < script->count; ++index)
    {
        if (strncmp(script->lines[index], "pty ", 4))
        {
            continue;
        }
        unsigned char* chunk;
        size_t length;
        if (unhex(script->lines[index] + 4, &chunk, &length))
        {
            return 2;
        }
        unsigned char* next = realloc(stream, stream_length + length + 1);
        if (!next)
        {
            return 2;
        }
        stream = next;
        memcpy(stream + stream_length, chunk, length);
        stream_length += length;
        free(chunk);
    }
    gui_chrome chrome;
    gui_fontset* mono = gui_chrome_open_app(&chrome, font_dir, (const char*)default_title, GUI_FACE_MONO, size);
    if (!mono)
    {
        fprintf(stderr, "reference: fonts: %s\n", strerror(errno));
        return 2;
    }
    vt term;
    term_view view;
    if (vt_init(&term, cols, rows))
    {
        return 2;
    }
    term_view_init(&view, &chrome, mono, cols, rows);
    uint32_t* pixels = calloc((size_t)view.width * (size_t)view.height, sizeof(uint32_t));
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, view.width, view.height, view.width);
    const char* find = NULL;
    unsigned long long fed = 0;
    int failures = 0, frames = 0;
    gui_preedit preedit = {0};
    view.preedit = &preedit;
    for (size_t index = 1; index < script->count; ++index)
    {
        unsigned frame;
        unsigned long long consumed;
        int scroll, focused = 1;
        if (!strncmp(script->lines[index], "find ", 5))
        {
            find = script->lines[index] + 5;
            continue;
        }
        if (!strncmp(script->lines[index], "preedit ", 8))
        {
            gui_text_edit edit;
            unsigned char* owned[2];
            if (read_edit(script->lines[index] + 8, &edit, owned))
            {
                return 2;
            }
            gui_preedit_set(&preedit, &edit);
            free_edit(owned);
            continue;
        }
        unsigned guest;
        if (sscanf(script->lines[index], "frame %u %llu %d %x %d", &frame, &consumed, &scroll, &guest, &focused) < 4)
        {
            continue;
        }
        chrome.focused = focused;
        term_select select = {0};
        const char* selected = strrchr(script->lines[index], ' ');
        if (selected)
        {
            sscanf(
                selected + 1,
                "%lld,%d-%lld,%d",
                &select.from.line,
                &select.from.col,
                &select.to.line,
                &select.to.col
            );
        }
        if (consumed > stream_length || consumed < fed)
        {
            printf(
                "frame %u consumed=%llu outside the reported stream (%zu bytes, %llu fed)\n",
                frame,
                consumed,
                stream_length,
                fed
            );
            ++failures;
            continue;
        }
        vt_write(&term, stream + fed, (size_t)(consumed - fed));
        fed = consumed;
        view.blink_off = strstr(script->lines[index], " blink=off ") != NULL;
        char reply[VT_REPLIES];
        vt_take_response(&term, reply, sizeof(reply));
        term_view_draw(&view, &term, scroll, &select, &canvas, term.title[0] ? term.title : NULL);
        if (find)
        {
            if (draw_find(find, &view, &term, &canvas, scroll, select))
            {
                return 2;
            }
            find = NULL;
        }
        const char* warning = strstr(script->lines[index], " warning=");
        if (warning && atoi(warning + 9))
        {
            const char* message =
                atoi(warning + 9) == 1 + GUI_LOCALE_ZH ? TERM_CLOSE_WARNING_ZH : TERM_CLOSE_WARNING_EN;
            gui_chrome_status(&chrome, &canvas, canvas.width, canvas.height, message);
        }
        uint32_t digest = gui_canvas_digest(&canvas);
        int match = digest == guest;
        failures += !match;
        ++frames;
        printf("frame %u reference=0x%08x guest=0x%08x %s\n", frame, digest, guest, match ? "match" : "MISMATCH");
    }
    for (int row = 0; row < rows; ++row)
    {
        char text[VT_ROW_BYTES], hex[2 * VT_ROW_BYTES];
        int wide[VT_MAX_COLS], wide_count;
        size_t length = vt_row_text(&term, 0, row, text, sizeof(text), wide, VT_MAX_COLS, &wide_count);
        gui_hex(hex, text, length);
        printf("row %d %s wide=", row, hex);
        for (int item = 0; item < wide_count; ++item)
        {
            printf("%s%d", item ? "," : "", wide[item]);
        }
        printf("%s\n", wide_count ? "" : "-");
    }
    write_ppm(&canvas);
    printf(
        "terminal frames=%d failures=%d cell=%dx%d window=%dx%d\n",
        frames,
        failures,
        view.cell_width,
        view.cell_height,
        view.width,
        view.height
    );
    free(pixels);
    free(stream);
    free(default_title);
    vt_free(&term);
    gui_chrome_close(&chrome);
    return failures ? 1 : 0;
}

struct replay
{
    const struct line_list* script;
    size_t next_io;
    gui_io_work pending;
    int failed;
};

static int defer(void* context, gui_io_work work)
{
    struct replay* replay = context;
    if (replay->pending.run)
    {
        replay->failed = 1;
        return EBUSY;
    }
    replay->pending = work;
    return 0;
}

static gui_io_queue replay_queue(struct replay* replay)
{
    for (size_t i = 1; i < replay->script->count; ++i)
    {
        if (!strcmp(replay->script->lines[i], "async"))
        {
            return (gui_io_queue){.submit = defer, .context = replay};
        }
    }
    return (gui_io_queue){0};
}

static int io_line(const char* line)
{
    static const char* const kinds[] = {"load ", "save ", "copy ", "list ", "op ", "size ", "read "};
    for (size_t index = 0; index < sizeof(kinds) / sizeof(kinds[0]); ++index)
    {
        if (!strncmp(line, kinds[index], strlen(kinds[index])))
        {
            return 1;
        }
    }
    return 0;
}

/* The next file result in report order; `kind` must match. */
static const char* next_io(struct replay* replay, const char* kind)
{
    size_t length = strlen(kind);
    for (; replay->next_io < replay->script->count; ++replay->next_io)
    {
        const char* line = replay->script->lines[replay->next_io];
        if (!io_line(line))
        {
            continue;
        }
        ++replay->next_io;
        if (strncmp(line, kind, length) || line[length] != ' ')
        {
            printf("io order differs: wanted %s, the guest reported %s\n", kind, line);
            replay->failed = 1;
            return NULL;
        }
        return line + length + 1;
    }
    printf("io %s missing from the guest's report\n", kind);
    replay->failed = 1;
    return NULL;
}

static int result_and_payload(struct replay* replay, const char* kind, unsigned char** bytes, size_t* length)
{
    const char* line = next_io(replay, kind);
    int result;
    if (!line || sscanf(line, "%d", &result) != 1)
    {
        return EIO;
    }
    if (result)
    {
        return result;
    }
    const char* payload = strchr(line, ' ');
    if (!payload || unhex(payload + 1, bytes, length))
    {
        return EIO;
    }
    return 0;
}

static int replay_load(void* context, const char* path, char** data, size_t* length)
{
    (void)path;
    unsigned char* bytes;
    int result = result_and_payload(context, "load", &bytes, length);
    if (!result)
    {
        *data = (char*)bytes;
    }
    return result;
}

static int replay_save(void* context, const char* path, const char* data, size_t length)
{
    (void)path, (void)data, (void)length;
    const char* line = next_io(context, "save");
    int result;
    return line && sscanf(line, "%d", &result) == 1 ? result : EIO;
}

static int replay_op(void* context)
{
    const char* line = next_io(context, "op");
    int result;
    return line && sscanf(line, "%d", &result) == 1 ? result : EIO;
}

/* The worker callback takes only the request. There is one Files window per script. */
static struct replay file_results;

static void replay_execute(files_request* request)
{
    request->error = replay_op(&file_results);
}

static int replay_name(const char* hex, char* name, size_t capacity)
{
    unsigned char* bytes;
    size_t size;
    if (unhex(hex, &bytes, &size))
    {
        return -1;
    }
    if (size < capacity)
    {
        memcpy(name, bytes, size + 1);
    }
    free(bytes);
    return size < capacity ? 0 : -1;
}

static int replay_mkdir(void* c, const char* a)
{
    (void)a;
    return replay_op(c);
}

static int replay_open(void* c, const char* a)
{
    (void)a;
    return replay_op(c);
}

static int replay_list(void* context, const char* path, files_entry** entries, size_t* count)
{
    unsigned char* bytes;
    size_t length;
    int result = result_and_payload(context, "list", &bytes, &length);
    if (result)
    {
        return result;
    }
    size_t capacity = 16, used = 0;
    files_entry* out = calloc(capacity, sizeof(*out));
    for (char* line = (char*)bytes; line && *line;)
    {
        char* end = strchr(line, '\n');
        if (end)
        {
            *end = 0;
        }
        char kind;
        unsigned long long size;
        int name_at = 0;
        if (sscanf(line, "%c %llu%n", &kind, &size, &name_at) == 2 && line[name_at] == ' ')
        {
            ++name_at; /* Leading spaces belong to the name. */
            if (used == capacity)
            {
                out = realloc(out, (capacity *= 2) * sizeof(*out));
            }
            memset(&out[used], 0, sizeof(out[used]));
            out[used].directory = kind == 'd';
            out[used].link = kind == 'l';
            out[used].size = size;
            if (!strcmp(path, FILES_TRASH))
            {
                char* split = strchr(line + name_at, ' ');
                if (!split || (size_t)(split - (line + name_at)) >= sizeof(out[used].record))
                {
                    free(bytes);
                    free(out);
                    return EIO;
                }
                *split = 0;
                strcpy(out[used].record, line + name_at);
                name_at = (int)(split + 1 - line);
            }
            snprintf(out[used].name, sizeof(out[used].name), "%s", line + name_at);
            ++used;
        }
        line = end ? end + 1 : NULL;
    }
    free(bytes);
    *entries = out;
    *count = used;
    return 0;
}

static int replay_size(void* context, const char* path, unsigned long long* size, logs_identity* identity)
{
    (void)path;
    const char* line = next_io(context, "size");
    int result;
    int fields = line ? sscanf(
                            line,
                            "%d %llu %llu,%llu,%llu,%lld,%lld",
                            &result,
                            size,
                            &identity->device,
                            &identity->inode,
                            &identity->generation,
                            &identity->seconds,
                            &identity->nanoseconds
                        )
                      : 0;
    if (fields != 2 && fields != 7)
    {
        return EIO;
    }
    return result;
}

static int replay_read(void* context, const char* path, char** data, size_t* length)
{
    (void)path;
    unsigned char* bytes;
    int result = result_and_payload(context, "read", &bytes, length);
    if (!result)
    {
        *data = (char*)bytes;
    }
    return result;
}

/* One replayed application: its state and the calls the events map to. */
struct target
{
    void* state;
    gui_ui* ui;
    calculator* calc;
    editor* ed;
    files_app* files;
    viewer* picture;
    struct replay* replay;
    void (*key)(void* state, const gui_key* key);
    void (*button)(void* state, int x, int y, unsigned button, int pressed);
    void (*wheel)(void* state, int x, int y, int steps);
    void (*motion)(void* state, int x, int y);
    void (*paste)(void* state, const char* text, size_t length);
    void (*paste_failed)(void* state, int error);
    void (*text)(void* state, const gui_text_edit* edit);
    void (*sample)(void* state, const char* text, size_t length);
    void (*tick)(void* state);
    void (*select)(void* state, int source);
    void (*open)(void* state, const char* path);
    void (*draw)(void* state, gui_canvas* canvas);
    const char* (*describe)(void* state);
    gui_chrome* chrome; /* its focused flag follows each frame's report */
};

/* The header of an application script: "KIND W H F TITLEHEX"; opens the
 * UI faces and the chrome with the display name the guest reported. */
static int open_app(
    const char* header,
    const char* kind,
    const char* font_dir,
    int* width,
    int* height,
    gui_fontset** fonts,
    gui_chrome* chrome
)
{
    char format[32];
    int size, title_at = 0;
    snprintf(format, sizeof(format), "%s %%d %%d %%d %%n", kind);
    if (sscanf(header, format, width, height, &size, &title_at) != 3 || !title_at)
    {
        return 2;
    }
    unsigned char* title;
    size_t length;
    if (unhex(header + title_at, &title, &length))
    {
        return 2;
    }
    *fonts = gui_chrome_open_app(chrome, font_dir, (const char*)title, GUI_FACE_UI, size);
    free(title);
    return *fonts ? 0 : 2;
}

static int replay_events(
    const struct line_list* script,
    const struct target* target,
    int width,
    int height,
    const char* label
)
{
    uint32_t* pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, width, height, width);
    /* A frame is reported after its presentation, which may follow later
     * input: apply the events in order up to the count each frame drew.
     * "open" lines precede every event. */
    size_t next = 1;
    unsigned events = 0;
    int failures = 0, frames = 0;
    size_t members = 0;
    for (size_t index = 1; index < script->count; ++index)
    {
        unsigned frame, wanted, guest;
        int focused = 1;
        if (sscanf(script->lines[index], "frame %u %u %x %d", &frame, &wanted, &guest, &focused) < 3)
        {
            continue;
        }
        if (target->chrome)
        {
            target->chrome->focused = focused;
        }
        for (;;)
        {
            while (next < script->count && !strncmp(script->lines[next], "open ", 5))
            {
                unsigned char* path;
                size_t length;
                if (!target->open || unhex(script->lines[next++] + 5, &path, &length))
                {
                    return 2;
                }
                target->open(target->state, (const char*)path);
                free(path);
            }
            if (events >= wanted || next >= script->count)
            {
                break;
            }
            const char* line = script->lines[next++];
            unsigned code, mods, button;
            int pressed, x, y, steps, source;
            files_request* request = target->files ? &target->files->request : NULL;
            if (sscanf(line, "key %u %u %d", &code, &mods, &pressed) == 3)
            {
                gui_key key;
                gui_key_translate(code, mods, pressed, &key);
                target->key(target->state, &key);
                ++events;
            }
            else if (sscanf(line, "button %u %d %d %d", &button, &pressed, &x, &y) == 4)
            {
                target->button(target->state, x, y, button, pressed);
                ++events;
            }
            else if (target->ed && !strcmp(line, "refresh"))
            {
                editor_disk_changed(target->ed);
                ++events;
            }
            else if (request && !strncmp(line, "reveal ", 7))
            {
                if (replay_name(line + 7, request->name, sizeof(request->name)))
                {
                    return 2;
                }
            }
            else if (request && !strncmp(line, "batch ", 6))
            {
                unsigned long long left;
                if (sscanf(
                        line,
                        "batch %zu %zu %zu %zu %llu %n",
                        &request->next,
                        &request->completed,
                        &request->kept,
                        &request->gone,
                        &left,
                        &x
                    ) != 5
                    || request->next > request->batch.count || request->completed > request->next
                    || request->kept > request->next || replay_name(line + x, request->name, sizeof(request->name)))
                {
                    return 2;
                }
                request->left = left;
            }
            else if (request && !strncmp(line, "owner ", 6))
            {
                unsigned long long bytes;
                if (sscanf(line, "owner %u %u %llu", &code, &mods, &bytes) != 3)
                {
                    return 2;
                }
                request->info.st_uid = code;
                request->info.st_mode = mods;
                request->bytes = bytes;
            }
            else if (request && sscanf(line, "preview %zu", &members) == 1)
            {
                if (request->operation != FILES_OPEN || request->archived || members > ARC_COUNT)
                {
                    return 2;
                }
                request->preview.entries = calloc(members, sizeof(arc_entry));
                if (members && !request->preview.entries)
                {
                    return 2;
                }
                request->archived = 1;
            }
            else if (request && !strncmp(line, "member ", 7))
            {
                if (!members)
                {
                    return 2;
                }
                arc_entry* e = &request->preview.entries[request->preview.count++];
                if (sscanf(line, "member %d %zu %n", &e->directory, &e->size, &x) != 2
                    || replay_name(line + x, e->name, sizeof(e->name)))
                {
                    return 2;
                }
                --members;
            }
            else if (target->files && sscanf(line, "place %u %n", &code, &x) == 1 && code < FILES_PLACES)
            {
                unsigned char* path;
                size_t length;
                if (unhex(line + x, &path, &length) || length >= FILES_PATH_MAX)
                {
                    return 2;
                }
                files_places* places = &target->files->request.places;
                memcpy(places->paths[code], path, length + 1);
                places->count = code + 1;
                free(path);
            }
            else if (target->files && !strncmp(line, "cwd ", 4))
            {
                unsigned char* path;
                size_t length;
                if (unhex(line + 4, &path, &length) || length >= FILES_PATH_MAX)
                {
                    return 2;
                }
                memcpy(target->files->request.cwd, path, length + 1);
                free(path);
            }
            else if (target->files && sscanf(line, "progress %u", &code) == 1)
            {
                target->files->progress = code;
                ++events;
            }
            else if (target->files && !strcmp(line, "refresh"))
            {
                files_refresh(target->files);
                ++events;
            }
            else if (target->replay && !strcmp(line, "complete"))
            {
                gui_io_work work = target->replay->pending;
                if (!work.run || members)
                {
                    return 2;
                }
                target->replay->pending = (gui_io_work){0};
                work.run(work.data);
                work.done(work.data, 0);
                ++events;
            }
            else if (!strcmp(line, "cancel"))
            {
                if (target->files)
                {
                    files_pointer_cancel(target->files);
                }
                else if (target->picture)
                {
                    viewer_cancel(target->picture);
                }
                else
                {
                    gui_ui_pointer_cancel(target->ui);
                }
                ++events;
            }
            else if (target->files && !strcmp(line, "blur"))
            {
                target->files->mods = 0;
                files_pointer_cancel(target->files);
                ++events;
            }
            else if (target->ed && !strcmp(line, "blur"))
            {
                editor_focus(target->ed, 0);
                ++events;
            }
            else if (target->calc && !strcmp(line, "close"))
            {
                calc_close(target->calc);
                ++events;
            }
            else if (target->files && !strcmp(line, "close"))
            {
                files_request_quit(target->files);
                ++events;
            }
            else if (target->ed && !strcmp(line, "close"))
            {
                editor_request_quit(target->ed);
                ++events;
            }
            else if (target->wheel && sscanf(line, "wheel %d %d %d", &steps, &x, &y) == 3)
            {
                target->wheel(target->state, x, y, steps);
                ++events;
            }
            else if (target->motion && sscanf(line, "motion %d %d", &x, &y) == 2)
            {
                target->motion(target->state, x, y);
                ++events;
            }
            else if (target->paste && !strncmp(line, "paste ", 6))
            {
                unsigned char* text;
                size_t length;
                if (unhex(line + 6, &text, &length))
                {
                    return 2;
                }
                target->paste(target->state, (const char*)text, length);
                free(text);
                ++events;
            }
            else if (target->paste_failed && sscanf(line, "pastefail %d", &x) == 1)
            {
                target->paste_failed(target->state, x);
                ++events;
            }
            else if (target->text && !strncmp(line, "text ", 5))
            {
                gui_text_edit edit;
                unsigned char* owned[2];
                if (read_edit(line + 5, &edit, owned))
                {
                    return 2;
                }
                target->text(target->state, &edit);
                free_edit(owned);
                ++events;
            }
            else if (target->sample && !strncmp(line, "sample ", 7))
            {
                unsigned char* text;
                size_t length;
                if (unhex(line + 7, &text, &length))
                {
                    return 2;
                }
                target->sample(target->state, (const char*)text, length);
                free(text);
                ++events;
            }
            else if (target->tick && !strcmp(line, "tick"))
            {
                target->tick(target->state);
                ++events;
            }
            else if (target->select && sscanf(line, "select %d", &source) == 1)
            {
                target->select(target->state, source);
                ++events;
            }
        }
        if (wanted != events)
        {
            printf("frame %u drew after %u events, the replay has %u\n", frame, wanted, events);
            ++failures;
            continue;
        }
        target->draw(target->state, &canvas);
        if (target->calc)
        {
            target->calc->shown = target->calc->warning;
        }
        if (target->ed)
        {
            target->ed->quit_shown = editor_drawn_warning(target->ed, &canvas);
        }
        uint32_t digest = gui_canvas_digest(&canvas);
        int match = digest == guest;
        failures += !match;
        ++frames;
        printf(
            "frame %u reference=0x%08x guest=0x%08x %s %s\n",
            frame,
            digest,
            guest,
            target->describe(target->state),
            match ? "match" : "MISMATCH"
        );
    }
    write_ppm(&canvas);
    printf("%s frames=%d failures=%d\n", label, frames, failures);
    free(pixels);
    return failures;
}

static char description[128];

static void picture_key(void* state, const gui_key* key)
{
    viewer_key(state, key);
}

static void picture_button(void* state, int x, int y, unsigned b, int pressed)
{
    viewer_button(state, x, y, b, pressed);
}

static void picture_wheel(void* state, int x, int y, int steps)
{
    viewer_wheel(state, x, y, steps);
}

static void picture_motion(void* state, int x, int y)
{
    viewer_motion(state, x, y);
}

static void picture_draw(void* state, gui_canvas* canvas)
{
    viewer_draw(state, canvas);
}

static void picture_open(void* state, const char* path)
{
    viewer* v = state;
    snprintf(v->path, sizeof(v->path), "%s", path);
    v->message = gui_text("Loading…", "正在加载…");
}

static const char* picture_description(void* state)
{
    viewer* v = state;
    snprintf(description, sizeof(description), "turns=%d zoom=%d", v->turns, v->zoom);
    return description;
}

static void picture_sample(void* state, const char* data, size_t length)
{
    viewer* v = state;
    image_free(&v->picture);
    if (!image_decode(&v->picture, data, length))
    {
        v->message = NULL;
        v->turns = 0;
        viewer_command(v, FIT);
    }
}

static int run_viewer(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    static gui_chrome chrome;
    static viewer v;
    if (open_app(script->lines[0], "viewer", font_dir, &width, &height, &fonts, &chrome)
        || viewer_init(&v, &chrome, width, height))
    {
        return 2;
    }
    struct target target = {
        .state = &v,
        .ui = &v.ui,
        .picture = &v,
        .key = picture_key,
        .button = picture_button,
        .motion = picture_motion,
        .wheel = picture_wheel,
        .open = picture_open,
        .draw = picture_draw,
        .describe = picture_description,
        .sample = picture_sample,
        .chrome = &chrome
    };
    int failures = replay_events(script, &target, width, height, "viewer");
    image_free(&v.picture);
    gui_ui_free(&v.ui);
    gui_chrome_close(&chrome);
    return failures ? 1 : 0;
}

static void ed_key(void* s, const gui_key* k)
{
    editor_key(s, k);
}

static void ed_button(void* s, int x, int y, unsigned b, int p)
{
    editor_pointer_button(s, x, y, b, p);
}

static void ed_wheel(void* s, int x, int y, int n)
{
    editor_wheel(s, x, y, n);
}

static void ed_motion(void* s, int x, int y)
{
    editor_pointer_motion(s, x, y);
}

/* A cut depends on the reported copy result. */
static int replay_clipboard_copy(void* context, const char* text, size_t length)
{
    (void)text, (void)length;
    const char* result = next_io(context, "copy");
    return result && !strcmp(result, "0") ? 0 : -1;
}

/* The paste answer comes as an event. */
static void replay_ask(void* context)
{
    (void)context;
}

static const char* package_description(void* state)
{
    struct packages* p = state;
    return p->page == READING ? "reading" : "browse";
}

static int run_packages(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    gui_chrome chrome;
    struct packages p;
    if (open_app(script->lines[0], "packages", font_dir, &width, &height, &fonts, &chrome)
        || packages_init(&p, &chrome))
    {
        return 2;
    }
    struct target target = {
        .state = &p,
        .ui = &p.ui,
        .chrome = &chrome,
        .draw = packages_draw,
        .key = packages_key,
        .button = packages_button,
        .wheel = packages_wheel,
        .sample = packages_record,
        .select = packages_finish,
        .describe = package_description
    };
    int failures = replay_events(script, &target, width, height, "packages");
    packages_free(&p);
    gui_chrome_close(&chrome);
    return failures ? 1 : 0;
}

static const char* calc_description(void* state)
{
    calculator* calc = state;
    return calc->plain;
}

static int run_calc(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    static gui_chrome chrome;
    static calculator calc;
    if (open_app(script->lines[0], "calc", font_dir, &width, &height, &fonts, &chrome)
        || calc_init(&calc, fonts, &chrome, width, height))
    {
        return 2;
    }
    struct replay replay = {.script = script};
    struct target target = {
        .state = &calc,
        .calc = &calc,
        .ui = &calc.ui,
        .key = calc_key,
        .button = calc_button,
        .wheel = calc_wheel,
        .draw = calc_draw,
        .describe = calc_description,
        .chrome = &chrome,
        .motion = calc_motion,
        .paste = calc_paste,
        .paste_failed = calc_paste_failed,
        .text = calc_text
    };
    calc.ui.clipboard = (gui_clipboard){.copy = replay_clipboard_copy, .paste = replay_ask, .context = &replay};
    int failures = replay_events(script, &target, width, height, "calc");
    gui_ui_free(&calc.ui);
    gui_chrome_close(&chrome);
    return failures || replay.failed ? 1 : 0;
}

static void ed_paste(void* s, const char* text, size_t length)
{
    editor_paste(s, text, length);
}

static void ed_paste_failed(void* s, int error)
{
    editor_paste_failed(s, error);
}

static void ed_text(void* s, const gui_text_edit* edit)
{
    editor_text_edit(s, edit);
}

static void ed_open(void* s, const char* path)
{
    editor_open(s, path);
}

static void ed_tick(void* s)
{
    editor_syntax_step(s);
}

static void ed_draw(void* s, gui_canvas* c)
{
    editor_draw(s, c);
}

static const char* ed_describe(void* s)
{
    editor* ed = s;
    snprintf(description, sizeof(description), "bytes=%zu fnv=0x%08x", ed->length, gui_fnv1a(ed->data, ed->length));
    return description;
}

static int run_editor(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    static gui_chrome chrome;
    if (open_app(script->lines[0], "editor", font_dir, &width, &height, &fonts, &chrome))
    {
        return 2;
    }
    struct replay replay = {.script = script};
    editor_io io = {.load = replay_load, .save = replay_save, .context = &replay};
    io.queue = replay_queue(&replay);
    static editor ed;
    if (editor_init(&ed, fonts, &chrome, &io, width, height))
    {
        return 2;
    }
    int recent = 0;
    for (size_t i = 1; i < script->count && recent < EDITOR_RECENT; ++i)
    {
        size_t offset, length;
        int start = 0;
        unsigned char* path;
        if (sscanf(script->lines[i], "recent %zu %n", &offset, &start) != 1 || !start)
        {
            continue;
        }
        if (unhex(script->lines[i] + start, &path, &length) || length >= sizeof(ed.recent[0].path))
        {
            return 2;
        }
        strcpy(ed.recent[recent].path, (const char*)path);
        ed.recent[recent++].caret = offset;
        free(path);
    }
    struct target target = {
        .replay = &replay,
        .state = &ed,
        .ui = &ed.ui,
        .ed = &ed,
        .key = ed_key,
        .button = ed_button,
        .wheel = ed_wheel,
        .open = ed_open,
        .tick = ed_tick,
        .draw = ed_draw,
        .describe = ed_describe,
        .chrome = &chrome,
        .motion = ed_motion,
        .paste = ed_paste,
        .paste_failed = ed_paste_failed,
        .text = ed_text
    };
    ed.ui.clipboard = (gui_clipboard){.copy = replay_clipboard_copy, .paste = replay_ask, .context = &replay};
    int failures = replay_events(script, &target, width, height, "editor");
    printf("editor io_failed=%d\n", replay.failed);
    editor_free(&ed);
    gui_chrome_close(&chrome);
    return failures || replay.failed ? 1 : 0;
}

static void fm_key(void* s, const gui_key* k)
{
    files_key(s, k);
}

static void fm_button(void* s, int x, int y, unsigned b, int p)
{
    files_pointer_button(s, x, y, b, p);
}

static void fm_wheel(void* s, int x, int y, int n)
{
    files_wheel(s, x, y, n);
}

static void fm_motion(void* s, int x, int y)
{
    files_pointer_motion(s, x, y);
}

static void fm_paste(void* s, const char* text, size_t length)
{
    files_paste(s, text, length);
}

static void fm_text(void* s, const gui_text_edit* edit)
{
    files_text_edit(s, edit);
}

static void fm_open(void* s, const char* path)
{
    files_chdir(s, path);
}

static void fm_draw(void* s, gui_canvas* c)
{
    files_draw(s, c);
}

static const char* fm_describe(void* s)
{
    files_app* app = s;
    snprintf(description, sizeof(description), "entries=%zu selected=%d", app->count, app->list->selected);
    return description;
}

static int run_files(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    static gui_chrome chrome;
    if (open_app(script->lines[0], "files", font_dir, &width, &height, &fonts, &chrome))
    {
        return 2;
    }
    file_results = (struct replay){.script = script};
    files_io io = {
        .list = replay_list,
        .execute = replay_execute,
        .mkdir = replay_mkdir,
        .open = replay_open,
        .context = &file_results
    };
    io.queue = replay_queue(&file_results);
    static files_app app;
    if (files_init(&app, fonts, &chrome, &io, width, height))
    {
        return 2;
    }
    struct target target = {
        .replay = &file_results,
        .state = &app,
        .ui = &app.ui,
        .key = fm_key,
        .files = &app,
        .button = fm_button,
        .wheel = fm_wheel,
        .open = fm_open,
        .draw = fm_draw,
        .describe = fm_describe,
        .chrome = &chrome,
        .motion = fm_motion,
        .paste = fm_paste,
        .text = fm_text
    };
    app.ui.clipboard = (gui_clipboard){.copy = replay_clipboard_copy, .paste = replay_ask, .context = &file_results};
    int failures = replay_events(script, &target, width, height, "files");
    printf("files io_failed=%d\n", file_results.failed);
    files_free(&app);
    gui_chrome_close(&chrome);
    return failures || file_results.failed ? 1 : 0;
}

static void lg_key(void* s, const gui_key* k)
{
    logs_key(s, k);
}

static void lg_button(void* s, int x, int y, unsigned b, int p)
{
    logs_pointer_button(s, x, y, b, p);
}

static void lg_wheel(void* s, int x, int y, int n)
{
    logs_wheel(s, x, y, n);
}

static void lg_tick(void* s)
{
    logs_tick(s);
}

static void lg_select(void* s, int source)
{
    logs_select(s, source);
}

static void lg_open(void* s, const char* path)
{
    logs_add_file(s, path);
}

static void lg_draw(void* s, gui_canvas* c)
{
    logs_draw(s, c);
}

static const char* lg_describe(void* s)
{
    logs_app* app = s;
    snprintf(description, sizeof(description), "source=%d lines=%d", app->current, app->line_count);
    return description;
}

static void log_motion(void* s, int x, int y)
{
    gui_ui_pointer_motion(&((logs_app*)s)->ui, x, y);
}

static void log_edit(void* s, const gui_text_edit* edit)
{
    logs_text_edit(s, edit);
}

static void log_paste(void* s, const char* text, size_t length)
{
    logs_paste(s, text, length);
}

static int run_logs(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    static gui_chrome chrome;
    if (open_app(script->lines[0], "logs", font_dir, &width, &height, &fonts, &chrome))
    {
        return 2;
    }
    struct replay replay = {.script = script};
    logs_io io = {.size = replay_size, .read = replay_read, .context = &replay};
    io.queue = replay_queue(&replay);
    static logs_app app;
    if (logs_init(&app, fonts, &chrome, &io, width, height))
    {
        return 2;
    }
    struct target target = {
        .replay = &replay,
        .state = &app,
        .ui = &app.ui,
        .key = lg_key,
        .button = lg_button,
        .wheel = lg_wheel,
        .tick = lg_tick,
        .select = lg_select,
        .open = lg_open,
        .draw = lg_draw,
        .describe = lg_describe,
        .chrome = &chrome
    };
    target.motion = log_motion;
    target.text = log_edit;
    target.paste = log_paste;
    app.ui.clipboard = (gui_clipboard){.copy = replay_clipboard_copy, .paste = replay_ask, .context = &replay};
    int failures = replay_events(script, &target, width, height, "logs");
    printf("logs io_failed=%d\n", replay.failed);
    logs_free(&app);
    gui_chrome_close(&chrome);
    return failures || replay.failed ? 1 : 0;
}

static int replay_prefs_save(void* context, const char* key, const char* value)
{
    (void)key, (void)value;
    return replay_op(context);
}

static void pf_key(void* s, const gui_key* k)
{
    prefs_key(s, k);
}

static void pf_button(void* s, int x, int y, unsigned b, int p)
{
    prefs_pointer_button(s, x, y, b, p);
}

static void pf_wheel(void* s, int x, int y, int n)
{
    prefs_wheel(s, x, y, n);
}

static void pf_draw(void* s, gui_canvas* c)
{
    prefs_draw(s, c);
}

static const char* pf_describe(void* s)
{
    prefs_app* app = s;
    snprintf(description, sizeof(description), "names=%s locale=%d", app->plain ? "plain" : "fun", app->locale_mode);
    return description;
}

static int run_settings(const struct line_list* script, const char* font_dir)
{
    int width, height, style = 0;
    gui_fontset* fonts;
    static gui_chrome chrome;
    if (open_app(script->lines[0], "settings", font_dir, &width, &height, &fonts, &chrome))
    {
        return 2;
    }
    /* "style N [FUNHEX PLAINHEX]": the stored choice and the window's title
     * in each style, which the chrome shows as the toggle changes. */
    unsigned char* titles[2] = {NULL, NULL};
    for (size_t index = 1; index < script->count; ++index)
    {
        int at = 0;
        if (sscanf(script->lines[index], "style %d %n", &style, &at) < 1)
        {
            continue;
        }
        char fun[260], plain[260];
        size_t length;
        if (at && sscanf(script->lines[index] + at, "%259s %259s", fun, plain) == 2
            && (unhex(fun, &titles[0], &length) || unhex(plain, &titles[1], &length)))
        {
            return 2;
        }
        break;
    }
    struct replay replay = {.script = script};
    prefs_io io = {.save = replay_prefs_save, .context = &replay};
    static prefs_app app;
    /* The window's own language is the marker's highest part. */
    gui_names_configure(GUI_NAMES_PLAIN, style / 18 ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
    if (prefs_init(&app, fonts, &chrome, &io, width, height))
    {
        return 2;
    }
    prefs_set(&app, style % 2, style / 2 % 3, style / 6 % 3);
    if (titles[0] && titles[1])
    {
        prefs_titles(&app, (const char*)titles[0], (const char*)titles[1]);
    }
    free(titles[0]);
    free(titles[1]);
    struct target target = {
        .state = &app,
        .ui = &app.ui,
        .key = pf_key,
        .button = pf_button,
        .wheel = pf_wheel,
        .draw = pf_draw,
        .describe = pf_describe,
        .chrome = &chrome
    };
    int failures = replay_events(script, &target, width, height, "settings");
    printf("settings io_failed=%d\n", replay.failed);
    prefs_free(&app);
    gui_chrome_close(&chrome);
    return failures || replay.failed ? 1 : 0;
}

static int replay_kill(void* context, long pid, unsigned long long start, int signal)
{
    (void)pid, (void)start, (void)signal;
    return replay_op(context);
}

static void tm_key(void* s, const gui_key* k)
{
    tasks_key(s, k);
}

static void tm_button(void* s, int x, int y, unsigned b, int p)
{
    tasks_pointer_button(s, x, y, b, p);
}

static void tm_wheel(void* s, int x, int y, int n)
{
    tasks_wheel(s, x, y, n);
}

static void tm_motion(void* s, int x, int y)
{
    tasks_pointer_motion(s, x, y);
}

static void tm_paste(void* s, const char* text, size_t length)
{
    tasks_paste(s, text, length);
}

static void tm_sample(void* s, const char* text, size_t length)
{
    tasks_sample(s, text, length);
}

static void tm_draw(void* s, gui_canvas* c)
{
    tasks_draw(s, c);
}

static const char* tm_describe(void* s)
{
    tasks_app* app = s;
    snprintf(
        description,
        sizeof(description),
        "tasks=%d shown=%d selected=%ld",
        app->count,
        app->shown_count,
        app->selected
    );
    return description;
}

static int run_tasks(const struct line_list* script, const char* font_dir)
{
    int width, height;
    gui_fontset* fonts;
    static gui_chrome chrome;
    if (open_app(script->lines[0], "tasks", font_dir, &width, &height, &fonts, &chrome))
    {
        return 2;
    }
    struct replay replay = {.script = script};
    tasks_io io = {.kill = replay_kill, .context = &replay};
    static tasks_app app;
    if (tasks_init(&app, fonts, &chrome, &io, width, height))
    {
        return 2;
    }
    struct target target = {
        .state = &app,
        .ui = &app.ui,
        .key = tm_key,
        .button = tm_button,
        .wheel = tm_wheel,
        .draw = tm_draw,
        .describe = tm_describe,
        .chrome = &chrome,
        .motion = tm_motion,
        .paste = tm_paste,
        .sample = tm_sample
    };
    app.ui.clipboard = (gui_clipboard){.copy = replay_clipboard_copy, .paste = replay_ask, .context = &replay};
    int failures = replay_events(script, &target, width, height, "tasks");
    printf("tasks io_failed=%d\n", replay.failed);
    tasks_free(&app);
    gui_chrome_close(&chrome);
    return failures || replay.failed ? 1 : 0;
}

/* Replay only the chooser. The session picture never goes in a report. */
static const char* shot_description(void* state)
{
    struct shot_view* v = state;
    snprintf(description, sizeof(description), "mode=%d delay=%d", v->mode->selected, v->delay->selected);
    return description;
}

static int run_shot(const struct line_list* script, const char* fonts)
{
    static struct shot_view view;
    gui_chrome chrome;
    gui_fontset* face;
    int width, height;
    if (open_app(script->lines[0], "screenshot", fonts, &width, &height, &face, &chrome) || shot_init(&view, &chrome))
    {
        return 2;
    }
    struct target target = {
        .state = &view,
        .ui = &view.ui,
        .key = shot_key,
        .button = shot_button,
        .motion = shot_motion,
        .draw = shot_draw,
        .describe = shot_description,
        .chrome = &chrome
    };
    int failures = replay_events(script, &target, width, height, "screenshot");
    gui_ui_free(&view.ui);
    gui_chrome_close(&chrome);
    return failures ? 1 : 0;
}

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4)
    {
        fprintf(stderr, "usage: reference SCRIPT FONT_DIR [PPM]\n");
        return 2;
    }
    ppm_path = argc == 4 ? argv[3] : NULL;
    struct line_list script = {0};
    if (read_lines(argv[1], &script) || script.count == 0)
    {
        fprintf(stderr, "reference: cannot read %s\n", argv[1]);
        return 2;
    }
    /* The language the program opened with; "settings" has its own in "style". */
    int language = 0;
    for (size_t index = 1; index < script.count && sscanf(script.lines[index], "language %d", &language) != 1; ++index)
        ;
    gui_names_configure(GUI_NAMES_PLAIN, language ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
    int status = !strncmp(script.lines[0], "terminal ", 9)      ? run_terminal(&script, argv[2])
                 : !strncmp(script.lines[0], "editor ", 7)      ? run_editor(&script, argv[2])
                 : !strncmp(script.lines[0], "viewer ", 7)      ? run_viewer(&script, argv[2])
                 : !strncmp(script.lines[0], "files ", 6)       ? run_files(&script, argv[2])
                 : !strncmp(script.lines[0], "packages ", 9)    ? run_packages(&script, argv[2])
                 : !strncmp(script.lines[0], "calc ", 5)        ? run_calc(&script, argv[2])
                 : !strncmp(script.lines[0], "logs ", 5)        ? run_logs(&script, argv[2])
                 : !strncmp(script.lines[0], "screenshot ", 11) ? run_shot(&script, argv[2])
                 : !strncmp(script.lines[0], "tasks ", 6)       ? run_tasks(&script, argv[2])
                 : !strncmp(script.lines[0], "settings ", 9)    ? run_settings(&script, argv[2])
                                                                : 2;
    for (size_t index = 0; index < script.count; ++index)
    {
        free(script.lines[index]);
    }
    free(script.lines);
    return status;
}
