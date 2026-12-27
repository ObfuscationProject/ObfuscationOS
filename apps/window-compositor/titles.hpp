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

    // The mask stays valid until a resize, a new title or drop_others().
    TitleMask get(int windows, std::uint32_t window, std::uint32_t serial, int widest);

    // Forgets the titles of windows that the scene does not have.
    void drop_others(std::span<const ok_window_scene_window> scene);

    [[nodiscard]] bool needs_retry() const
    {
        return retry_;
    }

private:
    struct Entry
    {
        std::uint32_t window{};
        std::uint32_t serial{};
        int room{};
        TitleMask mask{};
    };

    static bool draw_title(const char* title, int widest, TitleMask& mask);

    bool retry_{};
    std::array<Entry, OK_WINDOW_MAX_DESKTOP_WINDOWS> entries_{};
};
} // namespace ok::screen
