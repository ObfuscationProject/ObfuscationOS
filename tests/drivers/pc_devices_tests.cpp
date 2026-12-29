#include "drivers/audio/hda_codec.hpp"
#include "drivers/audio/hda_progress.hpp"
#include "drivers/usb/audio.hpp"
#include "drivers/usb/mass_storage.hpp"

#include <cassert>
#include <cstring>

namespace
{
using namespace os::drivers::usb;
namespace hda = os::drivers::hda;

void descriptors()
{
    u8 raw[]{9, 2,   0, 0, 3,  1,  0,   0x80, 50, 9, 4, 0, 0, 1,   3, 1, 1, 0,   9, 0x21, 17, 1, 0, 1, 0x22, 64, 0,  7,
             5, 129, 3, 8, 0,  10, 9,   4,    1,  0, 2, 8, 6, 80,  0, 7, 5, 130, 2, 64,   0,  0, 7, 5, 2,    2,  64, 0,
             0, 9,   4, 2, 0,  0,  1,   2,    0,  0, 9, 4, 2, 1,   1, 1, 2, 0,   0, 7,    36, 1, 1, 1, 1,    0,  11, 36,
             2, 1,   2, 2, 16, 1,  128, 187,  0,  9, 5, 3, 9, 192, 0, 1, 0, 0,   7, 37,   1,  1, 0, 0, 0};
    raw[2] = sizeof(raw);
    Configuration c;
    assert(c.parse(raw, Speed::full) && c.count == 4 && c.interfaces[0].report == 64);
    Pipes p;
    assert(p.select(c.interfaces[1], Speed::full) && !p.uas && p.input.in() && !p.output.in());
    Stream s;
    DeviceInfo info{.generation = 1, .speed = Speed::full};
    assert(s.parse(2, info, c.interfaces[3]) && s.frames == 48 && s.ep.frequency);
    for (usize n = 0; n < sizeof(raw); ++n)
    {
        assert(!c.parse({raw, n}, Speed::full));
    }
    for (auto& byte : raw)
    {
        auto saved = byte;
        for (unsigned i = 0; i < 256; ++i)
        {
            byte = i;
            if (c.parse(raw, Speed::full))
            {
                for (usize j = 0; j < c.count; ++j)
                {
                    s.parse(0, info, c.interfaces[j]);
                    p.select(c.interfaces[j], Speed::full);
                }
            }
        }
        byte = saved;
    }
    u8 uac2[]{9, 2,  0,  0, 2, 1, 0, 128, 0, 9, 4, 1, 0, 0, 1, 1, 32, 0, 8,  36, 10, 3, 1,  3, 0, 0,   17, 36,  2, 4,
              1, 1,  0,  3, 2, 0, 0, 0,   0, 0, 0, 0, 0, 9, 4, 2, 0,  0, 1,  2,  32, 0, 9,  4, 2, 1,   1,  1,   2, 32,
              0, 16, 36, 1, 4, 0, 1, 1,   0, 0, 0, 2, 0, 0, 0, 0, 0,  6, 36, 2,  1,  2, 16, 7, 5, 129, 5,  196, 0, 4};
    uac2[2] = sizeof(uac2);
    info.speed = Speed::high;
    assert(c.parse(uac2, info.speed) && s.parse(1, info, c.interfaces[2]));
    assert(s.format.clock == 3 && s.format.writable_clock && s.format.control == 1 && s.ep.in());
    uac2[23] = 0;
    assert(c.parse(uac2, info.speed) && !s.parse(1, info, c.interfaces[2]));
    Hub h;
    u8 high[]{9, 41, 4, 96, 0, 10, 0, 0, 255};
    assert(h.decode(high, Speed::high, 2) && h.think == 3);
    Route a, b;
    assert(h.child({.root = 7}, 2, 3, Speed::high, Speed::full, a));
    assert(a.multi && a.tt == 2 && a.tt_port == 3 && a.depth == 1);
    assert(h.child(a, 3, 1, Speed::full, Speed::low, b) && b.tt == 2 && b.path == 0x13);
    b.depth = 5;
    assert(!h.child(b, 4, 1, Speed::full, Speed::low, a));
    high[2] = 255;
    assert(!h.decode(high, Speed::high, 2));
    // Eight ports need two bytes of removable bits. One byte of power mask is enough.
    u8 eight[]{10, 41, 8, 10, 0, 1, 0, 0, 0, 255};
    assert(h.decode(eight, Speed::full, 0) && h.ports == 8 && !h.multi);
    eight[0] = 8;
    assert(!h.decode(eight, Speed::full, 0));
    u8 ss[]{12, 42, 8, 0, 0, 1, 0, 0, 0, 0, 0, 0};
    assert(h.decode(ss, Speed::super, 3) && !h.multi);
    assert(!h.decode({ss, 11}, Speed::super, 3));
}

struct Bus
{
    unsigned calls{}, pull{}, phase{};
    bool online{true}, fault{}, uas{}, streams{}, held{}, ready{};
    u8 opcode{}, tag[4]{};

