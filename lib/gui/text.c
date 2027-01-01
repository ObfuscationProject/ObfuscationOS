/*
 * okgui text: FreeType faces and rasterization, HarfBuzz shaping with
 * grapheme-based font fallback, and a bounded glyph cache.
 *
 * HarfBuzz positions glyphs (its own OpenType tables at a 26.6 scale of the
 * pixel size); FreeType rasterizes each glyph at that pixel size into an
 * 8-bit coverage mask that the canvas blends. Both libraries compute in
 * integer or fixed point on these paths, so the same text gives the same
 * pixels on every profile and on the host (tests/desktop compares digests).
 */
#include "gui.h"

#include <errno.h>
#include <sys/stat.h>

#include <ft2build.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include "pictograms.h"

#include <hb.h>

#define GUI_MAX_FONTS 4
#define CACHE_BUCKETS 256u
#define CACHE_LIMIT 4096u

struct glyph_entry
{
    struct glyph_entry* next;
    uint16_t font;
    uint32_t id;
    int left, top, width, rows, pitch;
    uint8_t* bitmap;
};

struct gui_font
{
    unsigned char* owned; /* file contents when opened from a path */
    const unsigned char* data;
    size_t size;
    FT_Face face;
    hb_font_t* hb_font;
};

/* Only drawing and measurement borrow these runs. gui_shape still returns caller-owned
 * storage. Keep the original bytes because callers edit their strings in place. */
#define RUN_SLOTS 128u
#define RUN_LIMIT 96u

struct text_run
{
    size_t length;
    int bidi, rtl;
    gui_shaped shape;
    char text[RUN_LIMIT];
    gui_glyph glyphs[];
};

struct cell_glyph
{
    int font, advance;
    hb_codepoint_t id;
};

struct gui_fontset
{
    FT_Library library;
    struct gui_font fonts[GUI_MAX_FONTS];
    int rtl, dark;
    int count;
    int pixel_size, ascent, descent;
    int embolden; /* outline emboldening strength, 26.6 (0: none) */
    hb_buffer_t* buffer;
    struct glyph_entry* buckets[CACHE_BUCKETS];
    unsigned cached, misses;
    struct text_run* runs[RUN_SLOTS];
    struct cell_glyph latin[95];
};

void kit_font_style(gui_fontset* fonts, int dark, int rtl)
{
    fonts->dark = dark;
    fonts->rtl = rtl;
}

static void cache_flush(gui_fontset* fonts)
{
    for (unsigned index = 0; index < CACHE_BUCKETS; ++index)
    {
        struct glyph_entry* entry = fonts->buckets[index];
        while (entry)
        {
            struct glyph_entry* next = entry->next;
            free(entry->bitmap);
            free(entry);
            entry = next;
        }
        fonts->buckets[index] = NULL;
    }
    fonts->cached = 0;
}

void gui_fontset_close(gui_fontset* fonts)
{
    if (!fonts)
    {
        return;
    }
    cache_flush(fonts);
    for (unsigned i = 0; i < RUN_SLOTS; i++)
    {
        free(fonts->runs[i]);
    }
    for (int index = 0; index < fonts->count; ++index)
    {
        struct gui_font* font = &fonts->fonts[index];
        if (font->hb_font)
        {
            hb_font_destroy(font->hb_font);
        }
        if (font->face)
        {
            FT_Done_Face(font->face);
        }
        free(font->owned);
    }
    if (fonts->buffer)
    {
        hb_buffer_destroy(fonts->buffer);
    }
    if (fonts->library)
    {
        FT_Done_FreeType(fonts->library);
    }
    free(fonts);
}

static int64_t round26(int64_t value) /* 26.6 to pixels, rounding half up */
{
    return value >= 0 ? (value + 32) >> 6 : -((-value + 32) >> 6);
}

static unsigned read16(const unsigned char* p)
{
    return (unsigned)p[0] << 8 | p[1];
}

static uint32_t read32(const unsigned char* p)
{
    return (uint32_t)read16(p) << 16 | read16(p + 2);
}

/* Layout needs the maximum line metrics even before a fallback glyph is used.
 * Read just the horizontal metrics of the distribution's OpenType subsets. */
