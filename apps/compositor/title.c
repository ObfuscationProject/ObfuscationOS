/*
 * The title in a server-side frame's title bar, in okgui's type (lib/gui/text.c:
 * the same fonts, size and emboldening). A title is one line in one direction,
 * so its characters are drawn one by one from their nominal glyphs, without
 * HarfBuzz; the fonts cover Latin and the CJK characters of GB 2312.
 *
 * The faces are read whole on the first title and stay. Without the fonts (the
 * test images have none) frames have no title and nothing else changes. The
 * text comes from a client, already cut to 255 bytes of valid UTF-8 (xdg.c);
 * the font files are the system's own.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ft2build.h>
#include <stdlib.h>
#include <string.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include "compositor.h"

#define FONT_LIMIT (16 * 1024 * 1024)

static const char* const font_names[] = {"NotoSans-Regular-subset.ttf", "NotoSansMonoCJKsc-subset.otf"};
#define FONTS ((int)(sizeof(font_names) / sizeof(font_names[0])))

static struct
{
    int tried;
    FT_Library library;
    FT_Face faces[FONTS];
    unsigned char* data[FONTS];
    int count, ascent, descent;
} fonts;

static int round26(FT_Pos value)
{
    return (int)((value + 32) >> 6);
}

static unsigned char* read_font(const char* directory, const char* name, size_t* size)
{
    char path[256];
    struct stat info;
    unsigned char* data = NULL;
    if ((size_t)snprintf(path, sizeof(path), "%s/%s", directory, name) >= sizeof(path))
    {
        return NULL;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return NULL;
    }
    if (fstat(fd, &info) == 0 && info.st_size > 0 && info.st_size <= FONT_LIMIT)
    {
        data = malloc((size_t)info.st_size);
    }
    size_t used = 0;
    while (data && used < (size_t)info.st_size)
    {
        ssize_t count = read(fd, data + used, (size_t)info.st_size - used);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            free(data);
            data = NULL;
            break;
        }
        used += (size_t)count;
    }
    close(fd);
    *size = used;
    return data;
}

static void open_fonts(const char* directory)
{
    fonts.tried = 1;
    if (!directory || FT_Init_FreeType(&fonts.library))
    {
        return;
    }
    for (int index = 0; index < FONTS; ++index)
    {
        size_t size = 0;
        unsigned char* data = read_font(directory, font_names[index], &size);
        FT_Face face;
        if (!data)
        {
            continue;
        }
        if (FT_New_Memory_Face(fonts.library, data, (FT_Long)size, 0, &face))
        {
            free(data);
            continue;
        }
        if (FT_Set_Pixel_Sizes(face, 0, OK_THEME_FONT_TITLE))
        {
            FT_Done_Face(face);
            free(data);
            continue;
        }
        const int ascent = round26(face->size->metrics.ascender), descent = round26(-face->size->metrics.descender);
        fonts.ascent = ascent > fonts.ascent ? ascent : fonts.ascent;
        fonts.descent = descent > fonts.descent ? descent : fonts.descent;
        fonts.data[fonts.count] = data;
        fonts.faces[fonts.count++] = face;
    }
    comp_log("OK_COMPOSITOR title_fonts=%d\n", fonts.count);
}

/* The next character of valid UTF-8. */
static uint32_t next_character(const unsigned char** text)
{
    const unsigned char* at = *text;
    const int more = at[0] < 0x80 ? 0 : at[0] < 0xe0 ? 1 : at[0] < 0xf0 ? 2 : 3;
    uint32_t value = more == 0 ? at[0] : at[0] & (0x3fu >> more);
    for (int index = 1; index <= more; ++index)
    {
        value = value << 6 | (at[index] & 0x3fu);
    }
    *text = at + 1 + more;
    return value;
}

/* The glyph of a character in the first face that has it, rendered into the
 * face's slot; NULL when that fails. */
