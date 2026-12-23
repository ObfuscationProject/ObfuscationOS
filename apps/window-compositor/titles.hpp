// The titles in the windows' frames, in the toolkit's type (lib/gui/text.c: the
// same fonts, size and emboldening). A title is one line in one direction, so
// its characters are drawn one by one from their nominal glyphs.
#pragma once

#include "scene.hpp"

namespace ok::screen
{
class Titles
{
public:
    // Without the fonts, frames have no title and nothing else changes.
    // Returns how many were opened.
    int open_fonts(const char* directory);

    // The window's title as of `serial`, asked of the service only when that
    // changed. The mask is valid until the window's next title or drop_others().
    TitleMask get(int windows, std::uint32_t window, std::uint32_t serial, int widest);

    // Forgets the titles of windows that the scene does not have.
    void drop_others(const Scene& scene);

private:
    struct Entry
    {
        std::uint32_t window{};
        std::uint32_t serial{};
        TitleMask mask{};
    };

    static TitleMask draw_title(const char* title, int widest);

    std::array<Entry, OK_WINDOW_MAX_DESKTOP_WINDOWS> entries_{};
};
} // namespace ok::screen