static int line_metrics(gui_fontset* fonts, const unsigned char* data, size_t size)
{
    if (!data || size < 12 || size > LONG_MAX || size > UINT_MAX
        || (read32(data) != 0x00010000 && memcmp(data, "OTTO", 4)))
    {
        return -1;
    }
    unsigned count = read16(data + 4), units = 0;
    if (count > (size - 12) / 16)
    {
        return -1;
    }
    const unsigned char *horizontal = NULL, *typo = NULL;
    for (unsigned i = 0; i < count; ++i)
    {
        const unsigned char* entry = data + 12 + 16 * i;
        size_t offset = read32(entry + 8), length = read32(entry + 12);
        if (offset > size || length > size - offset)
        {
            return -1;
        }
        if (!memcmp(entry, "head", 4) && length >= 54)
        {
            units = read16(data + offset + 18);
        }
        else if (!memcmp(entry, "hhea", 4) && length >= 36)
        {
            horizontal = data + offset + 4;
        }
        else if (!memcmp(entry, "OS/2", 4) && length >= 78 && (read16(data + offset + 62) & 0x80))
        {
            typo = data + offset + 68; /* USE_TYPO_METRICS */
        }
    }
    if (!horizontal || units < 16 || units > 16384)
    {
        return -1;
    }
    const unsigned char* metrics = typo ? typo : horizontal;
    int above = (int16_t)read16(metrics), below = -(int16_t)read16(metrics + 2);
    if (above <= 0 || below < 0)
    {
        return -1;
    }
    /* Match FreeType's scaled 26.6 metrics rounded out to whole pixels. */
    FT_Fixed scale = FT_DivFix(fonts->pixel_size * 64, units);
    int ascent = (int)((FT_MulFix(above, scale) + 63) >> 6);
    int descent = (int)((FT_MulFix(below, scale) + 63) >> 6);
    if (ascent > fonts->ascent)
    {
        fonts->ascent = ascent;
    }
    if (descent > fonts->descent)
    {
        fonts->descent = descent;
    }
    return 0;
}

gui_fontset* gui_fontset_open_memory(const unsigned char* const* data, const size_t* sizes, int count, int pixel_size)
{
    if (!data || !sizes || count < 1 || count > GUI_MAX_FONTS || pixel_size < 4 || pixel_size > 256)
    {
        errno = EINVAL;
        return NULL;
    }
    gui_fontset* fonts = calloc(1, sizeof(*fonts));
    if (!fonts)
    {
        return NULL;
    }
    fonts->pixel_size = pixel_size;
    fonts->count = count;
    for (int index = 0; index < count; ++index)
    {
        if (line_metrics(fonts, data[index], sizes[index]))
        {
            gui_fontset_close(fonts);
            errno = EINVAL;
            return NULL;
        }
        fonts->fonts[index].data = data[index];
        fonts->fonts[index].size = sizes[index];
    }
    fonts->buffer = hb_buffer_create();
    if (!hb_buffer_allocation_successful(fonts->buffer))
    {
        gui_fontset_close(fonts);
        errno = ENOMEM;
        return NULL;
    }
    return fonts;
}

static unsigned char* read_file(const char* path, size_t* size)
{
    FILE* stream = fopen(path, "rb");
    if (!stream)
    {
        return NULL;
    }
    struct stat info;
    if (fstat(fileno(stream), &info) < 0)
    {
        int saved = errno;
        fclose(stream);
        errno = saved;
        return NULL;
    }
    if (!S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > LONG_MAX || info.st_size > UINT_MAX)
    {
        fclose(stream);
        errno = EINVAL;
        return NULL;
    }
    size_t length = (size_t)info.st_size;
    unsigned char* data = malloc(length);
    if (!data)
    {
        fclose(stream);
        errno = ENOMEM;
        return NULL;
    }
    int failed = fread(data, 1, length, stream) != length || fgetc(stream) != EOF || ferror(stream);
    if (fclose(stream) || failed)
    {
        free(data);
        errno = EIO;
        return NULL;
    }
    *size = length;
    return data;
}

gui_fontset* gui_fontset_open(const char* const* paths, int count, int pixel_size)
{
    if (count < 1 || count > GUI_MAX_FONTS)
    {
        errno = EINVAL;
        return NULL;
    }
    unsigned char* data[GUI_MAX_FONTS] = {0};
    size_t sizes[GUI_MAX_FONTS] = {0};
    for (int index = 0; index < count; ++index)
    {
        data[index] = read_file(paths[index], &sizes[index]);
        if (!data[index])
        {
            int saved = errno;
            for (int other = 0; other < index; ++other)
            {
                free(data[other]);
            }
            errno = saved;
            return NULL;
        }
    }
    gui_fontset* fonts = gui_fontset_open_memory((const unsigned char* const*)data, sizes, count, pixel_size);
    if (!fonts)
    {
        int saved = errno;
        for (int index = 0; index < count; ++index)
        {
            free(data[index]);
        }
        errno = saved;
        return NULL;
    }
    for (int index = 0; index < count; ++index)
    {
        fonts->fonts[index].owned = data[index];
    }
    return fonts;
}

static gui_fontset* open_named(const char* directory, const char* const* names, int count, int pixel_size)
{
    char paths[GUI_MAX_FONTS][512];
    const char* pointers[GUI_MAX_FONTS];
    for (int index = 0; index < count; ++index)
    {
        if (snprintf(paths[index], sizeof(paths[index]), "%s/%s", directory, names[index]) >= (int)sizeof(paths[index]))
        {
            errno = ENAMETOOLONG;
            return NULL;
        }
        pointers[index] = paths[index];
    }
    return gui_fontset_open(pointers, count, pixel_size);
}

gui_fontset* gui_open_ui_fonts(const char* directory, int pixel_size)
{
    static const char* const names[] = {GUI_FONT_UI, GUI_FONT_MONO};
    return open_named(directory ? directory : GUI_FONT_DIR, names, 2, pixel_size);
}