static FT_GlyphSlot render(uint32_t character)
{
    FT_Face face = fonts.faces[0];
    FT_UInt glyph = 0;
    for (int index = 0; index < fonts.count && !glyph; ++index)
    {
        glyph = FT_Get_Char_Index(fonts.faces[index], character);
        if (glyph)
        {
            face = fonts.faces[index];
        }
    }
    const int strength = OK_THEME_FONT_TITLE * 64 / 24 > 32 ? OK_THEME_FONT_TITLE * 64 / 24 : 32;
    if (FT_Load_Glyph(face, glyph, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)
        || (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && FT_Outline_Embolden(&face->glyph->outline, strength))
        || FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL))
    {
        return NULL;
    }
    return face->glyph;
}

static void add_mask(pixman_image_t* mask, int x, int y, const FT_Bitmap* bitmap)
{
    uint8_t* pixels = (uint8_t*)pixman_image_get_data(mask);
    const int width = pixman_image_get_width(mask), height = pixman_image_get_height(mask),
              stride = pixman_image_get_stride(mask);
    if (bitmap->pixel_mode != FT_PIXEL_MODE_GRAY || bitmap->pitch < 0)
    {
        return;
    }
    for (int row = 0; row < (int)bitmap->rows; ++row)
    {
        for (int column = 0; column < (int)bitmap->width; ++column)
        {
            const int px = x + column, py = y + row;
            if (px < 0 || py < 0 || px >= width || py >= height)
            {
                continue;
            }
            const uint8_t value = bitmap->buffer[row * bitmap->pitch + column];
            uint8_t* target = &pixels[py * stride + px];
            *target = value > *target ? value : *target;
        }
    }
}

static pixman_image_t* title_mask(const char* title, int width)
{
    pixman_image_t* mask = pixman_image_create_bits(PIXMAN_a8, width, fonts.ascent + fonts.descent, NULL, 0);
    const unsigned char* at = (const unsigned char*)title;
    int x = 0;
    while (mask && *at && x < width)
    {
        FT_GlyphSlot slot = render(next_character(&at));
        if (!slot)
        {
            continue;
        }
        add_mask(mask, x + slot->bitmap_left, fonts.ascent - slot->bitmap_top, &slot->bitmap);
        x += round26(slot->advance.x);
    }
    return mask;
}

void comp_title_changed(struct comp_xdg_surface* xdg)
{
    if (xdg->title_mask)
    {
        pixman_image_unref(xdg->title_mask);
    }
    xdg->title_mask = NULL;
}

int comp_title_draw(
    struct comp_server* server,
    pixman_image_t* target,
    struct comp_xdg_surface* xdg,
    int x,
    int y,
    int width,
    uint32_t rgb
)
{
    if (!xdg->title[0] || width <= 0)
    {
        return 1;
    }
    if (!fonts.tried)
    {
        open_fonts(server->font_dir);
    }
    if (!fonts.count)
    {
        return 1;
    }
    /* As wide as any frame of it can show, so that resizing keeps it. */
    if (!xdg->title_mask && !(xdg->title_mask = title_mask(xdg->title, (int)server->width)))
    {
        return 0;
    }
    pixman_color_t colour = {
        .red = (uint16_t)(((rgb >> 16) & 0xff) * 0x101),
        .green = (uint16_t)(((rgb >> 8) & 0xff) * 0x101),
        .blue = (uint16_t)((rgb & 0xff) * 0x101),
        .alpha = 0xffff,
    };
    pixman_image_t* ink = pixman_image_create_solid_fill(&colour);
    if (!ink)
    {
        return 0;
    }
    const int height = fonts.ascent + fonts.descent, full = pixman_image_get_width(xdg->title_mask);
    pixman_image_composite32(
        PIXMAN_OP_OVER,
        ink,
        xdg->title_mask,
        target,
        0,
        0,
        0,
        0,
        x,
        y + OK_THEME_FOCUS_LINE + (COMP_TITLE_HEIGHT - OK_THEME_FOCUS_LINE - height) / 2,
        width < full ? width : full,
        height
    );
    pixman_image_unref(ink);
    return 1;
}

void comp_title_fini(void)
{
    for (int index = 0; index < fonts.count; ++index)
    {
        FT_Done_Face(fonts.faces[index]);
        free(fonts.data[index]);
    }
    if (fonts.library)
    {
        FT_Done_FreeType(fonts.library);
    }
    memset(&fonts, 0, sizeof(fonts));
}
