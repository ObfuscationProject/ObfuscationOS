/*
 * Reference renderer of the input method's candidate window (hosted, no
 * Wayland): it replays the markers wlime prints with --trace through the same
 * engine and compares the digest of every frame.
 *
 *   ime_reference FONT_DIR DICTIONARY LEARNED|- [PPM] < LOG
 *
 * LEARNED is the learned file as wlime found it. Output: "frame I match|
 * MISMATCH ...", "frames=N mismatched=M events=E", and the last frame as PPM.
 */
#include "engine.h"
#include "panel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv)
{
    char *data, *learned, line[1024], commit[IME_COMMIT];
    size_t size;
    ime_dict dict;
    ime_learn learn;
    ime_engine engine;
    if (argc < 4 || gui_read_file(argv[2], 4u << 20, &data, &size) || ime_dict_open(&dict, data, size)
        || ime_learn_init(&learn) || ime_engine_init(&engine, &dict, &learn))
    {
        return 2;
    }
    if (strcmp(argv[3], "-"))
    {
        if (gui_read_file(argv[3], IME_LEARNED_FILE, &learned, &size) || ime_learn_parse(&learn, &dict, learned, size))
        {
            return 2;
        }
        free(learned);
    }
    ime_panel panel = {
        .fonts = gui_open_ui_fonts(argv[1], IME_FONT),
        .small = gui_open_ui_fonts(argv[1], OK_THEME_FONT_STATUS)
    };
    if (!panel.fonts || !panel.small)
    {
        return 2;
    }
    uint32_t* pixels = NULL;
    int frames = 0, mismatched = 0, width = 0, height = 0;
    unsigned events = 0;
    while (fgets(line, sizeof(line), stdin))
    {
        unsigned number, code, mods, digest;
        int pressed, value, wide, high, candidates, selected, at = 0;
        const char* start = strstr(line, "OK_IME ");
        if (!start)
        {
            continue;
        }
        commit[0] = 0;
        if (!strncmp(start, "OK_IME saved ", 13))
        {
            free(ime_learn_format(&learn, &dict, &size)); /* it renumbers the entries */
        }
        else if (sscanf(start, "OK_IME ev=%u %n", &number, &at) == 1 && at)
        {
            if (number != ++events)
            {
                printf("event %u is missing\n", events);
                return 2;
            }
            if (sscanf(start + at, "key=%u mods=%u pressed=%d", &code, &mods, &pressed) == 3)
            {
                gui_key key;
                gui_key_translate(code, mods, pressed, &key);
                ime_engine_key(&engine, &key, commit);
            }
            else if (sscanf(start + at, "choose=%d", &value) == 1)
            {
                ime_engine_choose(&engine, value, commit);
            }
            else if (sscanf(start + at, "turn=%d", &value) == 1)
            {
                const gui_key key = {.sym = value > 0 ? GUI_KEY_PAGE_DOWN : GUI_KEY_PAGE_UP, .pressed = 1};
                ime_engine_key(&engine, &key, commit);
            }
            else if (!strncmp(start + at, "toggle", 6))
            {
                ime_engine_toggle(&engine, commit);
            }
            else
            {
                ime_engine_reset(&engine);
            }
        }
        else if (
            sscanf(
                start,
                "OK_IME frame=%*u events=%u size=%dx%d candidates=%d selected=%d digest=0x%x",
                &number,
                &wide,
                &high,
                &candidates,
                &selected,
                &digest
            )
            == 6
        )
        {
            ime_panel_size(&panel, &engine, &width, &height);
            pixels = realloc(pixels, (size_t)width * (size_t)height * sizeof(*pixels));
            gui_canvas canvas;
            gui_canvas_init(&canvas, pixels, width, height, width);
            ime_panel_draw(&panel, &engine, &canvas);
            const int match = number == events && wide == width && high == height && engine.selected == selected
                              && ime_engine_candidates(&engine) == candidates && gui_canvas_digest(&canvas) == digest;
            printf(
                "frame %d %s size=%dx%d digest=0x%08x\n",
                ++frames,
                match ? "match" : "MISMATCH",
                width,
                height,
                gui_canvas_digest(&canvas)
            );
            mismatched += !match;
        }
    }
    printf("frames=%d mismatched=%d events=%u\n", frames, mismatched, events);
    if (argc > 4 && pixels)
    {
        FILE* ppm = fopen(argv[4], "wb");
        if (!ppm)
        {
            return 2;
        }
        fprintf(ppm, "P6\n%d %d\n255\n", width, height);
        for (int index = 0; index < width * height; ++index)
        {
            putc((int)(pixels[index] >> 16 & 255u), ppm);
            putc((int)(pixels[index] >> 8 & 255u), ppm);
            putc((int)(pixels[index] & 255u), ppm);
        }
        fclose(ppm);
    }
    free(pixels);
    gui_fontset_close(panel.fonts);
    gui_fontset_close(panel.small);
    ime_engine_free(&engine);
    ime_learn_free(&learn);
    free(data);
    return mismatched != 0;
}