void gui_fontset_set_embolden(gui_fontset* fonts, int strength)
{
    if (fonts->embolden != strength)
    {
        cache_flush(fonts);
        fonts->embolden = strength;
    }
}

static void embolden_for(gui_fontset* fonts, int pixel_size)
{
    /* About pixel_size / 24 px of extra stroke on each side, at least 1/2 px:
     * a heavy weight from the regular faces (no bold or serif CJK face ships;
     * docs/design/ART_DIRECTION.md). */
    gui_fontset_set_embolden(fonts, pixel_size * 64 / 24 > 32 ? pixel_size * 64 / 24 : 32);
}

gui_fontset* gui_open_bold_fonts(const char* directory, int pixel_size)
{
    gui_fontset* fonts = gui_open_ui_fonts(directory, pixel_size);
    if (fonts)
    {
        embolden_for(fonts, pixel_size);
    }
    return fonts;
}

gui_fontset* gui_open_mono_fonts(const char* directory, int pixel_size)
{
    static const char* const names[] = {GUI_FONT_MONO, GUI_FONT_UI};
    return open_named(directory ? directory : GUI_FONT_DIR, names, 2, pixel_size);
}

struct gui_font_data
{
    unsigned char* data[2]; /* the UI face, the monospaced CJK face */
    size_t sizes[2];
};

gui_font_data* gui_font_data_load(const char* directory)
{
    static const char* const names[] = {GUI_FONT_UI, GUI_FONT_MONO};
    gui_font_data* data = calloc(1, sizeof(*data));
    for (int index = 0; data && index < 2; ++index)
    {
        char path[512];
        if (snprintf(path, sizeof(path), "%s/%s", directory ? directory : GUI_FONT_DIR, names[index])
                >= (int)sizeof(path)
            || !(data->data[index] = read_file(path, &data->sizes[index])))
        {
            gui_font_data_free(data);
            return NULL;
        }
    }
    return data;
}

void gui_font_data_free(gui_font_data* data)
{
    if (!data)
    {
        return;
    }
    free(data->data[0]);
    free(data->data[1]);
    free(data);
}

gui_fontset* gui_font_data_open(const gui_font_data* data, enum gui_face face, int pixel_size)
{
    const int first = face == GUI_FACE_MONO ? 1 : 0;
    const unsigned char* bytes[] = {data->data[first], data->data[1 - first]};
    size_t sizes[] = {data->sizes[first], data->sizes[1 - first]};
    gui_fontset* fonts = gui_fontset_open_memory(bytes, sizes, 2, pixel_size);
    if (fonts && face == GUI_FACE_BOLD)
    {
        embolden_for(fonts, pixel_size);
    }
    return fonts;
}

int gui_fontset_size(const gui_fontset* fonts)
{
    return fonts->pixel_size;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    return fonts->ascent;
}

int gui_fontset_descent(const gui_fontset* fonts)
{
    return fonts->descent;
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    return fonts->ascent + fonts->descent;
}

void gui_fontset_faces(const gui_fontset* fonts, unsigned* shaping, unsigned* raster)
{
    *shaping = *raster = 0;
    for (int i = 0; i < fonts->count; ++i)
    {
        *shaping += fonts->fonts[i].hb_font != NULL;
        *raster += fonts->fonts[i].face != NULL;
    }
}

void gui_fontset_stats(const gui_fontset* fonts, unsigned* glyphs, unsigned* misses)
{
    *glyphs = fonts->cached;
    *misses = fonts->misses;
}

static hb_font_t* shaping_font(gui_fontset* fonts, int index)
{
    struct gui_font* font = &fonts->fonts[index];
    if (!font->hb_font)
    {
        hb_blob_t* blob =
            hb_blob_create((const char*)font->data, (unsigned)font->size, HB_MEMORY_MODE_READONLY, NULL, NULL);
        hb_face_t* face = hb_face_create(blob, 0);
        font->hb_font = hb_font_create(face);
        hb_face_destroy(face);
        hb_blob_destroy(blob);
        unsigned size = (unsigned)fonts->pixel_size;
        hb_font_set_scale(font->hb_font, (int)size * 64, (int)size * 64);
        hb_font_set_ppem(font->hb_font, size, size);
    }
    return font->hb_font;
}

int gui_fontset_cover(gui_fontset* fonts, uint32_t codepoint)
{
    hb_codepoint_t glyph;
    for (int index = 0; index < fonts->count; ++index)
    {
        if (hb_font_get_nominal_glyph(shaping_font(fonts, index), codepoint, &glyph) && glyph)
        {
            return index;
        }
    }
    return -1;
}

static FT_Face raster_face(gui_fontset* fonts, int index)
{
    struct gui_font* font = &fonts->fonts[index];
    if (!font->face)
    {
        if (!fonts->library)
        {
            FT_Library library;
            if (FT_Init_FreeType(&library))
            {
                return NULL;
            }
            fonts->library = library;
        }
        FT_Face face;
        if (FT_New_Memory_Face(fonts->library, font->data, (FT_Long)font->size, 0, &face))
        {
            return NULL;
        }
        if (FT_Set_Pixel_Sizes(face, 0, (FT_UInt)fonts->pixel_size))
        {
            FT_Done_Face(face);
            return NULL;
        }
        font->face = face;
    }
    return font->face;
}

