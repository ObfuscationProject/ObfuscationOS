#pragma once

#include "usb.hpp"

namespace os::drivers::usb
{
using ok::u16;
using ok::u32;
using ok::u8;
using ok::usize;

constexpr u16 le16(const u8* p)
{
    return static_cast<u16>(p[0] | p[1] << 8);
}

struct Endpoint
{
    u8 address{}, attributes{}, interval{}, pipe{}, burst{}, streams{};
    u16 packet{};
    bool frequency{};

    u8 dci() const
    {
        return (address & 15) * 2 + (address >> 7);
    }

    bool in() const
    {
        return address & 128;
    }
};

struct Interface
{
    u8 number{}, alternate{}, count{}, kind{}, subclass{}, protocol{};
    u16 report{};
    Endpoint endpoints[6]{};
    u8 channels{}, terminal{}, control{}, clock{};
    bool pcm{}, format{}, rate{}, writable_clock{};
};

struct Configuration
{
    static constexpr usize limit = 2048;
    Interface interfaces[24]{};
    u8 count{}, value{};

    bool parse(std::span<const u8> bytes, Speed speed)
    {
        if (bytes.size() < 9 || bytes.size() > limit || bytes[0] != 9 || bytes[1] != 2
            || le16(bytes.data() + 2) != bytes.size() || !bytes[5] || !bytes[4])
        {
            return false;
        }
        value = bytes[5];
        count = 0;
        Interface* current = nullptr;
        Endpoint* ep = nullptr;
        u8 expected = 0, bases = 0, ac = 0;

        struct Terminal
        {
            u8 id, clock, control;
        };

        Terminal terminals[24]{};
        usize terminal_count = 0;
        u8 clocks[256]{};
        for (usize at = 9; at < bytes.size();)
        {
            const auto* d = bytes.data() + at;
            const auto n = d[0];
            if (n < 2 || n > bytes.size() - at)
            {
                return false;
            }
            at += n;
            if (d[1] == 4)
            {
                if (n < 9 || count == std::size(interfaces) || (current && current->count != expected))
                {
                    return false;
                }
                for (usize i = 0; i < count; ++i)
                {
                    if (interfaces[i].number == d[2] && interfaces[i].alternate == d[3])
                    {
                        return false;
                    }
                }
                current = &interfaces[count++];
                *current = {d[2], d[3], 0, d[5], d[6], d[7]};
                bases += !d[3];
                expected = d[4];
                ep = nullptr;
                if (current->kind == 1 && current->subclass == 1)
                {
                    ac = d[2];
                }
                continue;
            }
            if (d[1] == 5)
            {
                if (!current || n < 7 || current->count >= expected || current->count >= std::size(current->endpoints)
                    || !(d[2] & 15) || (d[2] & 0x70) || !(d[3] & 3))
                {
                    return false;
                }
                for (usize i = 0; i < current->count; ++i)
                {
                    if (current->endpoints[i].address == d[2])
                    {
                        return false;
                    }
                }
                ep = &current->endpoints[current->count++];
                *ep = {d[2], d[3], d[6]};
                ep->packet = le16(d + 4);
                const auto type = d[3] & 3;
                if (!ep->packet || ep->packet > 1024 || (type != 2 && !ep->interval)
                    || (type != 2 && speed >= Speed::high && ep->interval > 16)
                    || (speed == Speed::low && (type != 3 || ep->packet > 8))
                    || (speed == Speed::full && (type == 1 ? ep->packet > 1023 : ep->packet > 64)))
                {
                    return false;
                }
            }
            else if (d[1] == 0x30)
            {
                if (!ep || n < 6 || d[2] > 15)
                {
                    return false;
                }
                ep->burst = d[2];
                ep->streams = d[3] & 31;
            }
            else if (current && current->kind == 3 && d[1] == 0x21)
            {
                if (n < 6 || !d[5] || 6 + 3 * d[5] > n)
                {
                    return false;
                }
                for (usize i = 6; i + 3 <= n; i += 3)
                {
                    if (d[i] == 0x22)
                    {
                        current->report = le16(d + i + 1);
                    }
                }
            }
            else if (current && current->kind == 8 && d[1] == 0x24)
            {
                if (!ep || n < 4 || ep->pipe || !d[2] || d[2] > 4)
                {
                    return false;
                }
                ep->pipe = d[2];
            }
            else if (current && current->kind == 1 && d[1] == 0x25)
            {
                if (n < 4 || !ep)
                {
                    return false;
                }
                ep->frequency = d[3] & 1;
            }
            else if (current && current->kind == 1 && d[1] == 0x24)
            {
                if (n < 3)
                {
                    return false;
                }
                const bool v2 = current->protocol == 0x20;
                if (current->subclass == 1 && v2)
                {
                    if (d[2] == 10)
                    {
                        if (n < 8 || !d[3] || clocks[d[3]])
                        {
                            return false;
                        }
                        clocks[d[3]] = d[5] & 3;
                    }
                    if (d[2] == 2 || d[2] == 3)
                    {
                        if (n < (d[2] == 2 ? 17 : 12) || terminal_count == std::size(terminals))
                        {
                            return false;
                        }
                        terminals[terminal_count++] = {d[3], d[d[2] == 2 ? 7 : 8], ac};
                    }
                }
                else if (current->subclass == 2 && d[2] == 1)
                {
                    if (n < (v2 ? 16 : 7))
                    {
                        return false;
                    }
                    current->terminal = d[3];
                    current->pcm = v2 ? (d[5] == 1 && (d[6] & 1)) : le16(d + 5) == 1;
                    if (v2)
                    {
                        current->channels = d[10];
                    }
                }
                else if (current->subclass == 2 && d[2] == 2)
                {
                    if (n < (v2 ? 6 : 8))
                    {
                        return false;
                    }
                    current->format = d[3] == 1 && d[v2 ? 4 : 5] == 2 && d[v2 ? 5 : 6] == 16;
                    if (!v2)
                    {
                        current->channels = d[4];
                        const auto rate = [](const u8* p) { return le16(p) + (u32{p[2]} << 16); };
                        if (!d[7])
                        {
                            if (n < 14)
                            {
                                return false;
                            }
                            current->rate = rate(d + 8) <= 48000 && rate(d + 11) >= 48000;
                        }
                        else
                        {
                            if (8 + 3 * d[7] > n)
                            {
                                return false;
                            }
                            for (usize i = 0; i < d[7]; ++i)
                            {
                                current->rate |= rate(d + 8 + i * 3) == 48000;
                            }
                        }
                    }
                }
            }
        }
        for (usize i = 0; i < count; ++i)
        {
            auto& a = interfaces[i];
            if (a.kind == 1 && a.subclass == 2 && a.protocol == 0x20)
            {
                for (usize j = 0; j < terminal_count; ++j)
                {
                    auto t = terminals[j];
                    if (t.id && a.terminal == t.id && (clocks[t.clock] & 1))
                    {
                        a.clock = t.clock;
                        a.control = t.control;
                        a.writable_clock = clocks[t.clock] == 3;
                    }
                }
            }
        }
        return current && current->count == expected && bases == bytes[4];
    }
};

struct Route
{
    u32 path{};
    u8 depth{}, root{}, tt{}, tt_port{};
    bool multi{};
};

struct Hub
{
    u8 ports{}, delay{}, think{};
    bool multi{}, super{};

