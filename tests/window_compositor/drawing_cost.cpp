#include "../../apps/window-compositor/scene.hpp"

#include <cstdio>
using namespace ok::screen;
extern "C" void cost_begin();
extern "C" void cost_end();

extern "C" void scene_cost(int clock_x, int clock_width)
{
    constexpr Rect screen{0, 0, 1024, 768};
    static std::uint32_t pixels[1024 * 768], source[720 * 480];
    static Scene scene;
    scene.count = 1;
    auto& item = scene.items[0];
    item.window = 1;
    item.framed = true;
    item.content = {120, 130, 720, 480};
    item.pixels = source;
    item.pitch = 720;
    Canvas canvas{pixels, 1024, screen};
    Damage all(screen);
    all.add_everything();
    compose(scene, canvas, all);
    puts("compositor frame");
    cost_begin();
    compose(scene, canvas, all);
    cost_end();
    static Scene before;
    before = scene;
    item.damage_count = 1;
    for (int w : {2, 620})
    {
        item.damage[0] = {80, 40, w, w == 2 ? 20 : 360};
        Damage change(screen);
        puts(w == 2 ? "caret difference" : "scroll difference");
        cost_begin();
        difference(before, scene, change);
        cost_end();
        puts(w == 2 ? "caret compose" : "scroll compose");
        cost_begin();
        compose(scene, canvas, change);
        cost_end();
    }

    auto& panel = scene.items[scene.count++];
    panel.window = 2;
    panel.content = {0, 0, screen.width, OK_THEME_PANEL_HEIGHT};
    panel.pixels = source;
    panel.pitch = screen.width;
    item.damage_count = 0;
    before = scene;
    panel.damage_count = 1;
    panel.damage[0] = {clock_x, 0, clock_width, panel.content.height};
    Damage clock(screen);
    puts("clock composition");
    cost_begin();
    difference(before, scene, clock);
    compose(scene, canvas, clock);
    cost_end();
}