static const struct glyph_entry* glyph(
    gui_fontset* fonts,
    int font_index,
    uint32_t id,
    const gui_canvas* canvas,
    int64_t x,
    int64_t baseline
)
{
    unsigned bucket = (id * 2654435761u + (unsigned)font_index * 40503u) % CACHE_BUCKETS;
    for (struct glyph_entry* entry = fonts->buckets[bucket]; entry; entry = entry->next)
    {
        if (entry->id == id && entry->font == font_index)
        {
            return entry;
        }
    }
    ++fonts->misses;
    if (fonts->cached >= CACHE_LIMIT)
    {
        cache_flush(fonts);
    }
    FT_Face face = raster_face(fonts, font_index);
    if (!face || FT_Load_Glyph(face, id, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP))
    {
        return NULL;
    }
    if (fonts->embolden && face->glyph->format == FT_GLYPH_FORMAT_OUTLINE
        && FT_Outline_Embolden(&face->glyph->outline, fonts->embolden))
    {
        return NULL;
    }
    /* The hinted outline includes overhangs and synthetic bold. */
    if (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE)
    {
        FT_BBox box;
        FT_Outline_Get_CBox(&face->glyph->outline, &box);
        if (box.xMax <= (canvas->clip_x0 - x) * 64 || box.xMin >= (canvas->clip_x1 - x) * 64
            || box.yMax <= (baseline - canvas->clip_y1) * 64 || box.yMin >= (baseline - canvas->clip_y0) * 64)
        {
            return NULL;
        }
    }
    if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL))
    {
        return NULL;
    }
    const FT_Bitmap* bitmap = &face->glyph->bitmap;
    struct glyph_entry* entry = calloc(1, sizeof(*entry));
    if (!entry)
    {
        return NULL;
    }
    entry->font = (uint16_t)font_index;
    entry->id = id;
    entry->left = face->glyph->bitmap_left;
    entry->top = face->glyph->bitmap_top;
    entry->width = (int)bitmap->width;
    entry->rows = (int)bitmap->rows;
    entry->pitch = (int)bitmap->width;
    if (entry->width && entry->rows)
    {
        entry->bitmap = malloc((size_t)entry->width * (size_t)entry->rows);
        if (!entry->bitmap)
        {
            free(entry);
            return NULL;
        }
        for (int row = 0; row < entry->rows; ++row)
        {
            const unsigned char* source =
                bitmap->pitch >= 0 ? bitmap->buffer + (size_t)row * (size_t)bitmap->pitch
                                   : bitmap->buffer + (size_t)(entry->rows - 1 - row) * (size_t)(-bitmap->pitch);
            memcpy(entry->bitmap + (size_t)row * (size_t)entry->width, source, (size_t)entry->width);
        }
    }
    entry->next = fonts->buckets[bucket];
    fonts->buckets[bucket] = entry;
    ++fonts->cached;
    return entry;
}

static void draw_glyph(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int font_index,
    uint32_t id,
    int64_t x,
    int64_t baseline,
    uint32_t rgb
)
{
    if (font_index == TILE_FONT)
    {
        int em = fonts->pixel_size;
        if (x < canvas->clip_x1 && x + em > canvas->clip_x0 && baseline + em > canvas->clip_y0
            && baseline - em < canvas->clip_y1)
        {
            draw_tile(canvas, (int)x, (int)baseline, em, em, id, rgb);
        }
        return;
    }
    if (canvas->clip_x0 >= canvas->clip_x1 || canvas->clip_y0 >= canvas->clip_y1)
    {
        return;
    }
    const struct glyph_entry* entry = glyph(fonts, font_index, id, canvas, x, baseline);
    if (entry && entry->bitmap)
    {
        x += entry->left;
        baseline -= entry->top;
        if (x >= canvas->clip_x1 || baseline >= canvas->clip_y1 || x + entry->width <= canvas->clip_x0
            || baseline + entry->rows <= canvas->clip_y0)
        {
            return;
        }
        gui_blend_mask(canvas, (int)x, (int)baseline, entry->bitmap, entry->width, entry->rows, entry->pitch, rgb);
    }
}

/* The terminal addresses individual characters, without shaping a run.
 * The face and advance depend only on this font set and its fixed scale. */
static struct cell_glyph lookup_cell(gui_fontset* fonts, uint32_t codepoint)
{
    struct cell_glyph* entry = codepoint >= 32 && codepoint < 127 ? &fonts->latin[codepoint - 32] : NULL;
    if (entry && entry->id)
    {
        return *entry;
    }
    struct cell_glyph cell = {.font = -1, .advance = fonts->pixel_size};
    for (int i = 0; i < fonts->count; ++i)
    {
        hb_codepoint_t id;
        if (hb_font_get_nominal_glyph(shaping_font(fonts, i), codepoint, &id) && id)
        {
            cell.font = i;
            cell.id = id;
            cell.advance = (int)round26(hb_font_get_glyph_h_advance(fonts->fonts[i].hb_font, id));
            break;
        }
    }
    if (entry)
    {
        *entry = cell;
    }
    return cell;
}

