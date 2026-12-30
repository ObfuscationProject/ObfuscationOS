#include <ok/arch/clock.hpp>
#include "drivers/audio/hda_codec.hpp"
#include "drivers/audio/hda_progress.hpp"
#include "drivers/usb/audio.hpp"
#include "drivers/usb/mass_storage.hpp"

#include <cassert>
#include <cstring>

// Give hardware readiness a clock independent of host gate contention.
static ok::u64 time_ns{1};

ok::Result<ok::u64> ok::arch::monotonic_nanoseconds()
{
    return time_ns;
}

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

// One disk or card reader behind either transport. `card` selects the medium.
struct Bus
{
    unsigned calls{}, pull{}, phase{}, reads{}, writes{}, syncs{}, resets{}, pauses{};
    bool online{true}, fault{}, uas{}, streams{}, held{}, ready{};
    // How the medium and the transport misbehave.
    unsigned card{}, becoming{}, bad_sector{~0U}, stall_data{}, stall_status{}, broken_status{};
    bool absent{}, uncached{}, unsynced{}, protect{}, resized{};
    Sense attention[3]{}, last{};
    unsigned attentions{};
    u8 media[2][32]{};
    std::string_view serial{"UAS-7"};
    u8 opcode{}, tag[4]{}, answer[192]{};
    u8 lba{}, page{};
    usize length{};
    bool refused{}, uncertain{}, defer_second{};
    unsigned gate_busy{};

