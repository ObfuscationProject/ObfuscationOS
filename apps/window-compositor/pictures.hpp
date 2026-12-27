// The current scene's pictures, mapped read only from /dev/windows.
#pragma once

#include "scene.hpp"

namespace ok::screen
{
class Pictures
{
public:
    // Release old mappings before competing for slots in the new scene.
    void drop_unused(std::span<const ok_window_scene_window> scene);

    // A missing picture leaves an empty frame until its next attempt.
    const std::uint32_t* get(int windows, const ok_window_scene_window& window, std::uint64_t now_ms);

    // Milliseconds to the next attempt, or -1 for an indefinite poll.
    [[nodiscard]] int timeout(std::uint64_t now_ms) const;

private:
    struct Entry
    {
        std::uint32_t window{};
        std::uint32_t picture{};
        std::uint64_t length{};
        const std::uint32_t* pixels{};
        std::uint64_t retry_ms{};
        int delay_ms{};

        [[nodiscard]] bool matches(const ok_window_scene_window& item) const
        {
            return window == item.window && picture == item.picture;
        }
    };

    std::array<Entry, OK_WINDOW_MAX_DESKTOP_WINDOWS> entries_{};
};
} // namespace ok::screen
