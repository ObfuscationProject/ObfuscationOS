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

long long thumbnail(const Scene& scene, const Canvas& canvas, const Item& layer)
{
    // Only sample toplevels in this scene. No pixels go back to the shell.
    const auto* source = find(scene, layer.preview);
    if (!source || !source->toplevel || !source->pixels || source->content.empty())
    {
        return 0;
    }
    Rect box{layer.content.x + 14, layer.content.y + 44, 268, 152};
    const auto clip = box.intersection(canvas.clip).intersection(layer.content);
    if (clip.empty())
    {
        return 0;
    }
    const int sw = source->content.width, sh = source->content.height;
    int width = box.width, height = sh * width / sw;
    if (height > box.height)
    {
        height = box.height;
        width = sw * height / sh;
    }
    if (!width || !height)
    {
        return 0;
    }
    fill(canvas, OK_THEME_DAI, clip);
    Rect picture{box.x + (box.width - width) / 2, box.y + (box.height - height) / 2, width, height};
    const auto part = picture.intersection(clip);
    for (int y = part.y; y < part.y + part.height; ++y)
    {
        auto* row = canvas.row(y);
        auto* src = source->pixels + ((y - picture.y) * sh / height) * source->pitch;
        for (int x = part.x; x < part.x + part.width; ++x)
        {
            row[x] = src[(x - picture.x) * sw / width] & 0xffffff;
        }
    }
    return part.area();
}

template <class Paint>
void outline_strips(Rect box, Paint paint)
{
    if (box.empty())
    {
        return;
    }
    constexpr int line = OK_THEME_FOCUS_LINE;
    paint(Rect{box.x, box.y, box.width, line});
    paint(Rect{box.x, box.y + box.height - line, box.width, line});
    paint(Rect{box.x, box.y + line, line, box.height - 2 * line});
    paint(Rect{box.x + box.width - line, box.y + line, line, box.height - 2 * line});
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

unsigned edge_zone(int x, int y, Rect screen)
{
    bool top = y < grip, bottom = y >= screen.height - grip;
    if (x < grip)
    {
        return top ? 5 : bottom ? 7 : 1;
    }
    if (x >= screen.width - grip)
    {
        return top ? 6 : bottom ? 8 : 2;
    }
    return top ? 3 : 0;
}

Rect placement(unsigned zone, Rect screen)
{
    Rect work{0, OK_THEME_PANEL_HEIGHT, screen.width, screen.height - OK_THEME_PANEL_HEIGHT};
    if (work.height < 12 || work.width < 12 || !zone || zone == 4 || zone > 8)
    {
        return {};
    }
    if (zone == 3)
    {
        return work;
    }
    if (!(zone % 2))
    {
        work.x = work.width / 2;
    }
    work.width = work.x ? work.width - work.x : work.width / 2;
    if (zone >= 5)
    {
        if (zone >= 7)
        {
            work.y += work.height / 2;
            work.height -= work.height / 2;
        }
        else
        {
            work.height /= 2;
        }
    }
    return work;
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
    if (now.placement != before.placement)
    {
        const auto mark = [&](Rect strip) { damage.add(strip); };
        outline_strips(now.placement, mark);
        outline_strips(before.placement, mark);
    }
    const auto expose = [&](const Scene& scene, const Item& item, Rect area)
    {
        visible_parts(
            scene,
            area,
            [&](Rect part, std::size_t cover)
            {
                if (!cover)
                {
                    damage.add(part);
                }
            },
            static_cast<std::size_t>(&item - scene.items.data()) + 1
        );
    };
    for (const auto& old : before.windows())
    {
        if (!find(now, old.window))
        {
            expose(before, old, extent(old));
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
                expose(before, *old, extent(*old));
            }
            expose(now, item, extent(item));
            continue;
        }
        if (item.preview != old->preview)
        {
            damage.add(item.content);
        }
        else if (item.preview)
        {
            const auto* source = find(now, item.preview);
            const auto* previous = find(before, item.preview);
            if (!source != !previous
                || (source && previous
                    && (source->damage_count || !source->pixels != !previous->pixels
                        || source->content != previous->content)))
            {
                expose(now, item, item.content);
            }
        }
        if (item.framed
            && (old->focused != item.focused || old->unresponsive != item.unresponsive
                || old->title_serial != item.title_serial || !old->title.pixels != !item.title.pixels))
        {
            const auto frame = outline(item);
            expose(now, item, {frame.x, frame.y, frame.width, OK_THEME_TITLE_HEIGHT});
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
            expose(now, item, part.intersection(item.content));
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

long long mirror(const Canvas& source, const Canvas& target, const Damage& damage, bool reset)
{
    const int sw = source.clip.width, sh = source.clip.height;
    const int tw = target.clip.width, th = target.clip.height;
    if (sw <= 0 || sh <= 0 || tw <= 0 || th <= 0)
    {
        return 0;
    }
    int width = tw, height = sh * tw / sw;
    if (height > th)
    {
        height = th;
        width = sw * th / sh;
    }
    if (!width || !height)
    {
        return 0;
    }
    const int left = (tw - width) / 2, top = (th - height) / 2;
    Damage full(source.clip);
    if (reset)
    {
        fill(target, OK_THEME_INK, target.clip);
        full.add_everything();
    }
    long long copied = 0;
    for (auto area : reset ? full : damage)
    {
        const int x0 = (area.x * width + sw - 1) / sw;
        const int x1 = ((area.x + area.width) * width + sw - 1) / sw;
        const int y0 = (area.y * height + sh - 1) / sh;
        const int y1 = ((area.y + area.height) * height + sh - 1) / sh;
        for (int y = y0; y < y1; ++y)
        {
            auto* to = target.row(top + y) + left;
            const auto* from = source.row(y * sh / height);
            for (int x = x0; x < x1; ++x)
            {
                to[x] = from[x * sw / width];
            }
        }
        copied += (x1 - x0) * (y1 - y0);
    }
    return copied;
}

FramePixels compose(const Scene& scene, const Canvas& canvas, const Damage& damage)
{
    FramePixels pixels{};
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
                pixels.composed += area.area();
                if (first)
                {
                    const auto& base = scene.items[first - 1];
                    pixels.copied += area.area();
                    draw(piece, base.pixels, base.pitch, false, base.content);
                }
                else
                {
                    fill(piece, OK_THEME_INK, area);
                }
                for (; first < scene.count; ++first)
                {
                    const auto& item = scene.items[first];
                    if (item.pixels && !item.alpha)
                    {
                        pixels.copied += area.intersection(item.content).area();
                    }
                    draw_window(piece, item);
                    if (item.preview)
                    {
                        pixels.copied += thumbnail(scene, piece, item);
                    }
                }
            }
        );
        outline_strips(scene.placement, [&](Rect strip) { fill(target, OK_THEME_CINNABAR, strip); });
        draw_cursor(target, scene);
    }
    return pixels;
}
} // namespace ok::screen
