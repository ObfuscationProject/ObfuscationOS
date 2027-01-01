// Rectangles, the damaged area of a frame, and drawing into 0x00RRGGBB pixels.
// Free of the kernel and of libc, so the hosted model runs the same code.
#pragma once

#include "../../lib/gui/theme.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ok::screen
{
struct Rect
{
    int x{};
    int y{};
    int width{};
    int height{};

    [[nodiscard]] constexpr bool empty() const
    {
        return width <= 0 || height <= 0;
    }

    [[nodiscard]] constexpr bool contains(const Rect& other) const
    {
        return other.x >= x && other.y >= y && other.x + other.width <= x + width
               && other.y + other.height <= y + height;
    }

    [[nodiscard]] constexpr Rect intersection(const Rect& other) const
    {
        const int left = x > other.x ? x : other.x;
        const int top = y > other.y ? y : other.y;
        const int right = x + width < other.x + other.width ? x + width : other.x + other.width;
        const int bottom = y + height < other.y + other.height ? y + height : other.y + other.height;
        return right > left && bottom > top ? Rect{left, top, right - left, bottom - top} : Rect{};
    }

    // The smallest rectangle around both; neither is empty.
    [[nodiscard]] constexpr Rect around(const Rect& other) const
    {
        const int left = x < other.x ? x : other.x;
        const int top = y < other.y ? y : other.y;
        const int right = x + width > other.x + other.width ? x + width : other.x + other.width;
        const int bottom = y + height > other.y + other.height ? y + height : other.y + other.height;
        return {left, top, right - left, bottom - top};
    }

    [[nodiscard]] constexpr long long area() const
    {
        return static_cast<long long>(width) * height;
    }

    constexpr bool operator==(const Rect&) const = default;
};

// What of a frame has to be drawn again. The rectangles may overlap: each is
// composed from the background up. Without room for another one, the two that
// lose the least by it become one.
class Damage
{
public:
    static constexpr std::size_t capacity = 24;

    explicit constexpr Damage(Rect bounds)
        : bounds_(bounds)
    {
    }

    void add(Rect area)
    {
        insert(area, true);
    }

private:
    void insert(Rect area, bool split)
    {
        area = area.intersection(bounds_);
        if (area.empty())
        {
            return;
        }
        for (std::size_t i = 0; i < count_;)
        {
            if (rects_[i].contains(area))
            {
                return;
            }
            const auto both = rects_[i].around(area);
            const auto overlap = rects_[i].intersection(area);
            if (both.area() == rects_[i].area() + area.area() - overlap.area())
            {
                area = both;
                rects_[i] = rects_[--count_];
                i = 0;
                continue;
            }
            // Keep the two exposed strips of a diagonal move separate.
            if (split && !overlap.empty() && count_ + 4 <= capacity)
            {
                int right = overlap.x + overlap.width, bottom = overlap.y + overlap.height;
                insert({area.x, area.y, area.width, overlap.y - area.y}, false);
                insert({area.x, bottom, area.width, area.y + area.height - bottom}, false);
                insert({area.x, overlap.y, overlap.x - area.x, overlap.height}, false);
                insert({right, overlap.y, area.x + area.width - right, overlap.height}, false);
                return;
            }
            ++i;
        }
        if (count_ == capacity)
        {
            std::size_t best = 0;
            for (std::size_t i = 1; i < count_; ++i)
            {
                if (loss(rects_[i], area) < loss(rects_[best], area))
                {
                    best = i;
                }
            }
            area = rects_[best].around(area);
            rects_[best] = rects_[--count_];
            insert(area, false);
            return;
        }
        rects_[count_++] = area;
    }

public:
    void add_everything()
    {
        rects_[0] = bounds_;
        count_ = 1;
    }

    [[nodiscard]] bool empty() const
    {
        return count_ == 0;
    }

    [[nodiscard]] const Rect* begin() const
    {
        return rects_.data();
    }

    [[nodiscard]] const Rect* end() const
    {
        return rects_.data() + count_;
    }

private:
    static long long loss(const Rect& one, const Rect& other)
    {
        return one.around(other).area() - one.area() - other.area();
    }

    Rect bounds_;
    std::array<Rect, capacity> rects_{};
    std::size_t count_{};
};

struct Canvas
{
    std::uint32_t* pixels{};
    int pitch{}; // In pixels.
    Rect clip{};

    [[nodiscard]] constexpr std::uint32_t* row(int y) const
    {
        return pixels + static_cast<std::ptrdiff_t>(y) * pitch;
    }
};

// Coverage 0..255 of `colour` over `under`.
constexpr std::uint32_t mix(std::uint32_t under, std::uint32_t colour, std::uint32_t coverage)
{
    std::uint32_t result = 0;
    for (int shift = 0; shift < 24; shift += 8)
    {
        const std::uint32_t from = (under >> shift) & 0xff;
        const std::uint32_t to = (colour >> shift) & 0xff;
        result |= ((from * (255 - coverage) + to * coverage + 127) / 255) << shift;
    }
    return result;
}

inline void fill(const Canvas& canvas, std::uint32_t colour, const Rect& area)
{
    const auto part = area.intersection(canvas.clip);
    for (int y = part.y; y < part.y + part.height; ++y)
    {
        auto* const line = canvas.row(y);
        int x = part.x;
        for (; x <= part.x + part.width - 8; x += 8)
        {
            line[x] = line[x + 1] = line[x + 2] = line[x + 3] = colour;
            line[x + 4] = line[x + 5] = line[x + 6] = line[x + 7] = colour;
        }
        for (; x < part.x + part.width; ++x)
        {
            line[x] = colour;
        }
    }
}

// `source` is the pixel shown at (area.x, area.y); its rows are `pitch` pixels
// apart. An alpha picture is premultiplied. The pixels are read once each: a
// program may write them meanwhile.
constexpr void draw(const Canvas& canvas, const std::uint32_t* source, int pitch, bool alpha, const Rect& area)
{
    const auto part = area.intersection(canvas.clip);
    // A narrow caret has no complete group of four pixels on any row.
    if (!alpha && part.width < 4)
    {
        for (int y = part.y; y < part.y + part.height; ++y)
        {
            const auto* from = source + static_cast<std::ptrdiff_t>(y - area.y) * pitch;
            auto* line = canvas.row(y);
            for (int x = part.x; x < part.x + part.width; ++x)
            {
                line[x] = from[x - area.x] & 0xffffff;
            }
        }
        return;
    }
    for (int y = part.y; y < part.y + part.height; ++y)
    {
        const auto* const from = source + static_cast<std::ptrdiff_t>(y - area.y) * pitch;
        auto* const line = canvas.row(y);
        if (!alpha)
        {
            int x = part.x;
            for (; x <= part.x + part.width - 4; x += 4)
            {
                const auto* pixel = from + (x - area.x);
                const auto a = pixel[0], b = pixel[1], c = pixel[2], d = pixel[3];
                line[x] = a & 0xffffff;
                line[x + 1] = b & 0xffffff;
                line[x + 2] = c & 0xffffff;
                line[x + 3] = d & 0xffffff;
            }
            for (; x < part.x + part.width; ++x)
            {
                line[x] = from[x - area.x] & 0xffffff;
            }
            continue;
        }
        for (int x = part.x; x < part.x + part.width; ++x)
        {
            const std::uint32_t pixel = static_cast<const volatile std::uint32_t*>(from)[x - area.x];
            const std::uint32_t rest = 255 - (pixel >> 24);
            if (rest == 0)
            {
                line[x] = pixel & 0xffffff;
                continue;
            }
            std::uint32_t result = 0;
            for (int shift = 0; shift < 24; shift += 8)
            {
                const std::uint32_t sum = ((pixel >> shift) & 0xff) + (((line[x] >> shift) & 0xff) * rest + 127) / 255;
                // More colour than alpha is the program's mistake; it stays in its channel.
                result |= (sum < 255 ? sum : 255) << shift;
            }
            line[x] = result;
        }
    }
}

// An 8-bit coverage mask in one colour, cut to `area`.
constexpr void draw_mask(
    const Canvas& canvas,
    std::uint32_t colour,
    const std::uint8_t* mask,
    int pitch,
    const Rect& area
)
{
    const auto part = area.intersection(canvas.clip);
    for (int y = part.y; y < part.y + part.height; ++y)
    {
        const auto* const from = mask + static_cast<std::ptrdiff_t>(y - area.y) * pitch;
        auto* const line = canvas.row(y);
        for (int x = part.x; x < part.x + part.width; ++x)
        {
            if (from[x - area.x])
            {
                line[x] = mix(line[x], colour, from[x - area.x]);
            }
        }
    }
}

// A rectangle with rounded top corners and, with `bottom`, bottom corners. The
// corners' pixels blend by coverage (8 by 8 samples).
constexpr std::uint32_t corner_coverage(int radius, int column, int row)
{
    std::uint32_t inside = 0;
    for (int sample = 0; sample < 64; ++sample)
    {
        const int dx = 16 * (radius - column) - 1 - 2 * (sample % 8);
        const int dy = 16 * (radius - row) - 1 - 2 * (sample / 8);
        inside += dx * dx + dy * dy <= 256 * radius * radius;
    }
    return inside * 255 / 64;
}

template <int Radius>
inline constexpr auto corners = []
{
    std::array<std::uint8_t, Radius * Radius> mask{};
    for (int i = 0; i < Radius * Radius; ++i)
    {
        mask[i] = corner_coverage(Radius, i % Radius, i / Radius);
    }
    return mask;
}();

inline void fill_round(const Canvas& canvas, std::uint32_t colour, const Rect& area, int radius, bool bottom)
{
    if (area.intersection(canvas.clip).empty())
    {
        return;
    }
    if (radius <= 0 || area.width < 2 * radius || area.height < 2 * radius)
    {
        fill(canvas, colour, area);
        return;
    }
    fill(canvas, colour, {area.x + radius, area.y, area.width - 2 * radius, radius});
    fill(canvas, colour, {area.x, area.y + radius, area.width, area.height - radius - (bottom ? radius : 0)});
    if (bottom)
    {
        fill(canvas, colour, {area.x + radius, area.y + area.height - radius, area.width - 2 * radius, radius});
    }
    const auto blend = [&](int x, int y, std::uint32_t coverage)
    {
        if (coverage && canvas.clip.contains({x, y, 1, 1}))
        {
            canvas.row(y)[x] = mix(canvas.row(y)[x], colour, coverage);
        }
    };
    for (int row = 0; row < radius; ++row)
    {
        for (int column = 0; column < radius; ++column)
        {
            const auto coverage = radius == OK_THEME_RADIUS_WINDOW
                                      ? corners<OK_THEME_RADIUS_WINDOW>[row * radius + column]
                                  : radius == 6 ? corners<6>[row * radius + column]
                                  : radius == 4 ? corners<4>[row * radius + column]
                                  : radius == 3 ? corners<3>[row * radius + column]
                                                : corner_coverage(radius, column, row);
            const int left = area.x + column;
            const int right = area.x + area.width - 1 - column;
            blend(left, area.y + row, coverage);
            blend(right, area.y + row, coverage);
            if (bottom)
            {
                blend(left, area.y + area.height - 1 - row, coverage);
                blend(right, area.y + area.height - 1 - row, coverage);
            }
        }
    }
}
} // namespace ok::screen
