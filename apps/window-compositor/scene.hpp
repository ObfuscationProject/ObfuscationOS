// What a frame shows, what changed between two of them, and drawing it. The
// windows' places and order are the kernel's (ok/uapi/window.h); the frames
// around them, their shadows and the pointer are drawn here.
#pragma once

#include <ok/uapi/window.h>
#include "../../lib/gui/theme.h"
#include "canvas.hpp"

#include <span>

namespace ok::screen
{
// The frame's measures (SET_SCREEN). The theme counts the title bar from the
// frame's outer edge, the kernel without the border above it.
inline constexpr int border = OK_THEME_BORDER_WINDOW;
inline constexpr int title_height = OK_THEME_TITLE_HEIGHT - border;
inline constexpr int button_width = OK_THEME_CLOSE_SIZE + 8;
inline constexpr int grip = 6;
inline constexpr int shadow = OK_THEME_SHADOW_WINDOW;

// A title as it is drawn; no pixels without a title or fonts.
struct TitleMask
{
    const std::uint8_t* pixels{};
    int pitch{};
    int width{};
    int height{};
};

struct Item
{
    std::uint32_t window{};
    Rect content{};
    bool framed{};
    bool toplevel{};
    std::uint32_t preview{};
    bool focused{};
    bool unresponsive{};
    bool maximized{};
    bool alpha{};
    std::uint32_t title_serial{};
    TitleMask title{};
    const std::uint32_t* pixels{};
    int pitch{}; // In pixels.
    // What changed inside the picture since the scene before.
    std::array<Rect, OK_WINDOW_MAX_DAMAGE> damage{};
    std::size_t damage_count{};
};

inline int title_room(const Item& item)
{
    return item.content.width - 3 * button_width - 12 - 8;
}

struct Scene
{
    std::uint32_t desktop{};
    std::uint32_t cursor{};
    Rect placement{};
    int pointer_x{};
    int pointer_y{};
    std::size_t count{};
    std::array<Item, OK_WINDOW_MAX_DESKTOP_WINDOWS> items{}; // Bottom to top.

    [[nodiscard]] std::span<const Item> windows() const
    {
        return {items.data(), count};
    }
};

// The window with its frame; and with its shadow.
[[nodiscard]] Rect outline(const Item& item);
[[nodiscard]] Rect extent(const Item& item);
[[nodiscard]] unsigned edge_zone(int x, int y, Rect screen);
[[nodiscard]] Rect placement(unsigned zone, Rect screen);
[[nodiscard]] Rect cursor_area(const Scene& scene);

// Adds everything that looks different in `now`.
void difference(const Scene& before, const Scene& now, Damage& damage);

// Partition a dirty rectangle by its topmost opaque picture. The callback
// receives the number of windows below and including that picture, or zero
// where it must start with the background.
template <class Paint>
void visible_parts(const Scene& scene, Rect dirty, Paint paint, std::size_t below = 0)
{
    std::array<Rect, Damage::capacity> left;
    left[0] = dirty;
    std::size_t count = 1;
    for (std::size_t i = scene.count; i > below && count; --i)
    {
        const auto& item = scene.items[i - 1];
        if (!item.pixels || item.alpha)
        {
            continue;
        }
        for (std::size_t j = count; j > 0; --j)
        {
            const auto part = left[j - 1];
            const auto cover = part.intersection(item.content);
            if (cover.empty())
            {
                continue;
            }
            if (cover != part && count + 3 > left.size())
            {
                // Leave fragmented areas to ordinary bottom-up painting.
                continue;
            }
            left[j - 1] = left[--count];
            paint(cover, i);
            if (cover == part)
            {
                continue;
            }
            const auto keep = [&](Rect r)
            {
                if (!r.empty())
                {
                    left[count++] = r;
                }
            };
            const int bottom = cover.y + cover.height, right = cover.x + cover.width;
            keep({part.x, part.y, part.width, cover.y - part.y});
            keep({part.x, bottom, part.width, part.y + part.height - bottom});
            keep({part.x, cover.y, cover.x - part.x, cover.height});
            keep({right, cover.y, part.x + part.width - right, cover.height});
        }
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        paint(left[i], 0);
    }
}

// Draws the scene into the damaged part of the canvas, whose clip is the screen.
struct FramePixels
{
    long long composed{}, copied{};
};

// Letterbox a secondary scanout. Only a new mapping needs the bars.
long long mirror(const Canvas& source, const Canvas& target, const Damage& damage, bool reset);
FramePixels compose(const Scene& scene, const Canvas& canvas, const Damage& damage);
} // namespace ok::screen
