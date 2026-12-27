// Keep the title cache independent of the font renderer.
#include "titles.hpp"

#include <sys/ioctl.h>

#include <stdlib.h>

namespace ok::screen
{
TitleMask Titles::get(int windows, std::uint32_t window, std::uint32_t serial, int widest)
{
    Entry* free_entry = nullptr;
    Entry* entry = nullptr;
    for (auto& each : entries_)
    {
        if (each.window == window)
        {
            entry = &each;
            break;
        }
        if (!each.window && !free_entry)
        {
            free_entry = &each;
        }
    }
    if (entry && entry->serial == serial && entry->room == widest)
    {
        return entry->mask;
    }
    entry = entry ? entry : free_entry;
    if (!entry)
    {
        return {};
    }
    free(const_cast<std::uint8_t*>(entry->mask.pixels));
    *entry = {};
    if (widest <= 0)
    {
        return {};
    }
    ok_window_title record{};
    record.size = sizeof(record);
    record.window = window;
    // A hidden desktop can return with the same title serial.
    if (ioctl(windows, OK_WINDOW_IOC_GET_TITLE, &record) == 0)
    {
        record.title[OK_WINDOW_TEXT_CAPACITY - 1] = '\0';
        TitleMask mask{};
        if (draw_title(record.title, widest, mask))
        {
            *entry = {window, record.serial, widest, mask};
        }
        else
        {
            retry_ = true;
        }
    }
    return entry->mask;
}

void Titles::drop_others(std::span<const ok_window_scene_window> scene)
{
    retry_ = false;
    for (auto& entry : entries_)
    {
        bool shown = false;
        for (const auto& item : scene)
        {
            shown |= item.window == entry.window;
        }
        if (entry.window && !shown)
        {
            free(const_cast<std::uint8_t*>(entry.mask.pixels));
            entry = {};
        }
    }
}
} // namespace ok::screen
