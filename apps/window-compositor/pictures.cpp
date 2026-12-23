#include "pictures.hpp"

#include <sys/mman.h>
#include <sys/types.h>

namespace ok::screen
{
void Pictures::drop(Entry& entry)
{
    munmap(const_cast<std::uint32_t*>(entry.pixels), static_cast<std::size_t>(entry.length));
    entry = {};
}

const std::uint32_t* Pictures::get(int windows, const ok_window_scene_window& window, std::uint32_t scene)
{
    for (auto& entry : entries_)
    {
        if (entry.pixels && entry.window == window.window && entry.picture == window.picture)
        {
            entry.used = scene;
            return entry.pixels;
        }
    }
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        for (auto& entry : entries_)
        {
            if (entry.pixels)
            {
                continue;
            }
            void* const pixels = mmap(
                nullptr,
                static_cast<std::size_t>(window.length),
                PROT_READ,
                MAP_SHARED,
                windows,
                static_cast<off_t>(window.offset)
            );
            if (pixels == MAP_FAILED)
            {
                break;
            }
            entry = {
                window.window,
                window.picture,
                static_cast<int>(window.width),
                static_cast<int>(window.height),
                window.length,
                static_cast<const std::uint32_t*>(pixels),
                scene
            };
            return entry.pixels;
        }
        for (auto& entry : entries_)
        {
            if (entry.pixels && entry.used != scene)
            {
                drop(entry);
            }
        }
    }
    return nullptr;
}

void Pictures::drop_unused(const Scene& now, std::uint32_t scene)
{
    for (auto& entry : entries_)
    {
        if (!entry.pixels || entry.used == scene)
        {
            continue;
        }
        bool wanted = false;
        for (const auto& item : now.windows())
        {
            wanted |=
                item.window == entry.window && item.content.width == entry.width && item.content.height == entry.height;
        }
        unsigned newer = 0;
        for (const auto& other : entries_)
        {
            newer +=
                other.pixels && other.window == entry.window && static_cast<std::int32_t>(other.used - entry.used) > 0;
        }
        if (!wanted || newer >= OK_WINDOW_MAX_BUFFERS)
        {
            drop(entry);
        }
    }
}
} // namespace ok::screen