int gui_fontset_advance(gui_fontset* fonts, uint32_t codepoint)
{
    return lookup_cell(fonts, codepoint).advance;
}

void gui_draw_codepoint(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    int box_width,
    uint32_t codepoint,
    uint32_t rgb
)
{
    if (codepoint > 0x10ffffu || (codepoint >= 0xd800 && codepoint <= 0xdfff))
    {
        codepoint = GUI_REPLACEMENT;
    }
    if (codepoint >= 0xac00 && codepoint <= 0xd7a3)
    {
        char text[4];
        int length = gui_utf8_encode(codepoint, text);
        gui_draw_text(canvas, fonts, x, baseline, text, (size_t)length, rgb);
        return;
    }
    const struct cell_glyph cell = lookup_cell(fonts, codepoint);
    if (cell.font < 0 || pictogram(codepoint))
    {
        draw_tile(canvas, x, baseline, box_width, fonts->pixel_size, codepoint, rgb);
        return;
    }
    /* The CJK face has proportional Greek, Cyrillic and symbols. Keep
     * both edges of a wide outline inside a single terminal column. */
    if (cell.advance > box_width && box_width > 0 && box_width <= 256)
    {
        const struct glyph_entry* entry = glyph(fonts, cell.font, cell.id, canvas, x, baseline);
        if (!entry || !entry->bitmap)
        {
            return;
        }
        if (entry->width > box_width)
        {
            uint8_t row[256];
            for (int y = 0; y < entry->rows; y++)
            {
                const uint8_t* src = entry->bitmap + (size_t)y * entry->pitch;
                for (int col = 0; col < box_width; col++)
                {
                    int first = col * entry->width / box_width;
                    int last = (col + 1) * entry->width / box_width;
                    unsigned sum = 0;
                    for (int i = first; i < last; i++)
                    {
                        sum += src[i];
                    }
                    row[col] = (uint8_t)(sum / (last - first));
                }
                gui_blend_mask(canvas, x, baseline - entry->top + y, row, box_width, 1, box_width, rgb);
            }
            return;
        }
    }
    draw_glyph(canvas, fonts, cell.font, cell.id, x + (box_width - cell.advance) / 2, baseline, rgb);
}

static int push(gui_shaped* out, const gui_glyph* glyph_value)
{
    if (out->count == out->capacity)
    {
        size_t grown = out->capacity ? out->capacity * 2 : 64;
        gui_glyph* next = realloc(out->glyphs, grown * sizeof(*next));
        if (!next)
        {
            return -1;
        }
        out->glyphs = next;
        out->capacity = grown;
    }
    out->glyphs[out->count++] = *glyph_value;
    return 0;
}

static int shape_run(
    gui_fontset* fonts,
    int font_index,
    int rtl,
    const char* utf8,
    size_t length,
    size_t start,
    size_t end,
    int64_t* pen,
    gui_shaped* out
)
{
    hb_buffer_t* buffer = fonts->buffer;
    hb_buffer_clear_contents(buffer);
    /* A HarfBuzz cluster can be finer (marks) or coarser (ligatures)
     * than an editing stop. Supply our own byte indices before shaping. */
    hb_buffer_set_content_type(buffer, HB_BUFFER_CONTENT_TYPE_UNICODE);
    for (size_t pos = start; pos < end;)
    {
        size_t cluster = pos;
        size_t limit = gui_cluster_next(utf8, length, pos);
        while (pos < limit)
        {
            uint32_t cp;
            pos += gui_utf8_next(utf8 + pos, limit - pos, &cp);
            hb_buffer_add(buffer, cp, (unsigned)cluster);
        }
    }
    hb_buffer_set_cluster_level(buffer, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_CHARACTERS);
    hb_buffer_guess_segment_properties(buffer);
    hb_buffer_set_direction(buffer, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    static const hb_feature_t features[] = {
        {HB_TAG('l', 'i', 'g', 'a'), 0, 0, HB_FEATURE_GLOBAL_END},
        {HB_TAG('c', 'l', 'i', 'g'), 0, 0, HB_FEATURE_GLOBAL_END}
    };
    hb_shape(fonts->fonts[font_index].hb_font, buffer, features, 2);
    if (!hb_buffer_allocation_successful(buffer))
    {
        errno = ENOMEM;
        return -1;
    }
    unsigned count = 0;
    const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buffer, &count);
    const hb_glyph_position_t* position = hb_buffer_get_glyph_positions(buffer, NULL);
    for (unsigned index = 0; index < count; ++index)
    {
        /* The pixel APIs return int, even when the fixed-point pen needs more. */
        int64_t next = *pen + position[index].x_advance;
        if (next > (int64_t)INT_MAX * 64 || next < (int64_t)INT_MIN * 64 || position[index].y_offset == INT32_MIN)
        {
            errno = EOVERFLOW;
            return -1;
        }
        gui_glyph value = {
            .font = (uint16_t)font_index,
            .rtl = rtl,
            .id = info[index].codepoint,
            .x = *pen + position[index].x_offset,
            .y = -position[index].y_offset,
            .pen = *pen,
            .cluster = info[index].cluster
        };
        if (push(out, &value))
        {
            return -1;
        }
        *pen = next;
    }
    return 0;
}

