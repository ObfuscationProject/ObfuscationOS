/*
 * The hosted reference renderer (scope=model): replays what a guest
 * terminal or editor reported and recomputes every frame's digest with the
 * same toolkit and application cores built for the host.
 *
 *   reference SCRIPT FONT_DIR [PPM]
 *
 * SCRIPT (scripts/test_desktop_apps.py writes it from the guest's markers):
 *   terminal COLS ROWS FONT_SIZE          then
 *   pty HEX                               every chunk the guest read, in order
 *   frame N CONSUMED VIEW DIGEST          every presented frame
 * or
 *   editor WIDTH HEIGHT FONT_SIZE         then
 *   open PATH_HEX
 *   load RESULT DATA_HEX|-  /  save RESULT     file results, in order
 *   key CODE MODS PRESSED / button B PRESSED X Y / wheel S X Y
 *   frame N EVENTS DIGEST
 *
 * Output: one line per frame, `frame N reference=0x... guest=0x... match`
 * (or `MISMATCH`), and for the terminal the rows of the last frame as
 * `row R HEX wide=...`. With PPM, the last frame is written there as a
 * binary PPM, which the guest gate compares with QEMU's screendump of the
 * window. Exit status 1 when a frame differs.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "gui.h"
#include "view.h"
#include "vt.h"

static int unhex(const char *text, unsigned char **out, size_t *length)
{
    size_t digits = strlen(text);
    if (!strcmp(text, "-")) {
        *out = calloc(1, 1);
        *length = 0;
        return *out ? 0 : -1;
    }
    if (digits % 2)
        return -1;
    unsigned char *data = malloc(digits / 2 + 1);
    if (!data)
        return -1;
    for (size_t index = 0; index < digits / 2; ++index) {
        unsigned value;
        if (sscanf(text + 2 * index, "%2x", &value) != 1) {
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

struct line_list {
    char **lines;
    size_t count;
};

static int read_lines(const char *path, struct line_list *list)
{
    FILE *stream = fopen(path, "r");
    if (!stream)
        return -1;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t got;
    while ((got = getline(&line, &capacity, stream)) >= 0) {
        while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r'))
            line[--got] = 0;
        char **next = realloc(list->lines, (list->count + 1) * sizeof(*next));
        if (!next)
            return -1;
        list->lines = next;
        list->lines[list->count++] = strdup(line);
    }
    free(line);
    fclose(stream);
    return 0;
}

static const char *ppm_path;

static void write_ppm(const gui_canvas *canvas)
{
    if (!ppm_path)
        return;
    FILE *stream = fopen(ppm_path, "wb");
    if (!stream)
        return;
    fprintf(stream, "P6\n%d %d\n255\n", canvas->width, canvas->height);
    for (int y = 0; y < canvas->height; ++y)
        for (int x = 0; x < canvas->width; ++x) {
            uint32_t pixel = canvas->pixels[(size_t)y * (size_t)canvas->stride + (size_t)x];
            unsigned char rgb[3] = {(unsigned char)(pixel >> 16), (unsigned char)(pixel >> 8), (unsigned char)pixel};
            fwrite(rgb, 1, 3, stream);
        }
    fclose(stream);
}

static int run_terminal(const struct line_list *script, const char *font_dir)
{
    int cols, rows, size;
    if (sscanf(script->lines[0], "terminal %d %d %d", &cols, &rows, &size) != 3)
        return 2;
    unsigned char *stream = NULL;
    size_t stream_length = 0;
    for (size_t index = 1; index < script->count; ++index) {
        if (strncmp(script->lines[index], "pty ", 4))
            continue;
        unsigned char *chunk;
        size_t length;
        if (unhex(script->lines[index] + 4, &chunk, &length))
            return 2;
        unsigned char *next = realloc(stream, stream_length + length + 1);
        if (!next)
            return 2;
        stream = next;
        memcpy(stream + stream_length, chunk, length);
        stream_length += length;
        free(chunk);
    }
    gui_fontset *ui = gui_open_ui_fonts(font_dir, 14), *mono = gui_open_mono_fonts(font_dir, size);
    if (!ui || !mono) {
        fprintf(stderr, "reference: fonts: %s\n", strerror(errno));
        return 2;
    }
    vt term;
    term_view view;
    if (vt_init(&term, cols, rows))
        return 2;
    term_view_init(&view, ui, mono, cols, rows);
    uint32_t *pixels = calloc((size_t)view.width * (size_t)view.height, sizeof(uint32_t));
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, view.width, view.height, view.width);
    unsigned long long fed = 0;
    int failures = 0, frames = 0;
    for (size_t index = 1; index < script->count; ++index) {
        unsigned frame;
        unsigned long long consumed;
        int scroll;
        unsigned guest;
        if (sscanf(script->lines[index], "frame %u %llu %d %x", &frame, &consumed, &scroll, &guest) != 4)
            continue;
        if (consumed > stream_length || consumed < fed) {
            printf("frame %u consumed=%llu outside the reported stream (%zu bytes, %llu fed)\n", frame, consumed,
                   stream_length, fed);
            ++failures;
            continue;
        }
        vt_write(&term, stream + fed, (size_t)(consumed - fed));
        fed = consumed;
        char reply[128];
        vt_take_response(&term, reply, sizeof(reply));
        term_view_draw(&view, &term, scroll, &canvas, term.title[0] ? term.title : "Terminal");
        uint32_t digest = gui_canvas_digest(&canvas);
        int match = digest == guest;
        failures += !match;
        ++frames;
        printf("frame %u reference=0x%08x guest=0x%08x %s\n", frame, digest, guest, match ? "match" : "MISMATCH");
    }
    for (int row = 0; row < rows; ++row) {
        char text[VT_MAX_COLS * 4 + 1], hex[VT_MAX_COLS * 8 + 1];
        int wide[VT_MAX_COLS], wide_count;
        size_t length = vt_row_text(&term, 0, row, text, sizeof(text), wide, VT_MAX_COLS, &wide_count);
        gui_hex(hex, text, length);
        printf("row %d %s wide=", row, hex);
        for (int item = 0; item < wide_count; ++item)
            printf("%s%d", item ? "," : "", wide[item]);
        printf("%s\n", wide_count ? "" : "-");
    }
    write_ppm(&canvas);
    printf("terminal frames=%d failures=%d cell=%dx%d window=%dx%d\n", frames, failures, view.cell_width,
           view.cell_height, view.width, view.height);
    free(pixels);
    free(stream);
    vt_free(&term);
    gui_fontset_close(ui);
    gui_fontset_close(mono);
    return failures ? 1 : 0;
}

struct replay {
    const struct line_list *script;
    size_t next_io;
    int failed;
};

static const char *next_io(struct replay *replay, const char *kind)
{
    size_t length = strlen(kind);
    for (; replay->next_io < replay->script->count; ++replay->next_io) {
        const char *line = replay->script->lines[replay->next_io];
        if (!strncmp(line, "load ", 5) || !strncmp(line, "save ", 5)) {
            ++replay->next_io;
            if (strncmp(line, kind, length) || line[length] != ' ') {
                printf("io order differs: wanted %s, the guest reported %s\n", kind, line);
                replay->failed = 1;
                return NULL;
            }
            return line + length + 1;
        }
    }
    printf("io %s missing from the guest's report\n", kind);
    replay->failed = 1;
    return NULL;
}

static int replay_load(void *context, const char *path, char **data, size_t *length)
{
    (void)path;
    const char *line = next_io(context, "load");
    int result;
    char hex[4];
    if (!line || sscanf(line, "%d", &result) != 1)
        return EIO;
    const char *payload = strchr(line, ' ');
    if (result)
        return result;
    unsigned char *bytes;
    if (!payload || unhex(payload + 1, &bytes, length))
        return EIO;
    (void)hex;
    *data = (char *)bytes;
    return 0;
}

static int replay_save(void *context, const char *path, const char *data, size_t length)
{
    (void)path, (void)data, (void)length;
    const char *line = next_io(context, "save");
    int result;
    if (!line || sscanf(line, "%d", &result) != 1)
        return EIO;
    return result;
}

static int run_editor(const struct line_list *script, const char *font_dir)
{
    int width, height, size;
    if (sscanf(script->lines[0], "editor %d %d %d", &width, &height, &size) != 3)
        return 2;
    gui_fontset *fonts = gui_open_ui_fonts(font_dir, size);
    if (!fonts)
        return 2;
    struct replay replay = {.script = script};
    editor_io io = {.load = replay_load, .save = replay_save, .context = &replay};
    static editor ed;
    if (editor_init(&ed, fonts, &io, width, height))
        return 2;
    uint32_t *pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, width, height, width);
    /* A frame is reported after its presentation, which may follow later
     * input: apply the events in order up to the count each frame drew. */
    size_t next = 1;
    unsigned events = 0;
    int failures = 0, frames = 0;
    for (size_t index = 1; index < script->count; ++index) {
        unsigned frame, wanted, guest;
        if (sscanf(script->lines[index], "frame %u %u %x", &frame, &wanted, &guest) != 3)
            continue;
        while (events < wanted && next < script->count) {
            const char *line = script->lines[next++];
            unsigned code, mods, button;
            int pressed, x, y, steps;
            if (!strncmp(line, "open ", 5)) {
                unsigned char *path;
                size_t length;
                if (unhex(line + 5, &path, &length))
                    return 2;
                editor_open(&ed, (const char *)path);
                free(path);
            } else if (sscanf(line, "key %u %u %d", &code, &mods, &pressed) == 3) {
                gui_key key;
                gui_key_translate(code, mods, pressed, &key);
                editor_key(&ed, &key);
                ++events;
            } else if (sscanf(line, "button %u %d %d %d", &button, &pressed, &x, &y) == 4) {
                editor_pointer_button(&ed, x, y, button, pressed);
                ++events;
            } else if (sscanf(line, "wheel %d %d %d", &steps, &x, &y) == 3) {
                editor_wheel(&ed, x, y, steps);
                ++events;
            }
        }
        /* The initial open precedes every event. */
        while (next < script->count && !strncmp(script->lines[next], "open ", 5)) {
            unsigned char *path;
            size_t length;
            if (unhex(script->lines[next++] + 5, &path, &length))
                return 2;
            editor_open(&ed, (const char *)path);
            free(path);
        }
        if (wanted != events) {
            printf("frame %u drew after %u events, the replay has %u\n", frame, wanted, events);
            ++failures;
            continue;
        }
        editor_draw(&ed, &canvas);
        uint32_t digest = gui_canvas_digest(&canvas);
        int match = digest == guest;
        failures += !match;
        ++frames;
        printf("frame %u reference=0x%08x guest=0x%08x bytes=%zu fnv=0x%08x %s\n", frame, digest, guest, ed.length,
               gui_fnv1a(ed.data, ed.length), match ? "match" : "MISMATCH");
    }
    write_ppm(&canvas);
    printf("editor frames=%d failures=%d io_failed=%d\n", frames, failures, replay.failed);
    free(pixels);
    editor_free(&ed);
    gui_fontset_close(fonts);
    return failures || replay.failed ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: reference SCRIPT FONT_DIR [PPM]\n");
        return 2;
    }
    ppm_path = argc == 4 ? argv[3] : NULL;
    struct line_list script = {0};
    if (read_lines(argv[1], &script) || script.count == 0) {
        fprintf(stderr, "reference: cannot read %s\n", argv[1]);
        return 2;
    }
    int status = !strncmp(script.lines[0], "terminal ", 9) ? run_terminal(&script, argv[2])
                 : !strncmp(script.lines[0], "editor ", 7) ? run_editor(&script, argv[2]) : 2;
    for (size_t index = 0; index < script.count; ++index)
        free(script.lines[index]);
    free(script.lines);
    return status;
}