    bool enter()
    {
        assert(!held);
        return held = true;
    }

    void leave()
    {
        assert(held);
        held = false;
    }

    bool attached(usize index, u64 generation) const
    {
        return index == 1 && generation == 42 && online;
    }

    usize bulk(usize index, Endpoint ep, std::span<u8> bytes, bool stream, u64 patience)
    {
        assert(online && index == 1);
        // Discovery stays short. A ready disk may take its time, above all to flush.
        assert(patience == (ready ? disk_request_ns : disk_probe_ns));
        if (++calls == pull)
        {
            online = false;
            return 0;
        }
        if (!phase)
        {
            assert(!stream && bytes.size() == (uas ? 32 : 31) && !ep.in());
            if (uas)
            {
                assert(bytes[0] == 1 && bytes[3] == 1);
            }
            else
            {
                assert(!std::memcmp(bytes.data(), "USBC", 4));
                std::memcpy(tag, bytes.data() + 4, 4);
            }
            opcode = bytes[uas ? 16 : 15];
            phase = opcode == 0 || opcode == 0x35 ? 3 : uas && !streams ? 1 : 2;
            return bytes.size();
        }
        assert(stream == streams);
        if (phase == 1)
        {
            assert(ep.pipe == 2 && ep.in());
            bytes[0] = opcode == 0x2a ? 7 : 6;
            bytes[3] = 1;
            ++phase;
            return 4;
        }
        if (phase == 2)
        {
            ++phase;
            if (opcode == 0x25)
            {
                assert(bytes.size() == 8 && ep.in());
                bytes[3] = 31;
                bytes[6] = 2;
            }
            else
            {
                assert(bytes.size() == 512);
                if (opcode == 0x28)
                {
                    assert(ep.in());
                    bytes[0] = 55;
                }
                else
                {
                    assert(opcode == 0x2a && !ep.in() && bytes[0] == 55);
                }
            }
            return bytes.size();
        }
        assert(ep.in());
        phase = 0;
        if (uas)
        {
            bytes[0] = 3;
            bytes[3] = fault ? 2 : 1;
            return 16;
        }
        std::memcpy(bytes.data(), "USBS", 4);
        std::memcpy(bytes.data() + 4, tag, 4);
        if (fault)
        {
            bytes[8] = 1;
        }
        return 13;
    }

    unsigned seals{};

    ok::Status disk_sealed()
    {
        ++seals;
        return {};
    }

    IsoRing rings[2]{};

    IsoRing* open_stream(const Stream& s, u8& slot)
    {
        slot = 1;
        return &rings[s.ep.in()];
    }

    bool close_stream(const Stream&)
    {
        return true;
    }

    u64 address(const void* p)
    {
        return reinterpret_cast<ok::uptr>(p);
    }