    bool decode(std::span<const u8> bytes, Speed speed, u8 protocol)
    {
        super = speed == Speed::super;
        if (bytes.size() < 7 || bytes[1] != (super ? 0x2a : 0x29) || !bytes[2] || bytes[2] > 15)
        {
            return false;
        }
        ports = bytes[2];
        // One removable bit for each port and the hub. The power mask after it is
        // obsolete and all ones, and some hubs give it fewer bytes than the bits need.
        const u8 removable = (ports + 8) / 8;
        const bool sized = super ? bytes[0] == 12 : bytes[0] >= 7 + removable && bytes[0] <= 7 + 2 * removable;
        if (!sized || bytes.size() < bytes[0])
        {
            return false;
        }
        delay = bytes[5];
        think = speed == Speed::high ? (bytes[3] >> 5) & 3 : 0;
        multi = speed == Speed::high && protocol == 2;
        return true;
    }

    bool child(Route parent, u8 slot, u8 port, Speed parent_speed, Speed speed, Route& route) const
    {
        if (!port || port > ports || parent.depth >= 5 || !slot || speed == Speed::unknown)
        {
            return false;
        }
        route = parent;
        route.path |= u32{port} << (4 * parent.depth);
        ++route.depth;
        if (parent_speed == Speed::high && speed < Speed::high)
        {
            route.tt = slot;
            route.tt_port = port;
            route.multi = multi;
        }
        return true;
    }
};
} // namespace os::drivers::usb