static int invisible(uint32_t cp)
{
    return (cp >= 0x200b && cp <= 0x200f) || (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2060 && cp <= 0x206f)
           || (cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0xe0000 && cp <= 0xe01ef) || cp == 0xfeff;
}

/* A single fallback tile carries the whole sequence. A flag spells
 * the region code. Joined pictures use their first recognizable image. */
static int cluster_font(gui_fontset* fonts, const char* text, size_t at, size_t end, uint32_t cp, uint32_t* tile)
{
    int hangul = cp >= 0xac00 && cp <= 0xd7a3;
    int font = gui_fontset_cover(fonts, hangul ? 0x1100 : cp);
    if (invisible(cp))
    {
        return 0;
    }
    *tile = cp;
    int picture = gui_pictographic(cp);
    int joined = 0, plain = 0;
    while (at < end)
    {
        uint32_t suffix;
        at += gui_utf8_next(text + at, end - at, &suffix);
        if (cp >= 0x1f1e6 && cp <= 0x1f1ff && suffix >= 0x1f1e6 && suffix <= 0x1f1ff)
        {
            *tile = FLAG_BASE + (cp - 0x1f1e6) * 26 + suffix - 0x1f1e6;
            return TILE_FONT;
        }
        if (suffix == 0x20e3 && (cp == '#' || cp == '*' || (cp >= '0' && cp <= '9')))
        {
            *tile = KEY_BASE + cp;
            return TILE_FONT;
        }
        plain |= suffix == 0xfe0e;
        if (picture && gui_pictographic(suffix))
        {
            joined = 1;
            if (!pictogram(*tile) || suffix == 0x1f4bb)
            {
                *tile = suffix;
            }
        }
    }
    return font < 0 || joined || (!plain && pictogram(cp)) ? TILE_FONT : font;
}

/* Directional runs are confined to one control. Neutrals inherit the run,
 * digits keep their order, and fallback is resolved before visual ordering. */
static int directional(gui_fontset* fonts, const char* text, size_t length, gui_shaped* out)
{
    struct run
    {
        size_t start, end;
        int font, rtl, hangul;
        uint32_t tile;
    };
    struct run* runs = NULL;
    size_t count = 0, capacity = 0;
    int rtl = fonts->rtl;
    hb_unicode_funcs_t* unicode = hb_unicode_funcs_get_default();
    for (size_t pos = 0; pos < length;)
    {
        uint32_t cp;
        size_t used = gui_utf8_next(text + pos, length - pos, &cp);
        size_t end = gui_cluster_next(text, length, pos);
        hb_script_t script = hb_unicode_script(unicode, cp);
        if (hb_unicode_general_category(unicode, cp) == HB_UNICODE_GENERAL_CATEGORY_DECIMAL_NUMBER)
        {
            rtl = 0;
        }
        else if (script != HB_SCRIPT_COMMON && script != HB_SCRIPT_INHERITED && script != HB_SCRIPT_UNKNOWN)
        {
            rtl = hb_script_get_horizontal_direction(script) == HB_DIRECTION_RTL;
        }
        uint32_t tile = 0;
        int font = cluster_font(fonts, text, pos + used, end, cp, &tile);
        int hangul = script == HB_SCRIPT_HANGUL;
        if (!count || font == TILE_FONT || font != runs[count - 1].font || rtl != runs[count - 1].rtl
            || hangul != runs[count - 1].hangul)
        {
            if (count == capacity)
            {
                capacity = capacity ? capacity * 2 : 8;
                if (capacity > SIZE_MAX / sizeof(*runs))
                {
                    free(runs);
                    errno = EOVERFLOW;
                    return -1;
                }
                struct run* grown = realloc(runs, capacity * sizeof(*runs));
                if (!grown)
                {
                    free(runs);
                    return -1;
                }
                runs = grown;
            }
            runs[count++] = (struct run){pos, end, font, rtl, hangul, tile};
        }
        runs[count - 1].end = end;
        pos = end;
    }
    /* A font change inside a directional run must not change its reading order.
     * The outer traversal below already reverses all fragments for an RTL base. */
    for (size_t first = 0, end; first < count; first = end)
    {
        end = first + 1;
        while (end < count && runs[end].rtl == runs[first].rtl)
        {
            ++end;
        }
        if (runs[first].rtl != fonts->rtl)
        {
            for (size_t left = first, right = end - 1; left < right; ++left, --right)
            {
                struct run tmp = runs[left];
                runs[left] = runs[right];
                runs[right] = tmp;
            }
        }
    }
    int error = 0;
    for (size_t i = 0; i < count && !error; ++i)
    {
        struct run* r = &runs[fonts->rtl ? count - i - 1 : i];
        if (r->font == TILE_FONT)
        {
            gui_glyph value = {
                .font = TILE_FONT,
                .id = r->tile,
                .rtl = r->rtl,
                .x = out->width,
                .pen = out->width,
                .cluster = (uint32_t)r->start
            };
            error = push(out, &value);
            out->width += (int64_t)fonts->pixel_size * 64;
            if (out->width > (int64_t)INT_MAX * 64)
            {
                errno = EOVERFLOW;
                error = -1;
            }
        }
        else
        {
            error = shape_run(fonts, r->font, r->rtl, text, length, r->start, r->end, &out->width, out);
        }
    }
    free(runs);
    return error;
}