    void kick(u8 slot, u8)
    {
        assert(slot == 1);
    }

    void poll_sound()
    {
    }
};

void disks()
{
    for (unsigned mode = 0; mode < 3; ++mode)
    {
        Interface f{
            .count = static_cast<u8>(mode ? 4 : 2),
            .kind = 8,
            .subclass = 6,
            .protocol = static_cast<u8>(mode ? 98 : 80)
        };
        f.endpoints[0] = {1, 2, 0, 1};
        f.endpoints[1] = {130, 2, 0, 2, 0, 1};
        f.endpoints[2] = {131, 2, 0, 3, 0, 1};
        f.endpoints[3] = {4, 2, 0, 4, 0, 1};
        Pipes p;
        const auto speed = mode == 2 ? Speed::super : Speed::high;
        assert(p.select(f, speed));
        if (mode)
        {
            f.endpoints[2].pipe = 2;
            Pipes invalid;
            assert(!invalid.select(f, speed));
        }
        unsigned total = 1;
        for (unsigned pull = 0; pull <= total + 1; ++pull)
        {
            Bus b;
            b.pull = pull;
            b.uas = p.uas;
            b.streams = p.streams;
            Disk<Bus> disk;
            std::byte data[512]{};
            bool ok = b.ready = disk.probe(b, 1, 42, p);
            if (ok)
            {
                assert(disk.geometry().block_count == 32 && disk.geometry().block_size == 512);
                assert(!disk.read_blocks(32, data) && !disk.read_blocks(~u64{}, data));
                ok = disk.read_blocks(31, data) && data[0] == std::byte{55} && disk.write_blocks(1, data)
                     && disk.flush() && disk.eject();
            }
            if (!pull)
            {
                total = b.calls;
            }
            assert(ok == (!pull || pull > total));
            auto calls = b.calls;
            assert(!disk.read_blocks(0, data) && !disk.write_blocks(0, data) && !disk.flush() && b.calls == calls);
        }
        Bus root;
        root.uas = p.uas;
        root.streams = p.streams;
        Disk<Bus> system;
        assert(system.probe(root, 1, 42, p));
        root.ready = true;
        assert(!system.sealed() && system.preflight_shutdown() && system.sealed());
        assert(system.stop_shutdown() && root.seals == 1 && !system.flush());
        Bus b;
        b.fault = true;
        b.uas = p.uas;
        b.streams = p.streams;
        Disk<Bus> disk;
        assert(!disk.probe(b, 1, 42, p));
    }
}

void streaming()
{
    Bus b;
    Sound<Bus> sound(b);
    Interface f{
        .alternate = 1,
        .count = 1,
        .kind = 1,
        .subclass = 2,
        .channels = 2,
        .pcm = true,
        .format = true,
        .rate = true
    };
    f.endpoints[0] = {1, 9, 1, 0, 0, 0, 192};
    const DeviceInfo info{.generation = 42, .speed = Speed::full};
    sound.offer(1, info, f);
    assert(sound.bind(nullptr) && sound.configure(audio::playback_format));
    std::byte pcm[audio::period_bytes]{std::byte{33}};
    for (u32 i = 1; i <= 6; ++i)
    {
        assert(sound.submit({1, i}, pcm));
    }
    assert(!sound.submit({1, 7}, pcm) && sound.start());
    assert(b.rings[0].pcm[0] == 33);
    audio::Completion out[6]{};
    const auto trb = b.address(b.rings[0].ring);
    assert(sound.event(1, 2, trb + 19 * 16, 1u << 24));
    assert(sound.reap(out).value() == 1 && out[0].token.serial == 1);
    assert(sound.event(1, 2, trb + 19 * 16, 1u << 24));
    assert(sound.reap(out).value() == 1 && out[0].outcome == audio::Outcome::missed_refill);
    assert(sound.stop(true) && (sound.position().flags & audio::position_uncertain));
    f.endpoints[0].address = 129;
    sound.offer(1, info, f);
    assert(sound.capture(true));
    b.rings[1].pcm[0] = 88;
    assert(sound.event(1, 3, b.address(b.rings[1].ring), 1u << 24));
    assert(sound.read(pcm).value() == 192 && pcm[0] == std::byte{88});
    sound.removed(42);
    assert(!sound.read(pcm));
    sound.released(42);
    assert(!sound.capture(true));
}

struct Link
{
    bool jack{}, cycle{}, invalid{}, long_list{};
    unsigned calls{}, fail{};
    u32 gain{};

