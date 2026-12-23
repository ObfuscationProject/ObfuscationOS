#include "titles.hpp"

#include "utf8.hpp"

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <ft2build.h>
#include <stdio.h>
#include <stdlib.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

namespace ok::screen
{
namespace
{
constexpr std::size_t font_limit = 16 * 1024 * 1024;
constexpr const char* font_names[] = {"NotoSans-Regular-subset.ttf", "NotoSansMonoCJKsc-subset.otf"};
constexpr int emboldening = OK_THEME_FONT_TITLE * 64 / 24 > 32 ? OK_THEME_FONT_TITLE * 64 / 24 : 32;

// The faces are read whole at the start and stay.
struct
{
    FT_Library library;
    FT_Face faces[sizeof(font_names) / sizeof(font_names[0])];
    int count, ascent, descent;
} fonts;

int whole_pixels(FT_Pos value)
{
    return static_cast<int>((value + 32) >> 6);
}

unsigned char* read_file(const char* directory, const char* name, std::size_t& size)
{
    char path[256];
    if (snprintf(path, sizeof(path), "%s/%s", directory, name) >= static_cast<int>(sizeof(path)))
    {
        return nullptr;
    }
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return nullptr;
    }
    // Its size is not asked for: files of the boot archive have no fstat.
    unsigned char* data = nullptr;
    std::size_t room = 0;
    size = 0;
    for (;;)
    {
        if (size == room)
        {
            room = room ? 2 * room : 64 * 1024;
            auto* const larger = room <= font_limit ? static_cast<unsigned char*>(realloc(data, room)) : nullptr;
            if (!larger)
            {
                break;
            }
            data = larger;
        }
        const auto count = read(fd, data + size, room - size);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count == 0 && size)
        {
            close(fd);
            return data;
        }
        if (count <= 0)
        {
            break;
        }
        size += static_cast<std::size_t>(count);
    }
    free(data);
    close(fd);
    return nullptr;
}

// The character's glyph from the first face that has it, rendered into the
// face's slot.
FT_GlyphSlot render(std::uint32_t character)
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
    if (FT_Load_Glyph(face, glyph, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)
        || (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && FT_Outline_Embolden(&face->glyph->outline, emboldening))
        || FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL))
    {
        return nullptr;
    }
    return face->glyph;
}

// Neighbours may overlap: the stronger coverage counts.
void add_glyph(std::uint8_t* pixels, int width, int height, int x, int y, const FT_Bitmap& bitmap)
{
    if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY || bitmap.pitch < 0)
    {
        return;
    }
    for (int row = 0; row < static_cast<int>(bitmap.rows); ++row)
    {
        for (int column = 0; column < static_cast<int>(bitmap.width); ++column)
        {
            if (x + column < 0 || x + column >= width || y + row < 0 || y + row >= height)
            {
                continue;
            }
            const std::uint8_t value = bitmap.buffer[row * bitmap.pitch + column];
            auto& target = pixels[static_cast<std::ptrdiff_t>(y + row) * width + x + column];
            target = value > target ? value : target;
        }
    }
}
} // namespace

int Titles::open_fonts(const char* directory)
{
    if (FT_Init_FreeType(&fonts.library))
    {
        return 0;
    }
    for (const char* name : font_names)
    {
        std::size_t size = 0;
        auto* const data = read_file(directory, name, size);
        FT_Face face;
        if (!data)
        {
            continue;
        }
        if (FT_New_Memory_Face(fonts.library, data, static_cast<FT_Long>(size), 0, &face))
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
        const int ascent = whole_pixels(face->size->metrics.ascender);
        const int descent = whole_pixels(-face->size->metrics.descender);
        fonts.ascent = ascent > fonts.ascent ? ascent : fonts.ascent;
        fonts.descent = descent > fonts.descent ? descent : fonts.descent;
        fonts.faces[fonts.count++] = face;
    }
    return fonts.count;
}

TitleMask Titles::draw_title(const char* title, int widest)
{
    const int height = fonts.ascent + fonts.descent;
    if (!title[0] || !fonts.count || height <= 0 || widest <= 0)
    {
        return {};
    }
    auto* const pixels =
        static_cast<std::uint8_t*>(calloc(static_cast<std::size_t>(widest), static_cast<std::size_t>(height)));
    int x = 0;
    while (pixels && *title && x < widest)
    {
        if (const auto slot = render(next_character(title)))
        {
            add_glyph(pixels, widest, height, x + slot->bitmap_left, fonts.ascent - slot->bitmap_top, slot->bitmap);
            x += whole_pixels(slot->advance.x);
        }
    }
    // The rows stay as far apart; what is right of the text is never read.
    return pixels ? TitleMask{pixels, widest, x < widest ? x + 1 : widest, height} : TitleMask{};
}

TitleMask Titles::get(int windows, std::uint32_t window, std::uint32_t serial, int widest)
{
    Entry* free_entry = nullptr;
    Entry* entry = nullptr;
    for (auto& each : entries_)
    {
        if (each.window == window)
        {
            entry = &each;
            break;
        }
        if (!each.window && !free_entry)
        {
            free_entry = &each;
        }
    }
    if (entry && entry->serial == serial)
    {
        return entry->mask;
    }
    entry = entry ? entry : free_entry;
    if (!entry)
    {
        return {};
    }
    free(const_cast<std::uint8_t*>(entry->mask.pixels));
    *entry = {window, serial, {}};
    ok_window_title record{};
    record.size = sizeof(record);
    record.window = window;
    // A window that is gone by now leaves the next scene.
    if (ioctl(windows, OK_WINDOW_IOC_GET_TITLE, &record) == 0)
    {
        record.title[OK_WINDOW_TEXT_CAPACITY - 1] = '\0';
        entry->mask = draw_title(record.title, widest);
    }
    return entry->mask;
}

void Titles::drop_others(const Scene& scene)
{
    for (auto& entry : entries_)
    {
        bool shown = false;
        for (const auto& item : scene.windows())
        {
            shown |= item.window == entry.window;
        }
        if (entry.window && !shown)
        {
            free(const_cast<std::uint8_t*>(entry.mask.pixels));
            entry = {};
        }
    }
}
} // namespace ok::screen