int gui_shape(gui_fontset* fonts, const char* utf8, size_t length, gui_shaped* out)
{
    out->count = 0;
    out->width = 0;
    if (length > INT_MAX)
    {
        errno = EOVERFLOW;
        return -1;
    }
    return directional(fonts, utf8, length, out);
}

void gui_shaped_free(gui_shaped* shaped)
{
    free(shaped->glyphs);
    shaped->glyphs = NULL;
    shaped->count = shaped->capacity = 0;
}

static const gui_shaped* layout(gui_fontset* fonts, const char* text, size_t length, gui_shaped* scratch)
{
    if (!length || length > RUN_LIMIT)
    {
        return gui_shape(fonts, text, length, scratch) ? NULL : scratch;
    }
    unsigned slot = gui_fnv1a(text, length) % RUN_SLOTS;
    struct text_run* run = fonts->runs[slot];
    if (run && run->length == length && run->bidi == fonts->bidi && run->rtl == fonts->rtl
        && !memcmp(run->text, text, length))
    {
        return &run->shape;
    }
    if (gui_shape(fonts, text, length, scratch))
    {
        return NULL;
    }
    if (!scratch->count || scratch->count > RUN_LIMIT)
    {
        return scratch;
    }
    size_t bytes = scratch->count * sizeof(gui_glyph);
    struct text_run* next = malloc(sizeof(*next) + bytes);
    if (next)
    {
        next->length = length;
        next->bidi = fonts->bidi;
        next->rtl = fonts->rtl;
        memcpy(next->text, text, length);
        memcpy(next->glyphs, scratch->glyphs, bytes);
        next->shape = (gui_shaped){next->glyphs, scratch->count, scratch->count, scratch->width};
        free(run);
        fonts->runs[slot] = next;
    }
    return scratch;
}

int gui_text_width(gui_fontset* fonts, const char* utf8, size_t length)
{
    gui_shaped scratch = {0};
    const gui_shaped* shaped = layout(fonts, utf8, length, &scratch);
    int width = shaped ? (int)((shaped->width + 63) >> 6) : 0;
    gui_shaped_free(&scratch);
    return width;
}

static int draw_run(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    const char* utf8,
    size_t length,
    uint32_t rgb,
    const uint32_t* inks
)
{
    gui_shaped scratch = {0};
    const gui_shaped* shaped = layout(fonts, utf8, length, &scratch);
    if (!shaped)
    {
        gui_shaped_free(&scratch);
        return 0;
    }
    for (size_t index = 0; index < shaped->count; ++index)
    {
        const gui_glyph* value = &shaped->glyphs[index];
        draw_glyph(
            canvas,
            fonts,
            value->font,
            value->id,
            x + round26(value->x),
            baseline + round26(value->y),
            inks && value->cluster < length ? inks[value->cluster] : rgb
        );
    }
    int advance = (int)round26(shaped->width);
    gui_shaped_free(&scratch);
    return advance;
}

static int boundary(const gui_shaped* s, size_t i, int trailing)
{
    if (i == s->count)
    {
        return (int)((s->width + 63) >> 6);
    }
    int rtl = s->glyphs[i].rtl;
    if (rtl != trailing)
    {
        uint32_t cluster = s->glyphs[i].cluster;
        while (i < s->count && s->glyphs[i].cluster == cluster)
        {
            ++i;
        }
    }
    /* Where two leading edges coincide, associate the embedded run's
     * first logical offset with its other end. Each stop then has one x. */
    if (!trailing && i && i < s->count && s->glyphs[i - 1].rtl && !s->glyphs[i].rtl)
    {
        if (rtl && s->glyphs[i - 1].cluster < s->glyphs[i].cluster)
        {
            while (i && s->glyphs[i - 1].rtl)
            {
                --i;
            }
        }
        else if (!rtl && s->glyphs[i - 1].cluster > s->glyphs[i].cluster)
        {
            while (i < s->count && !s->glyphs[i].rtl)
            {
                ++i;
            }
        }
    }
    return i == s->count ? (int)((s->width + 63) >> 6) : (int)round26(s->glyphs[i].pen);
}

static size_t last_cluster(const gui_shaped* s)
{
    size_t last = 0;
    for (size_t i = 1; i < s->count; ++i)
    {
        if (s->glyphs[i].cluster > s->glyphs[last].cluster)
        {
            last = i;
        }
    }
    return last;
}

static int caret_x(const gui_shaped* s, size_t offset)
{
    size_t first = s->count;
    for (size_t i = 0; i < s->count; ++i)
    {
        if (s->glyphs[i].cluster >= offset && (first == s->count || s->glyphs[i].cluster < s->glyphs[first].cluster))
        {
            first = i;
            if (s->glyphs[i].cluster == offset)
            {
                break;
            }
        }
    }
    return first == s->count ? boundary(s, last_cluster(s), 1) : boundary(s, first, 0);
}