    bool verb(u32 cmd, u32& v)
    {
        if (++calls == fail)
        {
            return false;
        }
        const auto id = (cmd >> 20) & 255, op = cmd & 0xfffff;
        v = 0;
        if (op == 0xf0004)
        {
            v = id ? 0x20006 : 0x10001;
        }
        if (op == 0xf0005)
        {
            v = 1;
        }
        if (op == 0xf000a)
        {
            v = (1u << 17) | 64;
        }
        if (op == 0xf000b)
        {
            v = 1;
        }
        if (op == 0xf0012)
        {
            v = 0x80007f7f;
        }
        if (op == 0xf0009)
        {
            constexpr u32 caps[]{0, 0, 5, 0x300100, 0x400100, 0x400100, 0x100101, 0x400000};
            v = caps[id];
        }
        if (op == 0xf000c)
        {
            v = id == 7 ? 32 : id == 5 ? 28 : 16;
        }
        if (op == 0xf1c00)
        {
            v = id == 4 ? 0x80100000 : id == 5 ? 0x200000 : 0x80a00000;
        }
        if (op == 0xf0900)
        {
            v = jack ? 1u << 31 : 0;
        }
        if (op == 0xf000e)
        {
            v = invalid ? 127 : long_list ? 0x81 : 1;
        }
        if (op == 0xf0200)
        {
            v = id == 6 ? 7 : id == 3 ? (cycle ? 3 : 2) : 3;
        }
        if ((op & 0xf0000) == 0x30000)
        {
            gain = op & 255;
        }
        return true;
    }
};

void codec()
{
    u16 f;
    assert(hda::pcm_format(64 | (1 << 17), 48000, 16, f) && f == 17);
    assert(!hda::pcm_format(64 | (1 << 17), 44100, 16, f));
    assert(hda::pcm_format(32 | (1 << 19), 44100, 24, f) && f == 0x4031);
    Link link;
    hda::Codec<Link> c(link);
    assert(c.probe(0) && c.output().pin == 4);
    const auto calls = link.calls;
    assert(c.route(false, 1) && c.volume(50, false) && link.gain == 63);
    assert(c.volume(100, true) && link.gain == 128);
    link.jack = true;
    assert(c.refresh() && c.output().pin == 5);
    assert(c.route(true, 2) && c.input().pin == 7 && c.input().converter == 6);
    link.cycle = true;
    assert(!c.probe(0));
    link.cycle = false;
    link.invalid = true;
    assert(!c.probe(0));
    link.invalid = false;
    link.long_list = true;
    assert(c.probe(0));
    for (unsigned n = 1; n <= calls; ++n)
    {
        Link interrupted;
        interrupted.fail = n;
        hda::Codec<Link> bad(interrupted);
        if (bad.probe(0))
        {
            assert(bad.output().pin == 4);
        }
        assert(interrupted.calls <= calls);
    }
    hda::Progress p{};
    assert(p.advance(hda::cycle_bytes - 64, 1) && p.advance(64, 2) && p.partial == hda::cycle_bytes + 64);
    assert(!p.advance(hda::cycle_bytes, 3) && !p.advance(0, 120000003));
}
} // namespace

int main()
{
    descriptors();
    disks();
    streaming();
    codec();
}
