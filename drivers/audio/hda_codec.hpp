#pragma once

#include <ok/core/types.hpp>

namespace os::drivers::hda
{
using ok::u16;
using ok::u32;
using ok::u8;
using ok::usize;

// HD Audio 1.0a sections 7.3.3 and 7.3.4. A route follows input
// connections, from output pin to DAC or from ADC to microphone.
struct Widget
{
    u32 caps{}, pcm{}, pin{}, config{}, in_amp{}, out_amp{};
    u8 edges[32]{}, count{};

    u8 kind() const
    {
        return (caps >> 20) & 15;
    }

    u8 role() const
    {
        return (config >> 20) & 15;
    }

    bool port() const
    {
        return kind() == 4 && config >> 30 != 1;
    }
};

struct Route
{
    u8 nodes[128]{}, count{};
    u8 pin{}, converter{};
};

constexpr bool pcm_format(u32 caps, u32 rate, u8 bits, u16& format)
{
    constexpr u32 rates[]{8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
    constexpr u16 base[]{0x500, 0x4300, 0x200, 0x4100, 0xa00, 0x4000, 0, 0x4800, 0x800, 0x5800, 0x1800};
    constexpr u8 widths[]{8, 16, 20, 24, 32};
    for (usize i = 0; i < std::size(rates); ++i)
    {
        for (usize j = 0; j < std::size(widths); ++j)
        {
            if (rate == rates[i] && bits == widths[j] && (caps & (1u << i)) && (caps & (65536u << j)))
            {
                format = base[i] | (j << 4) | 1;
                return true;
            }
        }
    }
    return false;
}

template <class Link>
class Codec
{
public:
    explicit Codec(Link& link)
        : link_(link)
    {
    }

    bool probe(u8 address)
    {
        if (address >= 15)
        {
            return false;
        }
        address_ = address;
        u8 start, end;
        if (!range(0, start, end))
        {
            return false;
        }
        for (u8 i = start; i < end; ++i)
        {
            u32 kind;
            if (!param(i, 5, kind))
            {
                return false;
            }
            if ((kind & 255) != 1)
            {
                continue;
            }
            group_ = i;
            if (!set(i, 0x70500) || !range(i, first_, end_) || first_ < end)
            {
                return false;
            }
            u32 pcm, formats, input, output;
            if (!param(i, 10, pcm) || !param(i, 11, formats) || !param(i, 13, input) || !param(i, 18, output))
            {
                return false;
            }
            for (u8 n = first_; n < end_; ++n)
            {
                auto& w = graph_[n];
                w = {};
                if (!param(n, 9, w.caps))
                {
                    return false;
                }
                if ((w.caps & 1024) && !set(n, 0x70500))
                {
                    return false;
                }
                if (w.kind() <= 1)
                {
                    u32 types = formats;
                    w.pcm = pcm;
                    if ((w.caps & 16) && (!param(n, 10, w.pcm) || !param(n, 11, types)))
                    {
                        return false;
                    }
                    if (!(types & 1) || !(w.caps & 1))
                    {
                        w.pcm = 0;
                    }
                }
                if (w.kind() == 4 && (!param(n, 12, w.pin) || !get(n, 0xf1c00, w.config)))
                {
                    return false;
                }
                if (w.caps & 2)
                {
                    w.in_amp = input;
                    if ((w.caps & 8) && !param(n, 13, w.in_amp))
                    {
                        return false;
                    }
                }
                if (w.caps & 4)
                {
                    w.out_amp = output;
                    if ((w.caps & 8) && !param(n, 18, w.out_amp))
                    {
                        return false;
                    }
                }
                if ((w.caps & 256) && !edges(n, w))
                {
                    return false;
                }
            }
            return choose(false, output_);
        }
        return false;
    }

    bool route(bool capture, u8 tag, u32 rate = 48000, u8 bits = 16)
    {
        if (tag > 15)
        {
            return false;
        }
        auto& path = capture ? input_ : output_;
        if (!tag)
        {
            if (!path.count)
            {
                return true;
            }
            return set(path.converter, 0x70600) && set(path.pin, 0x70700);
        }
        Route next{};
        if (!choose(capture, next, rate, bits))
        {
            return false;
        }
        u16 format;
        if (!pcm_format(graph_[next.converter].pcm, rate, bits, format))
        {
            return false;
        }
        if (path.count && path.pin != next.pin && !set(path.pin, 0x70700))
        {
            return false;
        }
        if (path.converter && path.converter != next.converter && !set(path.converter, 0x70600))
        {
            return false;
        }
        path = next;
        const auto& pin = graph_[path.pin];
        const u32 ctl =
            capture ? 0x20 | ((pin.pin & (1u << 12)) ? 4 : 0) : 0x40 | ((pin.pin & 8) && pin.role() == 2 ? 128 : 0);
        if (!set(path.pin, 0x70700 | ctl) || ((pin.pin & 65536) && !set(path.pin, 0x70c02)))
        {
            return false;
        }
        if (!set(path.converter, 0x20000 | format) || !set(path.converter, 0x70600 | (u32{tag} << 4)))
        {
            return false;
        }
        return program(path, capture ? 100 : volume_, !capture && muted_);
    }

    bool select(std::string_view name)
    {
        if (name == "auto" || name == "internal")
        {
            preferred_ = 255;
        }
        else if (name == "speaker")
        {
            preferred_ = 1;
        }
        else if (name == "headphones")
        {
            preferred_ = 2;
        }
        else if (name == "line-out")
        {
            preferred_ = 0;
        }
        else
        {
            return false;
        }
        return true;
    }

    bool refresh(bool capture = false)
    {
        Route next{};
        return choose(capture, next)
               && (next.pin == (capture ? input_ : output_).pin || route(capture, capture ? 2 : 1));
    }

    bool volume(u8 level, bool mute)
    {
        if (level > 100 || !output_.count || !program(output_, level, mute))
        {
            return false;
        }
        volume_ = level;
        muted_ = mute;
        return true;
    }

    const Route& output() const
    {
        return output_;
    }

    const Route& input() const
    {
        return input_;
    }

private:
    bool get(u8 node, u32 verb, u32& value)
    {
        return link_.verb((u32{address_} << 28) | (u32{node} << 20) | verb, value) && value != ~u32{};
    }

    bool set(u8 node, u32 verb)
    {
        u32 result;
        return get(node, verb, result);
    }

    bool param(u8 node, u8 id, u32& value)
    {
        return get(node, 0xf0000 | id, value);
    }

    bool range(u8 parent, u8& start, u8& end)
    {
        u32 v;
        if (!param(parent, 4, v) || (v & 0xff00ff00u))
        {
            return false;
        }
        start = (v >> 16) & 255;
        u32 count = v & 255;
        if (!start || !count || start + count > 128)
        {
            return false;
        }
        end = start + count;
        return true;
    }

    bool edges(u8 node, Widget& w)
    {
        u32 length;
        if (!param(node, 14, length) || length > 255 || (length & 127) > std::size(w.edges))
        {
            return false;
        }
        const unsigned bits = (length & 128) ? 16 : 8;
        const u32 flag = 1u << (bits - 1);
        u32 list = 0, last = 0;
        for (u32 i = 0; i < (length & 127); ++i)
        {
            if (!(i % (32 / bits)) && !get(node, 0xf0200 | i, list))
            {
                return false;
            }
            const u32 id = list & (flag - 1);
            const bool range = list & flag;
            if (id < first_ || id >= end_ || (range && (!i || id <= last)))
            {
                return false;
            }
            for (u32 n = range ? last + 1 : id; n <= id; ++n)
            {
                if (w.count >= std::size(w.edges))
                {
                    return false;
                }
                w.edges[w.count++] = n;
            }
            last = id;
            list >>= bits;
        }
        return true;
    }

    bool present(u8 id)
    {
        const auto& w = graph_[id];
        if ((w.config >> 30) == 2 || !(w.pin & 4) || (w.config & 256))
        {
            return true;
        }
        u32 value;
        return (!(w.pin & 2) || set(id, 0x70900)) && get(id, 0xf0900, value) && (value >> 31);
    }

    bool choose(bool capture, Route& path, u32 rate = 48000, u8 bits = 16)
    {
        u8 score = 0;
        bool sensed[128]{};
        for (u8 i = first_; i < end_; ++i)
        {
            if (graph_[i].port())
            {
                sensed[i] = present(i);
            }
        }
        for (u8 start = first_; start < end_; ++start)
        {
            const auto& w = graph_[start];
            if (capture ? w.kind() != 1 : !sensed[start] || !(w.pin & 16) || w.role() > 2)
            {
                continue;
            }
            u8 parent[128]{}, queue[128]{start};
            parent[start] = start;
            usize count = 1;
            for (usize i = 0; i < count; ++i)
            {
                const auto n = queue[i];
                const auto& next = graph_[n];
                const auto pin = capture ? n : start;
                const auto converter = capture ? start : n;
                u16 format;
                if ((capture ? sensed[n] && (next.pin & 32) && (next.role() == 10 || next.role() == 8)
                             : next.kind() == 0)
                    && pcm_format(graph_[converter].pcm, rate, bits, format))
                {
                    const auto role = graph_[pin].role();
                    u8 priority = capture ? (role == 10 ? 2 : 1) : role + 1;
                    if (!capture && role == preferred_)
                    {
                        priority = 4;
                    }
                    if (priority <= score)
                    {
                        continue;
                    }
                    score = priority;
                    path = {};
                    path.pin = pin;
                    path.converter = converter;
                    for (auto j = n;; j = parent[j])
                    {
                        path.nodes[path.count++] = j;
                        if (j == start)
                        {
                            break;
                        }
                    }
                    continue;
                }
                for (usize e = 0; e < next.count; ++e)
                {
                    auto id = next.edges[e];
                    if (!parent[id])
                    {
                        parent[id] = n;
                        queue[count++] = id;
                    }
                }
            }
        }
        return score;
    }

    bool program(const Route& path, u8 level, bool mute)
    {
        for (usize i = 0; i < path.count; ++i)
        {
            const auto n = path.nodes[i];
            const auto& w = graph_[n];
            auto amp = [&](u32 caps, u32 select, bool silence)
            {
                const auto steps = (caps >> 8) & 127;
                const auto zero = caps & 127;
                const auto max = zero < steps ? zero : steps;
                const u32 gain = silence ? ((caps >> 31) ? 128 : 0) : level * max / 100;
                return set(n, 0x33000 | select | gain);
            };
            if ((w.caps & 4) && !amp(w.out_amp, 0x8000, mute))
            {
                return false;
            }
            if (!i)
            {
                continue;
            }
            for (u32 j = 0; j < w.count; ++j)
            {
                bool selected = w.edges[j] == path.nodes[i - 1];
                if (selected && w.count > 1 && w.kind() != 2 && !set(n, 0x70100 | j))
                {
                    return false;
                }
                if ((w.caps & 2) && (j >= 16 || !amp(w.in_amp, 0x4000 | (j << 8), mute || !selected)))
                {
                    return false;
                }
            }
        }
        return true;
    }

    Link& link_;
    Widget graph_[128]{};
    Route output_{}, input_{};
    u8 address_{}, group_{}, first_{}, end_{}, volume_{100};
    u8 preferred_{255};
    bool muted_{};
};
} // namespace os::drivers::hda
