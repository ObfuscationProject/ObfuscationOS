// The programs' pictures, mapped read only from /dev/windows. A program draws
// into two or three in turn, so a mapping is kept for the next time; a picture's
// number names no other one as long as it is mapped.
#pragma once

#include "scene.hpp"

namespace ok::screen
{
class Pictures
{
public:
    // Null when it cannot be mapped even after giving up every mapping that
    // this scene does not use: its window then shows an empty frame.
    const std::uint32_t* get(int windows, const ok_window_scene_window& window, std::uint32_t scene);

    // Gives up what the scene's windows will not need again.
    void drop_unused(const Scene& now, std::uint32_t scene);

private:
    struct Entry
    {
        std::uint32_t window{};
        std::uint32_t picture{};
        int width{};
        int height{};
        std::uint64_t length{};
        const std::uint32_t* pixels{};
        std::uint32_t used{}; // The newest scene with it.
    };

    static void drop(Entry& entry);

    std::array<Entry, OK_WINDOW_MAX_DESKTOP_WINDOWS> entries_{};
};
} // namespace ok::screen
