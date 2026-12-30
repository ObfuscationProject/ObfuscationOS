// The window compositor's drawing without a kernel (apps/window-compositor):
// damage, frames and the pointer. The main check: composing only what
// difference() names gives the same pixels as drawing the whole scene anew.
#include "../../apps/window-compositor/cursors.hpp"
#include "../../apps/window-compositor/scene.hpp"
#include "../../apps/window-compositor/utf8.hpp"
#include "../../lib/gui/gui.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

using namespace ok::screen;

static std::size_t checks;
#define CHECK(expression)                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(expression))                                                                                             \
        {                                                                                                              \
            std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #expression);                                               \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (false)

namespace
{
constexpr Rect screen{0, 0, 320, 240};

struct Picture
{
    std::vector<std::uint32_t> pixels;
    int width, height;

    Picture(int wide, int high, std::uint32_t colour)
        : pixels(static_cast<std::size_t>(wide * high), colour)
        , width(wide)
        , height(high)
    {
    }
};

struct Frame
{
    // A row of guard pixels around it, which nothing may touch.
    static constexpr int pitch = screen.width + 8;
    std::vector<std::uint32_t> memory;

    Frame()
        : memory(static_cast<std::size_t>(pitch * (screen.height + 2)), 0xdeadbeef)
    {
    }

    Canvas canvas()
    {
        return {memory.data() + pitch + 4, pitch, screen};
    }

    std::uint32_t at(int x, int y)
    {
        return canvas().row(y)[x];
    }

    void draw_all(const Scene& scene)
    {
        Damage all(screen);
        all.add_everything();
        compose(scene, canvas(), all);
    }

    void check_guard() const
    {
        for (int y = 0; y < screen.height + 2; ++y)
        {
            for (int x = 0; x < pitch; ++x)
            {
                const bool inside = y > 0 && y <= screen.height && x >= 4 && x < 4 + screen.width;
                CHECK((memory[static_cast<std::size_t>(y * pitch + x)] == 0xdeadbeef) == !inside);
            }
        }
    }
};

Item window(std::uint32_t number, int x, int y, const Picture& picture)
{
    Item item{};
    item.window = number;
    item.content = {x, y, picture.width, picture.height};
    item.framed = true;
    item.pixels = picture.pixels.data();
    item.pitch = picture.width;
    return item;
}

// Clang diagnoses the temporary pointer before the first row in a constant expression.
static_assert(
    []
    {
        std::uint32_t row[8]{};
        constexpr std::uint32_t pixels[]{1, 2, 3};
        constexpr std::uint8_t mask[]{0, 255, 0};
        const Canvas canvas{row, 8, {5, 0, 2, 1}};
        constexpr Rect area{4, 0, 3, 1};
        draw(canvas, pixels, 3, false, area);
        draw_mask(canvas, 7, mask, 3, area);
        return row[4] == 0 && row[5] == 7 && row[6] == 3;
    }()
);

void frame_counts()
{
    constexpr Rect bounds{0, 0, 1024, 768};
    Picture desktop(1024, 768, OK_THEME_INK), terminal(640, 360, OK_THEME_PAPER), front(420, 400, OK_THEME_DAI);
    Picture output(1024, 768, 0);
    const Canvas canvas{output.pixels.data(), 1024, bounds};
    auto before = std::make_unique<Scene>();
    before->count = 3;
    before->items[0] = window(1, 0, 0, desktop);
    before->items[0].framed = false;
    before->items[1] = window(2, 100, 110, terminal);
    before->items[2] = window(3, 500, 160, front);
    auto now = std::make_unique<Scene>();
    const auto measure = [&](const char* name, long long expected)
    {
        Damage dirty(bounds);
        difference(*before, *now, dirty);
        const auto count = compose(*now, canvas, dirty);
        std::printf(
            "WINDOW_WORKLOAD %s composed=%lld copied=%lld scanout=%lld\n",
            name,
            count.composed,
            count.copied,
            bounds.area()
        );
        CHECK(count.composed == expected && count.copied == expected);
    };
    *now = *before;
    auto& item = now->items[1];
    item.damage[0] = {80, 64, 16, 20};
    item.damage_count = 1;
    measure("typing", 320);
    *now = *before;
    item.content.x += 40;
    item.content.y += 30;
    measure("moving", 193592);
    *now = *before;
    item.damage[0] = {0, 0, 640, 360};
    item.damage_count = 1;
    measure("scrolling", 156000);
    before->count = 1;
    *now = *before;
    now->items[0].damage[0] = bounds;
    now->items[0].damage_count = 1;
    measure("fullscreen", 786432);
}

void previews_and_mirrors()
{
    CHECK(edge_zone(0, 0, screen) == 5 && edge_zone(319, 239, screen) == 8);
    CHECK(edge_zone(120, 0, screen) == 3 && edge_zone(158, 236, screen) == 0);
    const Rect odd{0, 0, 321, 241};
    CHECK(
        placement(5, odd).area() + placement(6, odd).area() + placement(7, odd).area() + placement(8, odd).area()
        == placement(3, odd).area()
    );
    CHECK(placement(1, odd).width == 160 && placement(2, odd).width == 161);
    Picture src(4, 2, OK_THEME_PAPER), dst(7, 7, 0);
    Canvas small{src.pixels.data(), 4, {0, 0, 4, 2}}, large{dst.pixels.data(), 7, {0, 0, 7, 7}};
    Damage part(small.clip);
    CHECK(
        mirror(small, large, part, true) == 21 && large.row(1)[1] == OK_THEME_INK && large.row(2)[1] == OK_THEME_PAPER
    );
    part.add({3, 1, 1, 1});
    small.row(1)[3] = OK_THEME_DAI;
    CHECK(mirror(small, large, part, false) == 1 && large.row(4)[6] == OK_THEME_DAI);
    CHECK(large.row(4)[5] == OK_THEME_PAPER && large.row(5)[6] == OK_THEME_INK);

    auto scene = std::make_unique<Scene>();
    Picture layer(301, 215, 0);
    scene->count = 2;
    scene->items[0] = window(12, 30, 50, src);
    scene->items[0].toplevel = true;
    auto& overlay = scene->items[1];
    overlay = window(16, 0, 0, layer);
    overlay.alpha = true;
    overlay.framed = false;
    overlay.preview = 12;
    Frame partial, full;
    partial.draw_all(*scene);
    CHECK(partial.at(32, 60) == OK_THEME_PAPER);
    auto old = std::make_unique<Scene>(*scene);
    small.row(0)[0] = OK_THEME_CINNABAR;
    scene->items[0].damage_count = 1;
    scene->items[0].damage[0] = {0, 0, 1, 1};
    scene->placement = placement(8, screen);
    Damage dirty(screen);
    difference(*old, *scene, dirty);
    compose(*scene, partial.canvas(), dirty);
    full.draw_all(*scene);
    CHECK(partial.at(32, 60) == OK_THEME_CINNABAR && partial.memory == full.memory);
    *old = *scene;
    scene->items[0].damage_count = 0;
    scene->items[0].pixels = nullptr;
    Damage gone(screen);
    difference(*old, *scene, gone);
    compose(*scene, partial.canvas(), gone);
    full.draw_all(*scene);
    CHECK(partial.memory == full.memory);
    scene->items[0].pixels = src.pixels.data();
    Picture cover(320, 240, OK_THEME_INK);
    overlay = window(17, 0, 0, cover);
    *old = *scene;
    scene->items[0].content.x += 10;
    Damage hidden(screen);
    difference(*old, *scene, hidden);
    CHECK(hidden.empty());
}

void damage_rectangles()
{
    Damage damage(screen);
    CHECK(damage.empty());
    damage.add({-5, -5, 5, 5});
    damage.add({10, 10, 0, 5});
    CHECK(damage.empty());
    damage.add({-5, -5, 15, 15});
    CHECK(damage.begin()[0] == (Rect{0, 0, 10, 10}));
    damage.add({2, 2, 3, 3});
    damage.add({10, 0, 10, 10}); // Beside it: one rectangle.
    CHECK(damage.end() - damage.begin() == 1 && damage.begin()[0] == (Rect{0, 0, 20, 10}));
    damage.add({100, 100, 5, 5});
    CHECK(damage.end() - damage.begin() == 2);

    // However many are added, every pixel of each stays covered.
    std::mt19937 random(3);
    for (int round = 0; round < 200; ++round)
    {
        Damage many(screen);
        std::vector<Rect> added;
        for (int i = 0; i < 80; ++i)
        {
            added.push_back(
                {static_cast<int>(random() % 340) - 10,
                 static_cast<int>(random() % 260) - 10,
                 static_cast<int>(random() % 30),
                 static_cast<int>(random() % 30)}
            );
            many.add(added.back());
        }
        CHECK(static_cast<std::size_t>(many.end() - many.begin()) <= Damage::capacity);
        for (const auto& each : added)
        {
            const auto part = each.intersection(screen);
            for (int y = part.y; y < part.y + part.height; y += 3)
            {
                for (int x = part.x; x < part.x + part.width; x += 3)
                {
                    bool covered = false;
                    for (const auto& rect : many)
                    {
                        covered |= rect.contains({x, y, 1, 1});
                    }
                    CHECK(covered);
                }
            }
        }
    }
}

void client_damage()
{
    auto scene = std::make_unique<Scene>();
    scene->cursor = OK_WINDOW_CURSOR_HIDDEN;
    Picture under(200, 120, 0x123456), over(120, 100, 0xabcdef);
    scene->items[0] = window(1, 10, 40, under);
    scene->items[1] = window(2, 90, 60, over);
    scene->count = 2;
    long long area[3]{};
    visible_parts(*scene, screen, [&](Rect r, std::size_t first) { area[first] += r.area(); });
    CHECK(area[2] == 12000 && area[1] == 12000 && area[0] == screen.area() - 24000);
    Frame partial, full;
    partial.draw_all(*scene);
    auto before = std::make_unique<Scene>(*scene);
    gui_canvas canvas;
    gui_canvas_init(&canvas, under.pixels.data(), under.width, under.height, under.width);
    gui_damage dirty{};
    static_assert(std::size(dirty.rects) <= OK_WINDOW_MAX_DAMAGE);
    // One line continues under the front window. The status strip is separate.
    gui_damage_add(&dirty, under.width, under.height, {0, 24, 200, 26});
    gui_damage_add(&dirty, under.width, under.height, {0, 94, 200, 26});
    auto& base = scene->items[0];
    for (int i = 0; i < dirty.count; ++i)
    {
        const auto r = dirty.rects[i];
        gui_fill(&canvas, r.x, r.y, r.width, r.height, 0x55aa33);
        base.damage[base.damage_count++] = {r.x, r.y, r.width, r.height};
    }
    Damage changes(screen);
    difference(*before, *scene, changes);
    long long pixels = 0;
    for (const auto& part : changes)
    {
        pixels += part.area();
    }
    CHECK(pixels == 2 * 80 * 26);
    compose(*scene, partial.canvas(), changes);
    full.draw_all(*scene);
    CHECK(partial.memory == full.memory);
    CHECK(partial.at(30, 70) == 0x55aa33 && partial.at(100, 70) == 0xabcdef);
    base.damage_count = 1;
    base.damage[0] = {90, 24, 10, 10};
    Damage covered(screen);
    difference(*before, *scene, covered);
    CHECK(covered.empty());
    scene->items[1].alpha = before->items[1].alpha = true;
    difference(*before, *scene, covered);
    CHECK(!covered.empty() && covered.begin()->area() == 100);
    long long behind = 0;
    visible_parts(
        *scene,
        screen,
        [&](Rect r, std::size_t first)
        {
            if (first == 1)
            {
                behind += r.area();
            }
        }
    );
    CHECK(behind == 24000);
}

void what_is_drawn()
{
    auto scene = std::make_unique<Scene>();
    Frame frame;
    frame.draw_all(*scene);
    frame.check_guard();
    CHECK(frame.at(200, 200) == OK_THEME_INK && frame.at(0, 1) == OK_THEME_PAPER_HI); // The pointer's body.

    Picture red(120, 60, 0xffcc0000), glass(40, 30, 0x80008000);
    scene->items[0] = window(1, 50, 60, red);
    scene->items[0].focused = true;
    scene->items[1] = window(2, 90, 80, glass);
    scene->items[1].framed = false;
    scene->items[1].alpha = true;
    scene->count = 2;
    scene->cursor = OK_WINDOW_CURSOR_HIDDEN;
    frame.draw_all(*scene);
    frame.check_guard();
    CHECK(frame.at(0, 1) == OK_THEME_INK);
    CHECK(frame.at(50, 60) == 0xcc0000 && frame.at(169, 119) == 0xcc0000 && frame.at(95, 85) == 0x668000);
    // The frame: outer edge 32 above the picture, its line, bar and border.
    CHECK(frame.at(110, 28) == OK_THEME_CINNABAR && frame.at(110, 30) == OK_THEME_CINNABAR);
    CHECK(
        frame.at(56, 34) == OK_THEME_AGED && frame.at(110, 59) == OK_THEME_AGED_LINE
        && frame.at(110, 27) == OK_THEME_INK
    );
    CHECK(
        frame.at(48, 100) == OK_THEME_INK && frame.at(171, 100) == OK_THEME_INK && frame.at(100, 121) == OK_THEME_INK
    );
    CHECK(
        frame.at(176, 125) == OK_THEME_SHADOW && frame.at(177, 100) == OK_THEME_INK
        && frame.at(100, 126) == OK_THEME_SHADOW
    );
    // The kernel's button cells, from the right: close, maximize, minimize.
    CHECK(frame.at(143, 40) == OK_THEME_CINNABAR && frame.at(154, 45) == OK_THEME_PAPER_HI);
    CHECK(frame.at(111, 40) == OK_THEME_PAPER_HI && frame.at(79, 40) == OK_THEME_PAPER_HI);
    CHECK(frame.at(117, 40) == OK_THEME_INK && frame.at(85, 48) == OK_THEME_INK);

    // Maximized: square corners, no shadow. Without the focus: no line.
    scene->items[0].maximized = true;
    scene->items[0].focused = false;
    frame.draw_all(*scene);
    CHECK(frame.at(48, 28) == OK_THEME_INK && frame.at(50, 30) == OK_THEME_TITLE_INACTIVE);
    CHECK(frame.at(176, 125) == OK_THEME_INK);

    // The title is cut before the buttons.
    std::vector<std::uint8_t> mask(400 * 10, 255);
    scene->items[0].title = {mask.data(), 400, 400, 10};
    Picture wide(200, 20, 0xffffffff);
    scene->items[0].pixels = wide.pixels.data();
    scene->items[0].pitch = 200;
    scene->items[0].content = {50, 60, 200, 20};
    frame.draw_all(*scene);
    CHECK(frame.at(61, 45) == OK_THEME_TITLE_INACTIVE && frame.at(62, 45) == OK_THEME_TITLE_INACTIVE_TEXT);
    CHECK(frame.at(145, 45) == OK_THEME_TITLE_INACTIVE_TEXT && frame.at(146, 45) == OK_THEME_TITLE_INACTIVE);

    // Every shape has its hot spot inside and more than an outline.
    for (std::uint32_t cursor = 0; cursor < OK_WINDOW_CURSOR_HIDDEN; ++cursor)
    {
        const auto* shape = cursor_shape(cursor);
        int body = 0;
        for (int y = 0; y < shape->height; ++y)
        {
            for (int x = 0; x < shape->width; ++x)
            {
                CHECK(shape->at(x, y) == ' ' || shape->at(x, y) == '.' || shape->at(x, y) == 'X');
                body += shape->at(x, y) == '.';
            }
        }
        CHECK(body > 10 && shape->at(shape->hot_x, shape->hot_y) != ' ');
        CHECK(cursor == 0 || shape != cursor_shape(0));
    }
}

void missing_picture()
{
    Picture red(200, 100, 0xffcc0000);
    auto scene = std::make_unique<Scene>();
    scene->items[0] = window(1, 50, 60, red);
    scene->items[0].pixels = nullptr;
    scene->count = 1;
    scene->pointer_x = 75;
    scene->pointer_y = 85;
    Frame partly, whole;
    partly.draw_all(*scene);
    auto before = std::make_unique<Scene>(*scene);
    scene->pointer_x += 50;
    Damage damage(screen);
    difference(*before, *scene, damage);
    compose(*scene, partly.canvas(), damage);
    whole.draw_all(*scene);
    CHECK(partly.at(75, 85) == OK_THEME_INK);
    CHECK(partly.memory == whole.memory);
}

void titles_decode()
{
    const auto decode = [](const char* text)
    {
        std::vector<std::uint32_t> result;
        while (*text)
        {
            result.push_back(next_character(text));
        }
        CHECK(next_character(text) == 0);
        return result;
    };
    using Characters = std::vector<std::uint32_t>;
    CHECK(decode("a\xc3\xa9\xe7\xba\xa2\xf0\x9f\x98\x80") == (Characters{'a', 0xe9, 0x7ea2, 0x1f600}));
    // Cut short, too long a form, a surrogate, too large, a lone byte.
    CHECK(decode("\xe7\xba") == (Characters{0xfffd, 0xfffd}));
    CHECK(
        decode(
            "\xc0\x80"
            "b"
        )
        == (Characters{0xfffd, 0xfffd, 'b'})
    );
    CHECK(decode("\xe0\x80\xaf") == (Characters{0xfffd, 0xfffd, 0xfffd}));
    CHECK(decode("\xed\xa0\x80").size() == 3 && decode("\xf4\x90\x80\x80").size() == 4);
    CHECK(decode("\xff") == (Characters{0xfffd}));
    // Nothing reads behind the end, whatever the bytes are.
    std::mt19937 random(5);
    for (int round = 0; round < 20000; ++round)
    {
        const auto length = random() % 6;
        auto exact = std::make_unique<char[]>(length + 1);
        for (std::size_t i = 0; i < length; ++i)
        {
            exact[i] = static_cast<char>(random() % 2 ? 0x80 + random() % 128 : 1 + random() % 255);
        }
        exact[length] = 0;
        const char* at = exact.get();
        while (*at)
        {
            const char* const start = at;
            next_character(at);
            CHECK(at > start && at <= exact.get() + length);
        }
    }
}

// Two frames, one drawn in full each time and one only where it changed.
void random_changes(unsigned seed)
{
    std::mt19937 random(seed);
    const auto below = [&](int bound) { return static_cast<int>(random() % static_cast<unsigned>(bound)); };
    std::vector<std::unique_ptr<Picture>> pictures;
    std::vector<std::uint8_t> mask(300 * 12);
    for (auto& cell : mask)
    {
        cell = static_cast<std::uint8_t>(random());
    }
    const auto paint = [&](bool alpha)
    {
        auto made = std::make_unique<Picture>(1 + below(250), 1 + below(180), 0);
        for (auto& pixel : made->pixels)
        {
            const std::uint32_t opacity = alpha ? random() % 256 : 255;
            pixel = opacity << 24 | (random() % (opacity + 1)) << 16 | (random() % (opacity + 1)) << 8;
        }
        pictures.push_back(std::move(made));
        return pictures.back().get();
    };
    auto before = std::make_unique<Scene>();
    auto now = std::make_unique<Scene>();
    Frame whole, partly;
    whole.draw_all(*before);
    partly.draw_all(*before);
    std::uint32_t number = 0;
    std::size_t least = 0;
    for (int step = 0; step < 400; ++step)
    {
        *now = *before;
        for (auto& item : now->items)
        {
            item.damage_count = 0;
        }
        const auto any = [&] { return static_cast<std::size_t>(below(static_cast<int>(now->count))); };
        for (int change = below(3); change >= 0; --change)
        {
            const int what = below(12);
            if (what < 2 && now->count < 12)
            {
                const bool alpha = below(3) == 0;
                const auto* picture = paint(alpha);
                auto item = window(++number, below(360) - 40, below(280) - 40, *picture);
                item.alpha = alpha;
                item.framed = below(4) != 0;
                if (below(5) == 0)
                {
                    item.pixels = nullptr;
                }
                now->items[now->count++] = item;
            }
            else if (what == 2 && now->count)
            {
                const auto at = any();
                for (auto i = at; i + 1 < now->count; ++i)
                {
                    now->items[i] = now->items[i + 1];
                }
                now->items[--now->count] = {};
            }
            else if (what == 3 && now->count > 1)
            {
                std::swap(now->items[any()], now->items[any()]);
            }
            else if (what == 4 && now->count)
            {
                auto& item = now->items[any()];
                item.content.x += below(21) - 10;
                item.content.y += below(21) - 10;
            }
            else if (what == 5 && now->count)
            {
                auto& item = now->items[any()];
                item.focused = !item.focused;
            }
            else if (what == 6 && now->count)
            {
                auto& item = now->items[any()];
                item.maximized = !item.maximized;
            }
            else if (what == 7 && now->count)
            {
                auto& item = now->items[any()];
                ++item.title_serial;
                item.title = below(4) ? TitleMask{mask.data() + below(12), 300, 1 + below(280), 12} : TitleMask{};
            }
            else if (what < 10 && now->count)
            {
                // The program draws a part anew.
                auto& item = now->items[any()];
                if (item.pixels && item.damage_count < item.damage.size())
                {
                    Rect part{below(item.content.width), below(item.content.height), 0, 0};
                    part.width = 1 + below(item.content.width - part.x);
                    part.height = 1 + below(item.content.height - part.y);
                    item.damage[item.damage_count++] = part;
                    auto* pixels = const_cast<std::uint32_t*>(item.pixels);
                    for (int y = part.y; y < part.y + part.height; ++y)
                    {
                        for (int x = part.x; x < part.x + part.width; ++x)
                        {
                            pixels[y * item.pitch + x] ^= item.alpha ? 0 : 0x00a5c3;
                        }
                    }
                }
            }
            else if (what == 10)
            {
                now->cursor = static_cast<std::uint32_t>(below(11));
            }
            else
            {
                now->pointer_x = below(screen.width);
                now->pointer_y = below(screen.height);
            }
        }
        now->desktop = below(60) == 0 ? now->desktop + 1 : now->desktop;
        Damage damage(screen);
        difference(*before, *now, damage);
        compose(*now, partly.canvas(), damage);
        whole.draw_all(*now);
        CHECK(partly.memory == whole.memory);
        least += damage.empty();
        *before = *now;
    }
    CHECK(least > 0); // Some steps change nothing, and then nothing is drawn.
    whole.check_guard();
}
} // namespace

void service_tests();

int main()
{
    frame_counts();
    previews_and_mirrors();
    service_tests();
    missing_picture();
    damage_rectangles();
    client_damage();
    what_is_drawn();
    titles_decode();
    for (unsigned seed = 1; seed <= 25; ++seed)
    {
        random_changes(seed);
    }
    std::printf("WINDOW_COMPOSITOR_MODEL_PASS checks=%zu guest=0\n", checks);
    return 0;
}
