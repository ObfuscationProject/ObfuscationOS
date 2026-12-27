#include "scene.hpp"

#include "cursors.hpp"

namespace ok::screen
{
namespace
{
const Item* find(const Scene& scene, std::uint32_t window)
{
    for (const auto& item : scene.windows())
    {
        if (item.window == window)
        {
            return &item;
        }
    }
    return nullptr;
}

// The next window from `at` on that the other scene has too.
std::size_t next_common(const Scene& scene, const Scene& other, std::size_t at)
{
    while (at < scene.count && !find(other, scene.items[at].window))
    {
        ++at;
    }
    return at;
}

void draw_box(const Canvas& canvas, std::uint32_t colour, const Rect& box)
{
    fill_round(canvas, OK_THEME_INK, box, 4, true);
    fill_round(canvas, colour, {box.x + 1, box.y + 1, box.width - 2, box.height - 2}, 3, true);
}

// The kernel's cells at the right end of the title bar: minimize, maximize, close.
void draw_buttons(const Canvas& canvas, const Item& item, const Rect& frame)
{
    constexpr int size = OK_THEME_CLOSE_SIZE;
    const int top = frame.y + OK_THEME_FOCUS_LINE + (OK_THEME_TITLE_HEIGHT - OK_THEME_FOCUS_LINE - size) / 2;
    const auto cell = [&](int from_right)
    {
        return Rect{
            item.content.x + item.content.width - from_right * button_width + (button_width - size) / 2,
            top,
            size,
            size
        };
    };
    if (item.content.width >= button_width)
    {
        const auto close = cell(1);
        draw_box(canvas, OK_THEME_CINNABAR, close);
        for (int step = 8; step < size - 9; ++step)
        {
            fill(canvas, OK_THEME_PAPER_HI, {close.x + step, top + step, 2, 2});
            fill(canvas, OK_THEME_PAPER_HI, {close.x + size - 2 - step, top + step, 2, 2});
        }
    }
    if (item.content.width >= 2 * button_width)
    {
        const auto box = cell(2);
        draw_box(canvas, OK_THEME_PAPER_HI, box);
        // An empty square, or two when the button brings the old size back.
        const auto square = [&](int x, int y, int edge)
        {
            fill(canvas, OK_THEME_INK, {box.x + x, box.y + y, edge, edge});
            fill(canvas, OK_THEME_PAPER_HI, {box.x + x + 2, box.y + y + 2, edge - 4, edge - 4});
        };
        if (item.maximized)
        {
            square(9, 6, 9);
            square(6, 9, 9);
        }
        else
        {
            square(7, 7, 10);
        }
    }
    if (item.content.width >= 3 * button_width)
    {
        const auto box = cell(3);
        draw_box(canvas, OK_THEME_PAPER_HI, box);
        fill(canvas, OK_THEME_INK, {box.x + 7, box.y + size - 9, size - 14, 2});
    }
}

void draw_frame(const Canvas& canvas, const Item& item)
{
    const auto frame = outline(item);
    const int radius = item.maximized ? 0 : OK_THEME_RADIUS_WINDOW;
    const int inner = item.maximized ? 0 : radius - border;
    constexpr int bar_height = OK_THEME_TITLE_HEIGHT;
    fill_round(canvas, OK_THEME_INK, frame, radius, false);
    if (item.focused)
    {
        // The focus line follows the outline's top edge; the sides stay ink.
        const int below = item.maximized ? OK_THEME_FOCUS_LINE : radius;
        fill_round(canvas, OK_THEME_CINNABAR, {frame.x, frame.y, frame.width, bar_height}, radius, false);
        fill(canvas, OK_THEME_INK, {frame.x, frame.y + below, border, bar_height - below});
        fill(canvas, OK_THEME_INK, {frame.x + frame.width - border, frame.y + below, border, bar_height - below});
    }
    const int line = item.focused ? OK_THEME_FOCUS_LINE : border;
    const std::uint32_t bar = item.unresponsive ? OK_THEME_GAMBOGE
                              : item.focused    ? OK_THEME_AGED
                                                : OK_THEME_TITLE_INACTIVE;
    fill_round(
        canvas,
        bar,
        {frame.x + border, frame.y + line, frame.width - 2 * border, bar_height - line},
        inner,
        false
    );
    fill(canvas, OK_THEME_AGED_LINE, {frame.x + border, frame.y + bar_height - 1, frame.width - 2 * border, 1});
    draw_buttons(canvas, item, frame);
    const int left = item.content.x + 12;
    const int room = title_room(item);
    if (item.title.pixels && room > 0)
    {
        const Rect area{
            left,
            frame.y + OK_THEME_FOCUS_LINE + (bar_height - OK_THEME_FOCUS_LINE - item.title.height) / 2,
            item.title.width < room ? item.title.width : room,
            item.title.height
        };
        const std::uint32_t ink = item.focused ? OK_THEME_TEXT : OK_THEME_TITLE_INACTIVE_TEXT;
        draw_mask(canvas, ink, item.title.pixels, item.title.pitch, area);
    }
}

bool casts_shadow(const Item& item)
{
    return item.framed && !item.maximized;
}

void draw_window(const Canvas& canvas, const Item& item)
{
    if (extent(item).intersection(canvas.clip).empty())
    {
        return;
    }
    if (casts_shadow(item))
    {
        auto under = outline(item);
        under.x += shadow;
        under.y += shadow;
        fill_round(canvas, OK_THEME_SHADOW, under, OK_THEME_RADIUS_WINDOW, false);
    }
    // Under a picture that covers it, a frame shows only around it.
    if (item.framed && (!item.pixels || item.alpha || !item.content.contains(canvas.clip)))
    {
        draw_frame(canvas, item);
    }
    if (item.pixels)
    {
        draw(canvas, item.pixels, item.pitch, item.alpha, item.content);
    }
}

void draw_cursor(const Canvas& canvas, const Scene& scene)
{
    const auto* shape = cursor_shape(scene.cursor);
    const auto area = cursor_area(scene).intersection(canvas.clip);
    for (int y = area.y; shape && y < area.y + area.height; ++y)
    {
        for (int x = area.x; x < area.x + area.width; ++x)
        {
            const char cell = shape->at(x - scene.pointer_x + shape->hot_x, y - scene.pointer_y + shape->hot_y);
            if (cell != ' ')
            {
                canvas.row(y)[x] = cell == 'X' ? OK_THEME_INK : OK_THEME_PAPER_HI;
            }
        }
    }
}
} // namespace

Rect outline(const Item& item)
{
    const auto& content = item.content;
    if (!item.framed)
    {
        return content;
    }
    return {
        content.x - border,
        content.y - title_height - border,
        content.width + 2 * border,
        content.height + title_height + 2 * border
    };
}

Rect extent(const Item& item)
{
    auto area = outline(item);
    if (casts_shadow(item))
    {
        area.width += shadow;
        area.height += shadow;
    }
    return area;
}

Rect cursor_area(const Scene& scene)
{
    const auto* shape = cursor_shape(scene.cursor);
    if (!shape)
    {
        return {};
    }
    return {scene.pointer_x - shape->hot_x, scene.pointer_y - shape->hot_y, shape->width, shape->height};
}

void difference(const Scene& before, const Scene& now, Damage& damage)
{
    if (before.desktop != now.desktop)
    {
        damage.add_everything();
        return;
    }
    for (const auto& old : before.windows())
    {
        if (!find(now, old.window))
        {
            damage.add(extent(old));
        }
    }
    for (std::size_t index = 0; index < now.count; ++index)
    {
        const auto& item = now.items[index];
        const auto* const old = find(before, item.window);
        if (!old || old->framed != item.framed || old->alpha != item.alpha || old->maximized != item.maximized
            || !(old->content == item.content) || !old->pixels != !item.pixels)
        {
            if (old)
            {
                damage.add(extent(*old));
            }
            damage.add(extent(item));
            continue;
        }
        if (item.framed
            && (old->focused != item.focused || old->unresponsive != item.unresponsive
                || old->title_serial != item.title_serial || !old->title.pixels != !item.title.pixels))
        {
            const auto frame = outline(item);
            damage.add({frame.x, frame.y, frame.width, OK_THEME_TITLE_HEIGHT});
        }
        if (!item.pixels)
        {
            continue;
        }
        for (std::size_t i = 0; i < item.damage_count; ++i)
        {
            auto part = item.damage[i];
            part.x += item.content.x;
            part.y += item.content.y;
            // A change under an opaque picture can wait until it is exposed.
            visible_parts(
                now,
                part.intersection(item.content),
                [&](Rect area, std::size_t first)
                {
                    if (!first)
                    {
                        damage.add(area);
                    }
                },
                index + 1
            );
        }
    }
    // Windows that are above others than before.
    std::size_t was = next_common(before, now, 0);
    std::size_t is = next_common(now, before, 0);
    while (was < before.count && is < now.count)
    {
        if (before.items[was].window != now.items[is].window)
        {
            damage.add(extent(before.items[was]));
            damage.add(extent(now.items[is]));
        }
        was = next_common(before, now, was + 1);
        is = next_common(now, before, is + 1);
    }
    if (before.cursor != now.cursor || before.pointer_x != now.pointer_x || before.pointer_y != now.pointer_y)
    {
        damage.add(cursor_area(before));
        damage.add(cursor_area(now));
    }
}

void compose(const Scene& scene, const Canvas& canvas, const Damage& damage)
{
    for (const auto& part : damage)
    {
        const Canvas target{canvas.pixels, canvas.pitch, part.intersection(canvas.clip)};
        if (target.clip.empty())
        {
            continue;
        }
        visible_parts(
            scene,
            target.clip,
            [&](Rect area, std::size_t first)
            {
                const Canvas piece{target.pixels, target.pitch, area};
                if (first)
                {
                    const auto& base = scene.items[first - 1];
                    draw(piece, base.pixels, base.pitch, false, base.content);
                }
                else
                {
                    fill(piece, OK_THEME_INK, area);
                }
                for (; first < scene.count; ++first)
                {
                    draw_window(piece, scene.items[first]);
                }
            }
        );
        draw_cursor(target, scene);
    }
}
} // namespace ok::screen
