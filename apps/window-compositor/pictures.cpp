#include "pictures.hpp"

#include <sys/mman.h>
#include <sys/types.h>

namespace ok::screen
{
void Pictures::drop_unused(std::span<const ok_window_scene_window> scene)
{
    for (auto& entry : entries_)
    {
        if (!entry.window)
        {
            continue;
        }
        bool used = false;
        for (const auto& item : scene)
        {
            used |= entry.matches(item);
        }
        if (!used)
        {
            if (entry.pixels)
            {
                munmap(const_cast<std::uint32_t*>(entry.pixels), static_cast<std::size_t>(entry.length));
            }
            entry = {};
        }
    }
}

const std::uint32_t* Pictures::get(int windows, const ok_window_scene_window& window, std::uint64_t now_ms)
{
    Entry* slot = nullptr;
    for (auto& entry : entries_)
    {
        if (entry.matches(window))
        {
            if (entry.pixels || entry.retry_ms > now_ms)
            {
                return entry.pixels;
            }
            slot = &entry;
            break;
        }
        if (!entry.window)
        {
            slot = &entry;
        }
    }
    // At most one entry per window after drop_unused().
    if (!slot)
    {
        return nullptr;
    }
    void* const pixels = mmap(
        nullptr,
        static_cast<std::size_t>(window.length),
        PROT_READ,
        MAP_SHARED,
        windows,
        static_cast<off_t>(window.offset)
    );
    slot->window = window.window;
    slot->picture = window.picture;
    if (pixels == MAP_FAILED)
    {
        constexpr int longest = 1000;
        const int delay = slot->delay_ms ? 2 * slot->delay_ms : 25;
        slot->delay_ms = delay < longest ? delay : longest;
        slot->retry_ms = now_ms + slot->delay_ms;
        return nullptr;
    }
    slot->length = window.length;
    slot->pixels = static_cast<const std::uint32_t*>(pixels);
    slot->retry_ms = 0;
    return slot->pixels;
}

int Pictures::timeout(std::uint64_t now_ms) const
{
    int wait = -1;
    for (const auto& entry : entries_)
    {
        if (entry.retry_ms)
        {
            const int left = entry.retry_ms > now_ms ? static_cast<int>(entry.retry_ms - now_ms) : 0;
            if (wait < 0 || left < wait)
            {
                wait = left;
            }
        }
    }
    return wait;
}
} // namespace ok::screen