    bool enter()
    {
        assert(!held);
        if (gate_busy)
        {
            --gate_busy;
            return false;
        }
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

    bool pause()
    {
        return ++pauses < 5;
    }

    void announce(Sense sense)
    {
        attention[attentions++] = sense;
    }

    void begin(const u8* cdb)
    {
        opcode = cdb[0];
        page = cdb[1] ? cdb[2] : 0;
        lba = cdb[5];
        length = 0;
        std::memset(answer, 0, sizeof(answer));
        refused = false;
        const auto refuse = [&](Sense sense)
        {
            last = sense;
            refused = true;
        };
        const bool data = opcode == 0x28 || opcode == 0x2a;
        length = data ? cdb[8] * 512 : 0;
        if (opcode == 3)
        {
            length = 18;
            answer[0] = 0x70;
            answer[2] = last.key;
            answer[12] = last.code;
            answer[13] = last.qualifier;
            last = {};
            return;
        }
        if (opcode == 0x12)
        {
            length = page ? 4 + serial.size() : 36;
            assert(cdb[1] == 0 || (uas && page == 0x80));
            if (page)
            {
                answer[1] = 0x80;
                answer[3] = static_cast<u8>(serial.size());
                std::memcpy(answer + 4, serial.data(), serial.size());
            }
            else
            {
                std::memcpy(answer + 8, "Acme\x01   Stick 7\xff         ", 24);
            }
            return;
        }
        if (attentions)
        {
            refuse(attention[0]);
            attention[0] = attention[1];
            attention[1] = attention[2];
            --attentions;
            return;
        }
        if (absent)
        {
            return refuse({2, 0x3a, 0});
        }
        if (becoming)
        {
            --becoming;
            return refuse({2, 4, 1});
        }
        switch (opcode)
        {
            case 0:
            case 0x1b:
                return;
            case 0x25:
                length = 8;
                answer[3] = resized ? 15 : 31;
                answer[6] = 2;
                return;
            case 0x1a:
                assert(cdb[2] == 0x3f && cdb[4] == 192);
                length = 4;
                answer[2] = protect ? 0x80 : 0;
                return;
            case 0x35:
                ++syncs;
                if (uncached)
                {
                    refuse({5, 0x20, 0});
                }
                else if (unsynced)
                {
                    refuse({5, 0x24, 0});
                }
                return;
            default:
                assert(data && lba < 32);
                if (lba == bad_sector)
                {
                    return refuse({3, 0x11, 0});
                }
                ++(opcode == 0x28 ? reads : writes);
        }
    }

    // Returns what moved. A refused command moves nothing.
    usize move(Endpoint ep, std::span<u8> bytes)
    {
        if (refused)
        {
            return 0;
        }
        const auto n = length < bytes.size() ? length : bytes.size();
        assert(ep.in() == (opcode != 0x2a));
        if (opcode == 0x2a)
        {
            media[card][lba] = bytes[0];
            if (uncertain)
            {
                uncertain = false;
                refused = true;
                last = {6, 0x29, 0};
            }
            if (defer_second)
            {
                defer_second = false;
                becoming = 1;
            }
        }
        else if (opcode == 0x28)
        {
            std::memset(bytes.data(), 0, n);
            bytes[0] = media[card][lba];
        }
        else
        {
            std::memcpy(bytes.data(), answer, n);
        }
        return n;
    }

    // Discovery stays short. A ready disk may take its time, above all to flush.
    bool gone(usize index, u64 patience)
    {
        assert(online && index == 1 && patience == (ready ? disk_request_ns : disk_probe_ns));
        if (++calls == pull)
        {
            online = false;
        }
        return !online;
    }

    usize sense(std::span<u8> bytes)
    {
        bytes[0] = 3;
        bytes[3] = fault ? 2 : 1;
        if (!refused)
        {
            return 16;
        }
        assert(bytes.size() >= 34);
        bytes[6] = 2;
        bytes[15] = 18;
        bytes[16] = 0x70;
        bytes[18] = last.key;
        bytes[28] = last.code;
        bytes[29] = last.qualifier;
        return 34;
    }

    Exchange exchange(
        usize index,
        Endpoint ep,
        std::span<u8> bytes,
        Endpoint status,
        std::span<u8> reply,
        bool stream,
        u64 patience
    )
    {
        assert(uas && stream == streams && phase == 2 && ep.pipe == (opcode == 0x2a ? 4 : 3) && status.pipe == 2);
        if (gone(index, patience))
        {
            return {0, bulk_gone};
        }
        phase = 0;
        const auto moved = move(ep, bytes);
        return {moved, sense(reply)};
    }

    bool reset_storage(usize index, const Pipes& pipes)
    {
        assert(!uas && index == 1 && pipes.output.address == 1);
        ++resets;
        phase = 0;
        return true;
    }

    usize moved{}, wanted{};

    usize bulk(usize index, Endpoint ep, std::span<u8> bytes, bool stream, u64 patience)
    {
        if (gone(index, patience))
        {
            return bulk_gone;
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
                wanted = bytes[8] | bytes[9] << 8;
            }
            moved = 0;
            begin(bytes.data() + (uas ? 16 : 15));
            phase = !length           ? (refused && !uas && wanted          ? 2
                                         : opcode == 0x1a || opcode == 0x25 ? 2
                                                                            : 3)
                    : uas && !streams ? 1
                                      : 2;
            if (uas && phase == 2 && !streams)
            {
                phase = 1;
            }
            return bytes.size();
        }
        assert(stream == streams);
        if (phase == 1)
        {
            assert(ep.pipe == 2 && ep.in());
            if (refused)
            {
                phase = 0;
                return sense(bytes);
            }
            bytes[0] = opcode == 0x2a ? 7 : 6;
            bytes[3] = 1;
            ++phase;
            return 4;
        }
        if (phase == 2)
        {
            assert(!uas && bytes.size() == wanted);
            ++phase;
            moved = move(ep, bytes);
            // A disk that cannot supply the data halts the pipe.
            if (stall_data)
            {
                --stall_data;
                moved = 0;
                refused = true;
                return bulk_stalled;
            }
            return refused && !moved ? bulk_stalled : moved;
        }
        assert(ep.in());
        if (stall_status)
        {
            --stall_status;
            return bulk_stalled;
        }
        phase = 0;
        if (uas)
        {
            return sense(bytes);
        }
        std::memset(bytes.data(), 0, 13);
        std::memcpy(bytes.data(), "USBS", 4);
        std::memcpy(bytes.data() + 4, tag, 4);
        const auto residue = wanted - moved;
        bytes[8] = static_cast<u8>(residue);
        bytes[9] = static_cast<u8>(residue >> 8);
        bytes[12] = refused;
        if (fault)
        {
            bytes[8] = 1;
        }
        if (broken_status)
        {
            --broken_status;
            bytes[0] = 0;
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
            b.media[0][31] = 55;
            Disk<Bus> disk;
            std::byte data[512]{};
            bool ok = b.ready = disk.probe(b, 1, 42, p);
            if (ok)
            {
                assert(disk.geometry().block_count == 32 && disk.geometry().block_size == 512);
                assert(!disk.read_blocks(32, data) && !disk.read_blocks(~u64{}, data));
                ok = disk.read_blocks(31, data) && data[0] == std::byte{55} && disk.write_blocks(1, data)
                     && b.media[0][1] == 55 && disk.flush();
            }
            if (!pull)
            {
                total = b.calls;
            }
            assert(ok == (!pull || pull > total));
            // A disk that is gone by then cannot spoil the shutdown.
            assert(!ok || (disk.eject() && disk.shutdown_capability()));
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

Pipes pipes(unsigned mode)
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
    assert(p.select(f, mode == 2 ? Speed::super : Speed::high));
    return p;
}

struct Reader : Bus
{
    Disk<Bus> disk;
    std::byte data[512]{};

    explicit Reader(unsigned mode)
    {
        uas = mode;
        streams = mode == 2;
    }

    bool start(unsigned mode, std::string_view name = "SER-1")
    {
        return ready = disk.probe(*this, 1, 42, pipes(mode), name);
    }

    bool write(u64 at, u8 value)
    {
        data[0] = std::byte{value};
        return disk.write_blocks(at, data).ok();
    }

    ok::StatusCode flush()
    {
        return disk.flush().code();
    }
};

// What was meant for one card must never reach the next.
void cards(unsigned mode)
{
    using Code = ok::StatusCode;
    // The reader notices the exchange either as a change or as a missing card.
    for (unsigned gap = 0; gap < 3; ++gap)
    {
        Reader b(mode);
        assert(b.start(mode) && b.write(5, 0xa1));
        b.media[1][5] = 0x55;
        b.card = 1;
        if (gap)
        {
            b.absent = true;
            assert(!(gap == 1 ? b.write(5, 0xa2) : b.disk.check().ok()));
            b.absent = false;
        }
        b.announce({6, 0x28, 0});
        for (unsigned n = 0; n < 3; ++n)
        {
            const auto status = b.disk.write_blocks(5, b.data);
            assert(status.code() == Code::no_device);
        }
        assert(b.flush() == Code::no_device && b.disk.check().code() == Code::no_device);
        assert(!b.disk.read_blocks(5, b.data) && b.writes == 1 && b.media[1][5] == 0x55);
        // Only the caller that let go of the old card opens the new one.
        b.resized = true;
        assert(b.disk.reopen() && b.disk.check() && b.disk.geometry().block_count == 16);
        assert(b.disk.read_blocks(5, b.data) && b.data[0] == std::byte{0x55} && b.write(5, 0xa3));
        assert(b.media[0][5] == 0xa1 && b.media[1][5] == 0xa3);
    }
    // A reset alone keeps the medium, also in the middle of a write.
    for (const Sense reset : {Sense{6, 0x29, 0}, Sense{6, 0x29, 1}, Sense{6, 0x2a, 1}})
    {
        Reader b(mode);
        assert(b.start(mode));
        b.announce(reset);
        b.announce(reset);
        assert(b.write(5, 0x11) && b.media[0][5] == 0x11 && b.disk.flush() && b.disk.check());
        // Power left the slot while the card was exchanged: both are reported.
        b.announce(reset);
        b.announce({6, 0x28, 0});
        assert(!b.write(5, 0x12) && !b.write(5, 0x12) && b.media[0][5] == 0x11);
        Reader other(mode);
        assert(other.start(mode));
        other.announce(reset);
        other.resized = true;
        assert(!other.write(5, 0x12) && !other.write(5, 0x12) && !other.writes);
        Reader endless(mode);
        assert(endless.start(mode));
        endless.announce(reset);
        endless.announce(reset);
        endless.announce(reset);
        assert(endless.write(5, 0x13) && endless.writes == 1);
    }
    // Not ready for a while is no loss, and the gate stays free meanwhile.
    {
        Reader b(mode);
        assert(b.start(mode));
        b.becoming = 3;
        for (unsigned n = 0; n < 3; ++n)
        {
            assert(b.disk.write_blocks(5, b.data).code() == Code::busy && !b.held);
        }
        assert(b.write(5, 0x21) && b.writes == 1);
        b.becoming = 1;
        assert(b.disk.write_blocks(5, b.data).code() == Code::busy);
        b.announce({6, 0x28, 0});
        assert(!b.write(5, 0x22) && !b.write(5, 0x22) && b.media[0][5] == 0x21);
    }
    // An empty reader is there from the start, and its first card opens.
    {
        Reader b(mode);
        b.absent = true;
        assert(b.start(mode) && !b.disk.geometry().block_count && b.disk.geometry().block_size == 512);
        assert(b.disk.check().code() == Code::no_device && b.disk.reopen().code() == Code::no_device);
        assert(!b.disk.read_blocks(0, b.data) && !b.write(0, 1));
        b.absent = false;
        b.announce({6, 0x28, 0});
        b.becoming = 1;
        assert(b.disk.reopen().code() == Code::no_device);
        assert(b.disk.reopen() && b.disk.geometry().block_count == 32 && b.write(0, 1));
        // Some readers announce a new card as the end of the empty slot.
        b.absent = true;
        assert(!b.write(0, 2) && b.disk.reopen().code() == Code::no_device);
        b.absent = false;
        b.announce({6, 0x3a, 0});
        assert(b.disk.reopen() && b.write(0, 1));
        // The slot is empty again when the machine goes down.
        b.absent = true;
        assert(b.disk.eject() && b.disk.shutdown_capability() && b.writes == 2);
    }
    // The boot waits for a disk that spins up.
    {
        Reader b(mode);
        b.becoming = 3;
        assert(b.start(mode) && b.pauses == 3 && b.disk.geometry().block_count == 32);
        Reader slow(mode);
        slow.becoming = ~0U;
        assert(slow.start(mode) && slow.pauses == 5 && !slow.disk.geometry().block_count);
        slow.becoming = 0;
        assert(slow.disk.reopen() && slow.write(1, 1));
    }
}

void refusals(unsigned mode)
{
    using Code = ok::StatusCode;
    Reader gate(mode);
    assert(gate.start(mode));
    gate.gate_busy = 23;
    assert(gate.disk.eject() && !gate.gate_busy && !gate.held && gate.syncs == 1);

    Reader stuck(mode);
    assert(stuck.start(mode));
    stuck.becoming = 10;
    assert(stuck.flush() == Code::busy && !stuck.held);
    time_ns += disk_request_ns;
    assert(stuck.flush() == Code::io_error && !stuck.held);

    Reader fault(mode);
    assert(fault.start(mode));
    fault.becoming = 1;
    assert(fault.disk.write_blocks(1, fault.data).code() == Code::busy);
    fault.announce({3, 0x11, 0});
    assert(fault.disk.write_blocks(1, fault.data).code() == Code::io_error && !fault.writes);
    fault.announce({6, 0x3a, 0});
    assert(fault.disk.write_blocks(1, fault.data).code() == Code::no_device && !fault.writes);

    Reader uncertain(mode);
    assert(uncertain.start(mode));
    uncertain.uncertain = true;
    assert(!uncertain.write(2, 0x12) && uncertain.writes == 1 && uncertain.media[0][2] == 0x12);

    Reader split(mode);
    assert(split.start(mode));
    std::byte data[4608]{};
    split.defer_second = true;
    assert(split.disk.write_blocks(0, data) && split.writes == 2 && !split.held);
}

void caches(unsigned mode)
{
    Reader b(mode);
    b.uncached = true;
    assert(b.start(mode) && b.write(1, 1) && b.disk.flush() && b.disk.flush() && b.syncs == 1);
    assert(b.disk.eject() && b.disk.shutdown_capability());
    // Any other refusal can hide data that never reached the medium.
    Reader bad(mode);
    bad.unsynced = true;
    assert(bad.start(mode) && bad.write(1, 1));
    assert(bad.flush() == ok::StatusCode::io_error && bad.flush() == ok::StatusCode::io_error && bad.syncs == 2);
    // The verdict of the shutdown still learns of it.
    assert(!bad.disk.eject() && !bad.disk.shutdown_capability());
}

void sectors(unsigned mode)
{
    Reader b(mode);
    assert(b.start(mode));
    b.bad_sector = 7;
    assert(b.disk.read_blocks(7, b.data).code() == ok::StatusCode::io_error);
    assert(b.disk.write_blocks(7, b.data).code() == ok::StatusCode::io_error);
    assert(b.write(8, 3) && b.disk.read_blocks(8, b.data) && b.data[0] == std::byte{3} && b.disk.flush());
    assert(!b.resets);
    if (mode)
    {
        return;
    }
    b.stall_status = 1;
    assert(b.write(9, 4) && !b.resets && b.media[0][9] == 4);
    b.stall_data = 1;
    assert(!b.disk.read_blocks(9, b.data) && !b.resets && b.disk.read_blocks(9, b.data));
    b.stall_status = 2;
    assert(!b.write(9, 5) && b.resets == 1 && b.write(9, 5));
    b.broken_status = 1;
    assert(!b.write(9, 6) && b.resets == 2 && b.write(9, 6) && b.disk.flush());
}

void names(unsigned mode)
{
    Reader a(mode), c(mode);
    c.serial = "UAS-8";
    assert(a.start(mode, "SER-1") && c.start(mode, "SER-2"));
    assert(a.disk.model() == (mode ? "Acme? Stick 7? UAS-7" : "Acme? Stick 7? SER-1"));
    assert(a.disk.model() != c.disk.model());
    // Zeros or blanks are no serial number, so the USB descriptor names the disk.
    Reader blank(mode);
    blank.serial = "    ";
    assert(blank.start(mode) && blank.disk.model() == "Acme? Stick 7? SER-1");
    Reader wide(mode);
    wide.serial = {};
    assert(wide.start(mode, "0123456789012345678901234567890123456789XYZ"));
    assert(wide.disk.model().size() == 40 && wide.disk.model().ends_with("789XYZ"));
    Reader locked(mode);
    locked.protect = true;
    assert(locked.start(mode) && !locked.disk.geometry().writable);
    assert(locked.disk.write_blocks(1, locked.data).code() == ok::StatusCode::denied && !locked.writes);
    assert(locked.disk.read_blocks(1, locked.data) && locked.disk.flush() && !locked.syncs);
    locked.absent = true;
    assert(locked.flush() == ok::StatusCode::no_device);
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
    for (unsigned mode = 0; mode < 3; ++mode)
    {
        cards(mode);
        refusals(mode);
        caches(mode);
        sectors(mode);
        names(mode);
    }
    streaming();
    codec();
}