int gui_draw_text(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    const char* utf8,
    size_t length,
    uint32_t rgb
)
{
    return draw_run(canvas, fonts, x, baseline, utf8, length, rgb, NULL);
}

int gui_text_caret_x(gui_fontset* fonts, const char* utf8, size_t length, size_t offset)
{
    gui_shaped shaped = {0};
    if (!fonts->bidi && offset >= length)
    {
        return gui_text_width(fonts, utf8, length);
    }
    const gui_shaped* run = layout(fonts, utf8, length, &shaped);
    int x = run ? caret_x(run, gui_cluster_floor(utf8, length, offset)) : 0;
    gui_shaped_free(&shaped);
    return x;
}

/* A click can land on either side. An arrow needs the next distinct edge on its side. */
static size_t nearest(const gui_shaped* s, size_t length, int x, int step, size_t best)
{
    int64_t best_distance = INT64_MAX;
    for (size_t index = 0; index <= s->count; ++index)
    {
        int end = index == s->count;
        size_t offset = end ? length : s->glyphs[index].cluster;
        if (!end && index && offset == s->glyphs[index - 1].cluster)
        {
            continue; /* a further glyph of the same cluster */
        }
        int64_t caret = end ? boundary(s, last_cluster(s), 1) : boundary(s, index, 0);
        if ((step < 0 && caret >= x) || (step > 0 && caret <= x))
        {
            continue;
        }
        int64_t distance = caret > x ? caret - x : x - caret;
        if (distance < best_distance)
        {
            best_distance = distance;
            best = offset;
        }
    }
    return best;
}

size_t gui_text_offset_at(gui_fontset* fonts, const char* utf8, size_t length, int x)
{
    gui_shaped shaped = {0};
    size_t best = 0;
    if (!gui_shape(fonts, utf8, length, &shaped))
    {
        best = nearest(&shaped, length, x, 0, 0);
    }
    gui_shaped_free(&shaped);
    return gui_cluster_floor(utf8, length, best);
}

size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step)
{
    gui_shaped s = {0};
    size_t next = caret;
    if (fonts && !gui_shape(fonts, text, length, &s))
    {
        int x = caret_x(&s, caret);
        if (anchor != caret)
        {
            int mark = caret_x(&s, anchor);
            if (step < 0 ? mark < x : mark > x)
            {
                next = anchor;
            }
        }
        else
        {
            next = nearest(&s, length, x, step, next);
        }
    }
    else
    {
        next = step < 0 ? gui_cluster_previous(text, length, caret) : gui_cluster_next(text, length, caret);
    }
    gui_shaped_free(&s);
    return gui_cluster_floor(text, length, next);
}

void gui_draw_selected_text(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    int top,
    int height,
    const char* utf8,
    size_t length,
    size_t from,
    size_t to,
    int focused,
    int newline
)
{
    gui_draw_colored_text(canvas, fonts, x, baseline, top, height, utf8, length, from, to, focused, newline, NULL);
}

void gui_draw_colored_text(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    int top,
    int height,
    const char* utf8,
    size_t length,
    size_t from,
    size_t to,
    int focused,
    int newline,
    const uint32_t* inks
)
{
    draw_run(canvas, fonts, x, baseline, utf8, length, fonts->dark ? OK_THEME_PAPER_HI : GUI_TEXT, inks);
    if (to > length)
    {
        to = length;
    }
    if (from >= to && !newline)
    {
        return;
    }
    {
        gui_shaped s = {0};
        if (!gui_shape(fonts, utf8, length, &s))
        {
            for (size_t i = 0; i < s.count; ++i)
            {
                gui_glyph* g = &s.glyphs[i];
                if (g->cluster < from || g->cluster >= to)
                {
                    continue;
                }
                int left = (int)round26(g->pen);
                int right = i + 1 < s.count ? (int)round26(s.glyphs[i + 1].pen) : (int)((s.width + 63) >> 6);
                gui_fill(
                    canvas,
                    x + left,
                    top,
                    right - left,
                    height,
                    fonts->dark ? OK_THEME_PAPER_HI
                    : focused   ? OK_THEME_INK
                                : GUI_SELECTED_BG
                );
            }
            for (size_t i = 0; i < s.count; ++i)
            {
                gui_glyph* g = &s.glyphs[i];
                if (g->cluster >= from && g->cluster < to)
                {
                    draw_glyph(
                        canvas,
                        fonts,
                        g->font,
                        g->id,
                        x + round26(g->x),
                        baseline + round26(g->y),
                        fonts->dark || !focused ? GUI_TEXT : OK_THEME_PAPER_HI
                    );
                }
            }
        }
        if (newline)
        {
            int edge = caret_x(&s, length);
            gui_fill(canvas, x + edge, top, height / 3, height, focused ? OK_THEME_INK : GUI_SELECTED_BG);
        }
        gui_shaped_free(&s);
    }
}
