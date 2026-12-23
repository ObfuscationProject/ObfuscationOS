#pragma once
// The HID report descriptor subset an absolute pointer needs (HID 1.11,
// section 6.2.2): the report that carries absolute X and Y of the Generic
// Desktop page, their logical ranges, the Button page's first buttons and a
// relative wheel. Pure (no device access), so
// tests/drivers/hid_report_tests.cpp drives it on the host. Descriptors are
// untrusted device data: every malformed or oversized one is refused.

#include <ok/core/types.hpp>

#include <span>

namespace os::drivers::usb::hid
{
using ok::i32;
using ok::u16;
using ok::u32;
using ok::u8;
using ok::usize;

inline constexpr u8 max_buttons = 5; // left, right, middle, side, extra

struct Field
{
    u16 bit{0}; // Offset in the report, after the report ID byte.
    u8 bits{0}; // 0: the report has no such field.
    i32 minimum{0}, maximum{0};
};

struct PointerReport
{
    u8 id{0}; // 0: reports carry no ID byte.
    Field x{}, y{}, wheel{};
    Field buttons[max_buttons]{};
};

namespace detail
{
inline constexpr usize max_reports = 8, max_usages = 32, max_stack = 4;
inline constexpr u16 max_report_bits = 64 * 8;
inline constexpr u32 desktop_x = 0x10030, desktop_y = 0x10031, desktop_wheel = 0x10038, button_page = 0x90000;

struct Global
{
    u32 usage_page{0}, report_size{0}, report_count{0};
    i32 logical_minimum{0};
    u32 logical_maximum_bits{0}; // As transferred; its sign depends on the minimum.
    u8 logical_maximum_size{0};
    u8 report_id{0};
};

constexpr i32 sign_extend(u32 value, u32 bits)
{
    if (!bits || bits >= 32)
    {
        return static_cast<i32>(value);
    }
    const u32 sign = 1u << (bits - 1);
    return static_cast<i32>(((value & ((1u << bits) - 1)) ^ sign) - sign);
}

// A maximum is signed when the minimum is negative; many devices write an
// unsigned one of the same width otherwise.
constexpr i32 logical_maximum(const Global& global)
{
    const auto value = sign_extend(global.logical_maximum_bits, global.logical_maximum_size * 8u);
    if (value < 0 && global.logical_minimum >= 0 && global.logical_maximum_size < 4)
    {
        return static_cast<i32>(global.logical_maximum_bits);
    }
    return value;
}
} // namespace detail

// Finds the first report with absolute X and Y. False when the descriptor is
// malformed or describes no absolute pointer.
inline bool parse_pointer(std::span<const u8> descriptor, PointerReport& result)
{
    using namespace detail;

    struct Candidate
    {
        bool used{false};
        u32 bits{0};
        PointerReport report{};
    };

    Candidate candidates[max_reports]{};
    Global global{}, stack[max_stack]{};
    usize depth = 0;
    u32 usages[max_usages]{}, usage_minimum = 0;
    usize usage_count = 0;
    bool have_minimum = false;
    auto candidate = [&](u8 id) -> Candidate*
    {
        for (auto& item : candidates)
        {
            if (item.used && item.report.id == id)
            {
                return &item;
            }
        }
        for (auto& item : candidates)
        {
            if (!item.used)
            {
                item.used = true;
                item.report.id = id;
                return &item;
            }
        }
        return nullptr;
    };
    for (usize at = 0; at < descriptor.size();)
    {
        const u8 prefix = descriptor[at++];
        if (prefix == 0xfe) // A long item: its size byte, a tag byte, the data.
        {
            if (at + 2 > descriptor.size() || descriptor[at] > descriptor.size() - at - 2)
            {
                return false;
            }
            at += 2u + descriptor[at];
            continue;
        }
        const usize size = (prefix & 3) == 3 ? 4 : prefix & 3;
        if (size > descriptor.size() - at)
        {
            return false;
        }
        u32 value = 0;
        for (usize i = 0; i < size; ++i)
        {
            value |= u32{descriptor[at + i]} << (8 * i);
        }
        at += size;
        const u8 item = prefix & 0xfc;
        switch (item)
        {
            // Global items.
            case 0x04:
                global.usage_page = value << 16;
                break;
            case 0x14:
                global.logical_minimum = sign_extend(value, static_cast<u32>(size * 8));
                break;
            case 0x24:
                global.logical_maximum_bits = value;
                global.logical_maximum_size = static_cast<u8>(size);
                break;
            case 0x74:
                global.report_size = value;
                break;
            case 0x94:
                global.report_count = value;
                break;
            case 0x84:
                if (!value || value > 0xff)
                {
                    return false;
                }
                global.report_id = static_cast<u8>(value);
                break;
            case 0xa4:
                if (depth == max_stack)
                {
                    return false;
                }
                stack[depth++] = global;
                break;
            case 0xb4:
                if (!depth)
                {
                    return false;
                }
                global = stack[--depth];
                break;
            // Local items.
            case 0x08:
                if (usage_count < max_usages)
                {
                    usages[usage_count++] = size == 4 ? value : global.usage_page | value;
                }
                break;
            case 0x18:
                usage_minimum = size == 4 ? value : global.usage_page | value;
                have_minimum = true;
                break;
            case 0x28:
            {
                const u32 maximum = size == 4 ? value : global.usage_page | value;
                if (!have_minimum || maximum < usage_minimum)
                {
                    return false;
                }
                for (u32 usage = usage_minimum; usage <= maximum && usage_count < max_usages; ++usage)
                {
                    usages[usage_count++] = usage;
                }
                have_minimum = false;
                break;
            }
            // Main items.
            case 0x80: // Input
            {
                auto* target = candidate(global.report_id);
                if (!target || global.report_size > 32 || global.report_count > max_report_bits)
                {
                    return false;
                }
                const u32 bits = global.report_size * global.report_count;
                if (bits > max_report_bits || target->bits + bits > max_report_bits)
                {
                    return false;
                }
                const bool data = !(value & 1), variable = value & 2, relative = value & 4;
                for (u32 index = 0;
                     data && variable && usage_count && global.report_size && index < global.report_count;
                     ++index)
                {
                    // The last usage repeats for the remaining fields.
                    const u32 usage = usages[index < usage_count ? index : usage_count - 1];
                    const Field field{
                        static_cast<u16>(target->bits + index * global.report_size),
                        static_cast<u8>(global.report_size),
                        global.logical_minimum,
                        logical_maximum(global)
                    };
                    auto& report = target->report;
                    if (usage == desktop_x && !relative && !report.x.bits)
                    {
                        report.x = field;
                    }
                    else if (usage == desktop_y && !relative && !report.y.bits)
                    {
                        report.y = field;
                    }
                    else if (usage == desktop_wheel && relative && !report.wheel.bits)
                    {
                        report.wheel = field;
                    }
                    else if (
                        usage > button_page && usage <= button_page + max_buttons
                        && !report.buttons[usage - button_page - 1].bits
                    )
                    {
                        report.buttons[usage - button_page - 1] = field;
                    }
                }
                target->bits += bits;
                usage_count = 0;
                have_minimum = false;
                break;
            }
            case 0x90: // Output
            case 0xb0: // Feature
            case 0xa0: // Collection
            case 0xc0: // End collection
                usage_count = 0;
                have_minimum = false;
                break;
            default:
                break; // Physical ranges, units, strings and reserved items.
        }
    }
    for (const auto& item : candidates)
    {
        if (item.used && item.report.x.bits && item.report.y.bits && item.report.x.minimum < item.report.x.maximum
            && item.report.y.minimum < item.report.y.maximum)
        {
            result = item.report;
            return true;
        }
    }
    return false;
}

// Reads one field of a report whose bytes start after the ID byte. False when
// the report is too short or the value is outside the logical range (the HID
// "null state": the axis has no position now).
inline bool read_field(std::span<const u8> report, const Field& field, i32& value)
{
    if (!field.bits || usize{field.bit} + field.bits > report.size() * 8)
    {
        return false;
    }
    u32 raw = 0;
    for (u32 i = 0; i < field.bits; ++i)
    {
        const u32 bit = u32{field.bit} + i;
        raw |= static_cast<u32>((report[bit / 8] >> (bit % 8)) & 1) << i;
    }
    value = field.minimum < 0 ? detail::sign_extend(raw, field.bits) : static_cast<i32>(raw);
    return value >= field.minimum && value <= field.maximum;
}
} // namespace os::drivers::usb::hid
