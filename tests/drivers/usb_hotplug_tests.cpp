// Exercise the driver's real rings through a hosted MMIO model.
#include <ok/display/seat.hpp>
#include "apps/compositor/pointer_frame.h"
#include "drivers/input/loss.h"
#include "inactive_pci.hpp"
#include "module_shutdown_model.hpp"
#include "xhci_pin.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#define ok_native_module_descriptor xhci_descriptor
#include "drivers/usb/xhci.cpp"
#undef ok_native_module_descriptor

#define shutdown hid_shutdown
#define init hid_init
#include "drivers/usb/usb_hid.cpp"
#undef init
#undef shutdown

// The compositor's dispatch on the seat of this test, and what a client makes
// of the buttons.
struct comp_server
{
    comp_pressed pressed;
    comp_pointer_frame frame;
    unsigned presses, clicks, cancels, last_input_ms;
};

static u32 comp_now_ms()
{
    return 1;
}

static int node_info(int node, unsigned long request, ok_input_device_info* info);
static ssize_t node_read(int node, ok_input_event* events, size_t bytes);
static void comp_seat_input_lost(comp_server* server, unsigned device, u32, u32);
static void comp_seat_input(comp_server* server, unsigned device, u32 type, u32 code, i32 value, u64 time);

#include <sys/ioctl.h>
#include <unistd.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define ioctl node_info
#define read node_read
#include "apps/compositor/input_dispatch.h"
#undef read
#undef ioctl
#pragma GCC diagnostic pop

extern "C" int run_seatprobe(const ok_input_device_info*, const ok_input_event*, int);

namespace
{
Memory memory_{};

u64 dma(const void* pointer)
{
    return reinterpret_cast<uptr>(pointer);
}

usize checks{};

void check(bool passed, int line)
{
    ++checks;
    if (!passed)
    {
        std::fprintf(stderr, "USB_HOTPLUG_FAIL line=%d check=%lu\n", line, static_cast<unsigned long>(checks));
        std::abort();
    }
}

#define CHECK(condition) check(bool(condition), __LINE__)

u64 ticks = 1;
usb::ClassDriver* class_driver{};
display::InputDevice* inputs[3]{};
display::Seat seat;
int housekeeping{}; // Seat service passes between the reader's GET_INFO and read.

enum Peripheral : u8
{
    empty,
    keyboard,
    mouse,
    tablet,
    other,
    storage,
    attached_scsi,
    hub
};

constexpr u8 pointer_descriptor[]{5, 1,    9, 0x30, 9, 0x31, 0x15, 0,    0x25, 100,  0x75, 8,    0x95,
                                  2, 0x81, 2, 5,    9, 9,    1,    0x25, 1,    0x95, 1,    0x81, 2};

struct Consumer
{
    Trb* next{};
    u32 cycle{1};

    bool available() const
    {
        if (!next || (little(next->control) & 1) != cycle)
        {
            return false;
        }
        return ((little(next->control) >> 10) & 63) != trb_link
               || (little(reinterpret_cast<Trb*>(little(next->parameter))->control) & 1) != cycle;
    }

    Trb* take(u32 type = 0)
    {
        CHECK((little(next->control) & 1) == cycle);
        if (((little(next->control) >> 10) & 63) == trb_link)
        {
            CHECK(little(next->control) & 2);
            next = reinterpret_cast<Trb*>(little(next->parameter));
            cycle ^= 1;
        }
        CHECK((little(next->control) & 1) == cycle);
        CHECK(!type || ((little(next->control) >> 10) & 63) == type);
        return next++;
    }
};

struct Slot
{
    bool active{};
    u8 port{};
    Consumer control{}, interrupt{}, bulk[9]{};
    u8 tag[4]{}, opcode{}, lun{};
    u16 wanted{}, moved{};
    // By endpoint: halted in the controller, halted in the device, stopped.
    u32 halted{}, stalled{}, stopped{};
    bool streams{}, commanded{}, refused{}, readied{};
};

// How the next command of a disk goes wrong.
enum class Trouble : u8
{
    none,
    command,
    data,
    status,
    status_twice,
    garbled,
    refused,
    midway,
    silent
};

struct Controller
{
    static constexpr uptr base = 0x1000, op = base + 0x40, first_port = op + 0x400, bells = 0x3000;
    static constexpr u32 power = 1u << 9;
    static inline bool ignore_halt{}, pull_read{}, fail_sync{}, refuse_serial{};
    static inline Trouble trouble{};
    static inline bool multiple{}, empty_card{}, refuse_max{};
    static inline unsigned recoveries{}, cleared{}, rebuilt{};
    static inline u16 child[3]{0, 257, 257}, changed[3]{0, 1, 1};
    static inline unsigned powered{}, resets{};
    static inline u32 state[256]{}, ports{5}, running{}, event_index{}, cycle{1};
    static inline Peripheral kind[256]{};
    // As QEMU's, a keyboard or tablet keeps reports that found no transfer, or
    // all of them while its interval has not come (slow). A tablet's position
    // lasts until a reset.
    static inline u8 keys[256][16][8]{}, queued[256]{}, place[256][2]{};
    static inline bool slow{};
    static inline Consumer commands{memory_.command.trbs};
    static inline Slot slots[5]{};
    static inline u32 allocated{}, disabled{}, cancelled{}, posted{}, fail{}, delay{};
    static inline Trb deferred{};
    static inline u8 delay_address{}, unplug_on_protocol{};
    static inline u32 accesses{}, submissions{}, descriptors{}, dequeue{};
    static inline bool dead{}, hold_reset{}, hold_control{}, hold_descriptor{}, unsupported{}, refuse_descriptor{};
    static inline bool unplug_control{}, change_during_reset{}, bad_length{}, bad_packet{};

    // QEMU's xhci_event: the last free entry but one says that the ring is
    // full, and further events are lost.
    static void event(u64 parameter, u32 status, u32 control)
    {
        const u32 used = (event_index + event_ring_size - dequeue) % event_ring_size;
        if (!running || used == event_ring_size - 1)
        {
            return;
        }
        if (used == event_ring_size - 2)
        {
            parameter = 0;
            status = 21u << 24;
            control = 37u << 10;
        }
        memory_.events[event_index++] = {little(parameter), little(status), little(control | cycle)};
        if (event_index == event_ring_size)
        {
            event_index = 0;
            cycle ^= 1;
        }
    }

    static void change(u8 port, Peripheral device, bool notify = true, usb::Speed speed = usb::Speed::full)
    {
        kind[port] = device;
        queued[port] = place[port][0] = place[port][1] = 0;
        state[port] = power | connection_change | (device ? connected | (static_cast<u32>(speed) << 10) : 0);
        if (notify)
        {
            event(u64{port} << 24, 1u << 24, trb_port_change << 10);
        }
    }

    static u8 read8(uptr address)
    {
        CHECK(address == base);
        return op - base;
    }

    static u32 read32(uptr address)
    {
        ++accesses;
        switch (address)
        {
            case base + 4:
                return (ports << 24) | 4;
            case base + 0x14:
                return bells - base;
            case base + 0x18:
                return 0x3000;
            case op:
                return running;
            case op + 4:
                return dead ? 1 : running ^ 1;
            default:
                return address >= first_port ? state[1 + (address - first_port) / 16] : 0;
        }
    }

    static void write32(uptr address, u32 value)
    {
        ++accesses;
        if (address == 0x4038)
        {
            dequeue = (value - static_cast<u32>(dma(memory_.events))) / sizeof(Trb);
        }
        else if (address == op)
        {
            if (!ignore_halt)
            {
                running = value & 1;
            }
            if (value & 2)
            {
                event_index = dequeue = 0;
                cycle = 1;
                commands = {memory_.command.trbs};
            }
        }
        else if (address >= first_port && address < first_port + 16 * ports)
        {
            const auto port = static_cast<u8>(1 + (address - first_port) / 16);
            CHECK((value & (power | enabled)) == power);
            state[port] &= ~(value & changes);
            if (value & reset)
            {
                ++submissions;
                if (hold_reset)
                {
                    return;
                }
                CHECK(!(state[port] & (reset_change | connection_change)));
                if (change_during_reset)
                {
                    change_during_reset = false;
                    change(port, mouse);
                    return;
                }
                queued[port] = place[port][0] = place[port][1] = 0;
                state[port] |= enabled | reset_change;
                event(u64{port} << 24, 1u << 24, trb_port_change << 10);
            }
        }
        else if (address == bells)
        {
            ++submissions;
            command();
        }
        else if (address > bells && address <= bells + 16)
        {
            const auto slot = static_cast<u8>((address - bells) / 4);
            CHECK(slot && slot <= 4 && slots[slot].active);
            if (value == 1)
            {
                ++submissions;
                CHECK(!(slots[slot].halted & 2));
                slots[slot].stopped &= ~2u;
                transfer(slot);
            }
            else if (kind[slots[slot].port] == storage)
            {
                auto& s = slots[slot];
                CHECK((value == 2 || value == 3) && !((s.halted | s.stalled) & (1u << value)));
                s.stopped &= ~(1u << value);
                bulk_only(slot, s, value);
            }
            else if (kind[slots[slot].port] == attached_scsi)
            {
                auto& s = slots[slot];
                const auto dci = value & 0xffff;
                CHECK(value >> 16 == (s.streams && dci != 2) && dci < 9 && !((s.halted | s.stalled) & (1u << dci)));
                s.stopped &= ~(1u << dci);
                attached(slot, s, dci);
            }
            else
            {
                CHECK(value == 3 && slots[slot].interrupt.next);
                ++posted;
                flush_keys(slots[slot].port);
            }
        }
    }

    static void moved(u8 slot, u32 dci, const Trb* trb, u32 code, u32 left)
    {
        event(dma(trb), (code << 24) | left, (u32{slot} << 24) | (dci << 16) | (trb_transfer_event << 10));
    }

    // What a command returns, always as much as fits.
    static u32 answer(const Slot& s, u8* bytes, u32 n)
    {
        std::memset(bytes, 0, n);
        switch (s.opcode)
        {
            case 0xa0:
                CHECK(!s.lun && n == 136);
                bytes[3] = multiple ? 24 : 8;
                if (multiple)
                {
                    // Unsorted and sparse, with a duplicate flat address.
                    bytes[8] = bytes[24] = 0x40;
                    bytes[9] = bytes[25] = 9;
                }
                return 8 + bytes[3];
            case 0x12:
                std::memcpy(bytes + 8, "Acme    Stick           ", 24);
                return 36;
            case 0x25:
                bytes[3] = 63 + s.lun;
                bytes[6] = 2;
                return 8;
            case 0x1a:
                return 4;
            case 3:
                bytes[0] = 0x70;
                bytes[2] = 3;
                bytes[12] = 0x11;
                if (empty_card)
                {
                    CHECK(s.lun == 1);
                    bytes[2] = 2;
                    bytes[12] = 0x3a;
                }
                return 18;
            default:
                CHECK(n == 512 && s.opcode == 0x28);
                std::memset(bytes, 42, n);
                return 512;
        }
    }

    static void bulk_only(u8 slot, Slot& s, u32 dci)
    {
        auto* trb = s.bulk[dci].take(trb_normal);
        auto* bytes = reinterpret_cast<u8*>(little(trb->parameter));
        const auto n = little(trb->status);
        const auto stall = [&]
        {
            s.halted |= 1u << dci;
            s.stalled |= 1u << dci;
            moved(slot, dci, trb, code_stall, n);
        };
        if (trouble == Trouble::silent)
        {
            return;
        }
        if (dci == 2)
        {
            CHECK(n == 31 && !std::memcmp(bytes, "USBC", 4));
            std::memcpy(s.tag, bytes + 4, 4);
            s.lun = bytes[13];
            s.opcode = bytes[15];
            s.wanted = usb::le16(bytes + 8);
            s.moved = 0;
            s.refused = (s.opcode == 0x35 && fail_sync) || (empty_card && s.lun == 1 && !s.opcode);
            if (trouble == Trouble::command)
            {
                trouble = Trouble::none;
                return stall();
            }
            return moved(slot, dci, trb, code_success, 0);
        }
        if (n != 13)
        {
            CHECK(n == s.wanted);
            if (s.opcode == 0x28 && pull_read)
            {
                return change(s.port, empty);
            }
            if (trouble == Trouble::data && s.opcode == 0x28)
            {
                trouble = Trouble::none;
                s.refused = true;
                return stall();
            }
            s.moved = answer(s, bytes, n);
            return moved(slot, dci, trb, s.moved < n ? code_short_packet : code_success, n - s.moved);
        }
        if (trouble == Trouble::status || trouble == Trouble::status_twice)
        {
            trouble = trouble == Trouble::status ? Trouble::none : Trouble::status;
            return stall();
        }
        std::memset(bytes, 0, n);
        std::memcpy(bytes, trouble == Trouble::garbled ? "?SBS" : "USBS", 4);
        std::memcpy(bytes + 4, s.tag, 4);
        bytes[8] = static_cast<u8>(s.wanted - s.moved);
        bytes[9] = static_cast<u8>((s.wanted - s.moved) >> 8);
        bytes[12] = s.refused;
        trouble = trouble == Trouble::garbled ? Trouble::none : trouble;
        moved(slot, dci, trb, code_success, 0);
    }

    // Command 2, status 5, data in 7 and data out 8.
    static void attached(u8 slot, Slot& s, u32 dci)
    {
        if (trouble == Trouble::silent)
        {
            return;
        }
        if (dci == 2)
        {
            CHECK(!s.commanded);
            auto* trb = s.bulk[2].take(trb_normal);
            const auto* bytes = reinterpret_cast<const u8*>(little(trb->parameter));
            CHECK(little(trb->status) == 32 && bytes[0] == 1 && bytes[3] == 1);
            s.lun = bytes[9];
            CHECK(bytes[8] == (s.lun ? 0x40 : 0));
            s.opcode = bytes[16];
            s.wanted = s.opcode == 0xa0   ? bytes[25]
                       : s.opcode == 0x12 ? 36
                       : s.opcode == 0x25 ? 8
                       : s.opcode == 0x1a ? 192
                       : s.opcode == 0x28 ? 512
                                          : 0;
            s.refused = bytes[17] || (s.opcode == 0x28 && trouble == Trouble::refused);
            s.commanded = true;
            s.readied = false;
            return moved(slot, dci, trb, code_success, 0);
        }
        CHECK(s.commanded);
        const auto reply = [&](std::initializer_list<u8> head, u32 length)
        {
            auto* trb = s.bulk[5].take(trb_normal);
            auto* bytes = reinterpret_cast<u8*>(little(trb->parameter));
            const auto n = little(trb->status);
            CHECK(n >= length);
            std::memset(bytes, 0, n);
            std::memcpy(bytes, head.begin(), head.size());
            moved(slot, 5, trb, code_short_packet, n - length);
        };
        const bool midway = s.opcode == 0x28 && trouble == Trouble::midway;
        const bool early = s.refused && !s.streams;
        if (!s.bulk[5].available() || (s.streams && s.wanted && !s.bulk[7].available()))
        {
            return;
        }
        if (s.wanted && !s.streams && !s.readied && !early)
        {
            s.readied = true;
            return reply({6, 0, 0, 1}, 4);
        }
        if (s.wanted && !early && !s.bulk[7].available())
        {
            return;
        }
        s.commanded = false;
        if (s.refused || midway)
        {
            trouble = Trouble::none;
            return reply(
                {3, 0, 0, 1, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 18, 0x70, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x11},
                34
            );
        }
        if (s.wanted)
        {
            auto* trb = s.bulk[7].take(trb_normal);
            const auto n = little(trb->status);
            CHECK(n == s.wanted);
            const auto got = answer(s, reinterpret_cast<u8*>(little(trb->parameter)), n);
            moved(slot, 7, trb, got < n ? code_short_packet : code_success, n - got);
        }
        reply({3, 0, 0, 1}, 16);
    }

    static Consumer endpoint(const u32* words)
    {
        return {reinterpret_cast<Trb*>((u64{little(words[3])} << 32) | (little(words[2]) & ~1u))};
    }

    static void command()
    {
        auto* trb = commands.take();
        const auto type = (little(trb->control) >> 10) & 63;
        u32 id = little(trb->control) >> 24;
        auto* words = reinterpret_cast<u32*>(little(trb->parameter));
        u32 result = code_success;
        if (type == fail)
        {
            result = 5;
            fail = 0;
        }
        else if (type == trb_enable_slot)
        {
            for (id = 1; id <= 4 && slots[id].active; ++id)
            {
            }
            CHECK(id <= 4 && !memory_.dcbaa[id]);
            slots[id] = {};
            slots[id].active = true;
            ++allocated;
        }
        else
        {
            CHECK(id && id <= 4 && slots[id].active);
            CHECK(memory_.dcbaa[id] || (type == trb_disable_slot && !slots[id].port));
            auto& slot = slots[id];
            if (type == trb_address_device)
            {
                slot.port = little(words[9]) >> 16;
                const auto route = little(words[8]) & 0xfffff;
                if (route)
                {
                    CHECK(route <= 2 && slot.port == 1);
                    CHECK((little(words[10]) & 0xffff) == (1 | (route << 8)));
                    slot.port = route + 1;
                }
                CHECK(slot.port && slot.port <= 5 && kind[slot.port]);
                slot.streams = ((little(words[8]) >> 20) & 15) == 4;
                slot.control = endpoint(words + 16);
                if (slot.port == delay_address)
                {
                    delay = type;
                    delay_address = 0;
                }
            }
            else if (type == trb_configure_endpoint)
            {
                if (kind[slot.port] == storage)
                {
                    const auto dropped = little(words[0]);
                    CHECK(little(words[1]) == 13 && (!dropped || (dropped == 12 && slot.stopped == 12)));
                    rebuilt += dropped != 0;
                    slot.bulk[2] = endpoint(words + 24);
                    slot.bulk[3] = endpoint(words + 32);
                }
                else if (kind[slot.port] == attached_scsi)
                {
                    CHECK(little(words[1]) == (1 | 4 | 32 | 128 | 256));
                    for (u32 dci : {2, 5, 7, 8})
                    {
                        const auto* context = words + 8 * (dci + 1);
                        slot.bulk[dci] = endpoint(context);
                        if (slot.streams && dci != 2)
                        {
                            CHECK(little(context[0]) == ((1u << 15) | (1u << 10)));
                            const auto* streams = reinterpret_cast<const u64*>(slot.bulk[dci].next);
                            CHECK((little(streams[2]) & 15) == 3);
                            slot.bulk[dci] = {reinterpret_cast<Trb*>(little(streams[2]) & ~u64{15})};
                        }
                    }
                }
                else if (kind[slot.port] == hub)
                {
                    CHECK(little(words[8]) & (1u << 26));
                    CHECK(little(words[9]) >> 24 == 2);
                }
                else
                {
                    slot.interrupt = endpoint(words + 32);
                }
            }
            else if (type == trb_reset_endpoint || type == trb_stop_endpoint || type == trb_set_dequeue)
            {
                const auto dci = (little(trb->control) >> 16) & 31;
                const auto bit = 1u << dci;
                auto& ring = dci == 1 ? slot.control : slot.bulk[dci];
                CHECK(dci && dci < 9 && ring.next);
                if (type == trb_reset_endpoint)
                {
                    CHECK(slot.halted & bit);
                    slot.halted &= ~bit;
                    slot.stopped |= bit;
                    ++recoveries;
                }
                else if (type == trb_stop_endpoint)
                {
                    CHECK(!(slot.halted & bit));
                    result = slot.stopped & bit ? u32{code_context_state} : code_success;
                    slot.stopped |= bit;
                    if (ring.available())
                    {
                        const auto* left = ring.take(trb_normal);
                        moved(id, dci, left, 26, little(left->status));
                        ++recoveries;
                    }
                }
                else
                {
                    const auto address = little(trb->parameter);
                    const bool stream = slot.streams && dci != 2 && dci != 1;
                    CHECK((slot.stopped & bit) && (address & 15) == (stream ? 3 : 1));
                    CHECK(little(trb->status) == (stream ? 65536u : 0));
                    ring = {reinterpret_cast<Trb*>(address & ~u64{15})};
                }
            }
            else
            {
                CHECK(type == trb_disable_slot);
                if (slot.interrupt.available())
                {
                    // One outstanding TD completes while Disable Slot is in flight.
                    auto* entry = slot.interrupt.take(trb_normal);
                    event(dma(entry), 1u << 24, (id << 24) | (3u << 16) | (trb_transfer_event << 10));
                    ++cancelled;
                }
                slot.active = false;
                ++disabled;
            }
        }
        const u32 control = (id << 24) | (trb_command_completion << 10);
        if (type == delay)
        {
            deferred = {dma(trb), result << 24, control};
            delay = 0;
        }
        else
        {
            event(dma(trb), result << 24, control);
        }
    }

    static void resume()
    {
        CHECK(deferred.parameter);
        event(deferred.parameter, deferred.status, deferred.control);
        deferred = {};
    }

    static void transfer(u32 id)
    {
        auto& slot = slots[id];
        const auto device = kind[slot.port];
        const auto* request = slot.control.take(trb_setup);
        const auto setup = little(request->parameter);
        const auto length = setup >> 48;
        if (device == storage && (setup & 65535) == 0xfea1)
        {
            CHECK(length == 1 && !(setup >> 16 & 0xffffffff));
            auto* bytes = reinterpret_cast<u8*>(little(slot.control.take(trb_data)->parameter));
            *bytes = multiple ? 15 : 0;
        }
        else if (device == hub && (setup & 32))
        {
            const auto p = (setup >> 32) & 65535;
            CHECK(p <= 2);
            if (length)
            {
                auto* bytes = reinterpret_cast<u8*>(little(slot.control.take(trb_data)->parameter));
                if (!p)
                {
                    u8 desc[]{9, 41, 2, 1, 0, 1, 0, 0, 255};
                    CHECK(length == 7 || length == 9);
                    std::memcpy(bytes, desc, length);
                }
                else
                {
                    CHECK(length == 4);
                    bytes[0] = child[p];
                    bytes[1] = child[p] >> 8;
                    bytes[2] = changed[p];
                    bytes[3] = 0;
                }
            }
            else
            {
                const auto feature = (setup >> 16) & 65535;
                if ((setup & 65535) == 0x323)
                {
                    if (feature == 8)
                    {
                        ++powered;
                        child[p] |= 256;
                    }
                    else
                    {
                        CHECK(feature == 4);
                        ++resets;
                        child[p] |= 2;
                        changed[p] |= 16;
                    }
                }
                else if (feature >= 16)
                {
                    changed[p] &= ~(1u << (feature - 16));
                }
                else
                {
                    CHECK(feature == 8);
                    child[p] &= ~256;
                }
            }
        }
        else if (length)
        {
            auto* bytes = reinterpret_cast<u8*>(little(slot.control.take(trb_data)->parameter));
            u8 config[]{9, 2, 34, 0,    1, 1, 0,    128, 50, 9, 4, 0,    0,
                        1, 3, 1,  1,    0, 9, 0x21, 0,   1,  0, 1, 0x22, sizeof(pointer_descriptor),
                        0, 7, 5,  0x81, 3, 8, 0,    1};
            config[14] = device == hub ? 9 : device == other ? 8 : 3;
            config[15] = device != tablet;
            config[16] = device;
            if (device != tablet)
            {
                config[25] = 0; // Exercise the boot fallback.
            }
            if (bad_length)
            {
                config[27] = 8;
            }
            if (bad_packet)
            {
                config[31] = 0;
            }
            switch ((setup >> 24) & 255)
            {
                case 1:
                    CHECK(length == 8 || length == 18);
                    std::memset(bytes, 0, length);
                    bytes[0] = 18;
                    bytes[1] = 1;
                    bytes[7] = 8;
                    if (length == 8)
                    {
                        break;
                    }
                    bytes[17] = 1;
                    bytes[10] = device;
                    bytes[16] = device == storage || device == attached_scsi ? 3 : 0;
                    break;
                case 2:
                    if (device == storage)
                    {
                        const u8 disk[]{9,  2, 32, 0, 1, 1, 0,  128, 50, 9, 4, 0,   0, 2,  8, 6,
                                        80, 0, 7,  5, 1, 2, 64, 0,   0,  7, 5, 129, 2, 64, 0, 0};
                        CHECK(length == 9 || length == sizeof(disk));
                        std::memcpy(bytes, disk, length);
                        break;
                    }
                    if (device == attached_scsi)
                    {
                        u8 disk[86]{9, 2, 0, 0, 1, 1, 0, 128, 50, 9, 4, 0, 0, 4, 8, 6, 98, 0};
                        usize used = 18;
                        for (u8 pipe = 1; const u8 address : {0x01, 0x82, 0x83, 0x04})
                        {
                            const u8 packet = slot.streams ? 4 : 2;
                            const u8 parts[]{7, 5, address, 2, 0, packet, 0, 6, 0x30, 0, 4, 0, 0, 4, 0x24, pipe, 0};
                            std::memcpy(disk + used, parts, 7);
                            used += 7;
                            if (slot.streams)
                            {
                                std::memcpy(disk + used, parts + 7, 6);
                                disk[used + 3] = pipe == 1 ? 0 : 4;
                                used += 6;
                            }
                            std::memcpy(disk + used, parts + 13, 4);
                            used += 4;
                            ++pipe;
                        }
                        disk[2] = static_cast<u8>(used);
                        CHECK(length == 9 || length == used);
                        std::memcpy(bytes, disk, length);
                        break;
                    }
                    CHECK(length == 9 || length == sizeof(config));
                    std::memcpy(bytes, config, length);
                    break;
                case 3:
                {
                    CHECK(length == 255 && setup >> 32 == (0x409 | (255ull << 16)));
                    if (refuse_serial)
                    {
                        break;
                    }
                    const u8 text[]{10, 3, 'S', 0, 'N', 0, '4', 0, slot.port, 0};
                    std::memcpy(bytes, text, sizeof(text));
                    bytes[8] += '0';
                    break;
                }
                default:
                    CHECK(device == tablet && length == sizeof(pointer_descriptor));
                    ++descriptors;
                    std::memcpy(bytes, pointer_descriptor, length);
                    if (unsupported)
                    {
                        bytes[3] = 0;
                    }
            }
        }
        auto* status = slot.control.take(trb_status);
        const bool serial = (setup & 0xff00ffff) == 0x03000680;
        if ((serial && refuse_serial) || ((setup & 65535) == 0xfea1 && refuse_max))
        {
            slot.halted |= 2;
            event(
                dma(status) - sizeof(Trb),
                (code_stall << 24) | 255,
                (id << 24) | (1u << 16) | (trb_transfer_event << 10)
            );
            return;
        }
        if (serial)
        {
            const u32 left = 245;
            event(
                dma(status) - sizeof(Trb),
                (code_short_packet << 24) | left,
                (id << 24) | (1u << 16) | (trb_transfer_event << 10)
            );
        }
        if ((setup & 0xffffffff) == 0x0102) // CLEAR_FEATURE(ENDPOINT_HALT).
        {
            const auto address = (setup >> 32) & 255;
            slot.stalled &= ~(1u << ((address & 15) * 2 + (address >> 7)));
            ++cleared;
        }
        if (unplug_on_protocol && device == mouse && (setup & 0xffff) == 0x0b21)
        {
            change(unplug_on_protocol, empty);
            unplug_on_protocol = 0;
        }
        if (unplug_control)
        {
            unplug_control = false;
            change(slot.port, empty);
            return;
        }
        const bool descriptor = (setup & 0xffffffff) == 0x22000681;
        const u32 control = (id << 24) | (1u << 16) | (trb_transfer_event << 10);
        if (hold_control || (descriptor && hold_descriptor))
        {
            CHECK(!deferred.parameter);
            deferred = {dma(status), 1u << 24, control};
            hold_control = hold_descriptor = false;
            return;
        }
        if (descriptor && refuse_descriptor)
        {
            event(dma(request), 6u << 24, control);
            return;
        }
        event(dma(status), 1u << 24, control);
    }

    static void flush_keys(u8 port)
    {
        for (auto& slot : slots)
        {
            while (!slow && slot.active && slot.port == port && queued[port] && slot.interrupt.available())
            {
                const auto& next = keys[port][0];
                if (kind[port] == tablet)
                {
                    report(port, {next[0], next[1], next[2]});
                }
                else
                {
                    report(port, {next[0], next[1], next[2], 0, 0, 0, 0, 0});
                }
                std::memmove(keys[port], keys[port] + 1, --queued[port] * sizeof(keys[port][0]));
            }
        }
    }

    static void enqueue(u8 port, u8 first, u8 second, u8 third)
    {
        CHECK(queued[port] < 16);
        auto& entry = keys[port][queued[port]++];
        entry[0] = first;
        entry[1] = second;
        entry[2] = third;
        flush_keys(port);
    }

    static void tap(u8 port, u8 usage)
    {
        CHECK(kind[port] == keyboard);
        enqueue(port, 0, 0, usage);
        enqueue(port, 0, 0, 0);
    }

    static void move(u8 port, u8 x, u8 y)
    {
        CHECK(kind[port] == tablet);
        place[port][0] = x;
        place[port][1] = y;
        enqueue(port, x, y, 0);
    }

    // A button of a tablet that lies still.
    static void press(u8 port, bool down)
    {
        enqueue(port, place[port][0], place[port][1], down);
    }

    static void report(u8 port, std::initializer_list<u8> bytes)
    {
        for (u32 id = 1; id <= 4; ++id)
        {
            auto& slot = slots[id];
            if (!slot.active || slot.port != port)
            {
                continue;
            }
            CHECK(slot.interrupt.next && bytes.size() <= 8);
            auto* entry = slot.interrupt.take(trb_normal);
            if (bytes.size())
            {
                std::memcpy(reinterpret_cast<void*>(little(entry->parameter)), bytes.begin(), bytes.size());
            }
            event(
                dma(entry),
                ((bytes.size() == 8 ? code_success : code_short_packet) << 24) | (8 - bytes.size()),
                (id << 24) | (3u << 16) | (trb_transfer_event << 10)
            );
            return;
        }
        CHECK(false);
    }
};

using Model = Controller;

struct ModelPci
{
    bool master{};

    Status find_class(u8, u8, u8, usize)
    {
        return {};
    }

    template <class Probe>
    Status configure_bars(Probe probe)
    {
        return probe();
    }

    uptr bar(u8) const
    {
        return Model::base;
    }

    u32 config32(u16 offset) const
    {
        return offset == 4 && master ? 0x406 : offset == 8 ? 0x0c033000 : 0;
    }

    bool pending_window() const
    {
        return false;
    }

    Status restore_window()
    {
        return {};
    }

    Status command(u16 set)
    {
        master = set & 4;
        return {};
    }

    Status disable_bus_master()
    {
        master = false;
        return {};
    }

    Status disable()
    {
        master = false;
        return {};
    }
};

Xhci<Model, ModelPci> controller;
display::InputRecord records[32]{};

// Loss markers are counted, not returned.
u32 losses{};
constexpr usize stale_limit = 33; // The driver drops 32 reports at most.

usize once(usize index = 0, usize limit = 32)
{
    const auto start = ticks;
    Model::accesses = Model::submissions = 0;
    display::InputSample samples[32]{};
    auto count = inputs[index]->poll({samples, limit});
    for (usize i = 0; i < count; ++i)
    {
        CHECK(samples[i].origin == display::InputOrigin::poll);
        records[i] = samples[i].record;
    }
    if (count && records[0].type == OK_INPUT_TYPE_SYN && records[0].code == OS_INPUT_SYN_DROPPED)
    {
        ++losses;
        std::memmove(records, records + 1, --count * sizeof(records[0]));
    }
    for (usize i = 0; i < count; ++i)
    {
        CHECK(records[i].type != OK_INPUT_TYPE_SYN || records[i].code == OK_INPUT_SYN_REPORT);
    }
    CHECK(Model::submissions <= 1);
    CHECK(ticks - start <= 2'000'000);
    CHECK(Model::accesses <= 56 + 13 + 4); // Service, report reads and resumed transfers.
    return count;
}

void settle(usize index = 0)
{
    // Four devices can each need reset, six host requests and three HID requests.
    for (usize pass = 0; pass < 64; ++pass)
    {
        CHECK(!once(index, 0));
    }
}

usize poll(usize index = 0, usize limit = 32)
{
    settle(index);
    return once(index, limit);
}

void expect(usize index, u16 type, u16 code, i32 value)
{
    const auto& record = records[index];
    CHECK(record.type == type && record.code == code && record.value == value);
}

// A lost device without held keys: the marker and its SYN.
void lose(usize index)
{
    const auto before = losses;
    CHECK(poll(index) == 1 && losses == before + 1);
    expect(0, OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0);
}

void check_empty()
{
    CHECK(controller.device_count() == 0);
    CHECK(Model::allocated == Model::disabled);
    for (const auto address : memory_.dcbaa)
    {
        CHECK(!address);
    }
    for (usize index = 0; index < 3; ++index)
    {
        if (inputs[index])
        {
            once(index, 0); // The first poll after a loss returns nothing.
            const auto before = losses;
            const auto count = once(index);
            CHECK(count == losses - before);
        }
    }
}

void reconnect()
{
    CHECK(!poll());
    Model::change(1, keyboard);
    CHECK(poll() == 0);
    CHECK(controller.device_count() == 1 && controller.device(0)->product == keyboard);
    const auto generation = controller.device(0)->generation;
    // A zero-byte short packet cannot hide the next completed report.
    Model::report(1, {});
    Model::report(1, {0, 0, 42, 0, 0, 0, 0, 0});
    controller.service();
    u8 report[8]{};
    CHECK(controller.interrupt(0, report).value() == 8 && report[2] == 42);
    CHECK(controller.interrupt(0, report).value() == 0);
    Model::report(1, {1, 0, 4, 5, 0, 0, 0, 0});
    CHECK(poll(0, 2) == 2);
    expect(0, 1, 29, 1);
    expect(1, 1, 30, 1);
    // Old HID queue, completed report and controller-owned transfers coexist.
    Model::report(1, {0, 0, 6, 0, 0, 0, 0, 0});
    CHECK(poll(1) == 0);
    Model::report(1, {0, 0, 7, 0, 0, 0, 0, 0});
    const auto before = Model::posted;
    Model::change(1, empty);
    Model::change(1, keyboard);
    Model::state[1] |= enabled;
    auto& device = memory_.devices[0];
    CHECK(device.ready_count == 1);
    CHECK(controller.interrupt(0, report).status().code() == StatusCode::no_device);
    controller.service();
    CHECK(!controller.device(0) && !device.ready_count && !device.interrupt_running);
    const auto posted = device.interrupt.index;
    controller.service(); // Late completion while Disable Slot was in flight.
    CHECK(!device.ready_count && device.interrupt.index == posted);
    CHECK(poll() == 3);
    expect(0, 1, 29, 0);
    expect(1, 1, 30, 0);
    expect(2, 0, 0, 0);
    CHECK(Model::cancelled == 1 && Model::posted == before + 1);
    CHECK(controller.device(0)->generation != generation);
    CHECK(!poll());
    Model::report(1, {1, 0, 4, 0, 0, 0, 0, 0});
    CHECK(poll() == 3);
    expect(1, 1, 30, 1);
    Model::change(1, mouse);
    CHECK(poll(0, 2) == 1);
    expect(0, 1, 29, 0);
    CHECK(poll() == 2);
    expect(0, 1, 30, 0);
    Model::report(1, {1, 7, 0});
    CHECK(poll() == 0 && poll(1) == 3);
    expect(0, 1, OK_INPUT_BTN_LEFT, 1);
    expect(1, 2, 0, 7);
    Model::change(1, empty);
    Model::change(4, mouse);
    CHECK(poll(1) == 2);
    expect(0, 1, OK_INPUT_BTN_LEFT, 0);
    Model::report(4, {1, 0, 0});
    CHECK(poll(1) == 2);
    expect(0, 1, OK_INPUT_BTN_LEFT, 1);
    Model::change(4, mouse);
    CHECK(poll(1, 2) == 1);
    expect(0, 1, OK_INPUT_BTN_LEFT, 0);
    // The release has reached the seat but its SYN is still pending.
    Model::change(4, other);
    CHECK(poll(1) == 1 && controller.device_count() == 1);
    expect(0, 0, 0, 0);
    CHECK(controller.device(0)->interface_class == 8);
    Model::change(4, tablet);
    CHECK(!poll(2));
    for (int pass = 0; pass < 2; ++pass)
    {
        Model::report(4, {100, 0});
        CHECK(poll(2) == 3);
        expect(0, 3, 0, 32767);
        expect(1, 3, 1, 0);
        CHECK(inputs[2]->axis(0).value().maximum == 32767);
        Model::change(4, pass ? empty : tablet);
        lose(2);
    }
    check_empty();
}

// A module whose init fails is unloaded: the controller keeps no access to its
// memory, whether it never came up or could not be published.
void failed_start()
{
    static Xhci<Model, ModelPci> hosts[2];
    const NativeModuleContext context{};
    Model::dead = true;
    CHECK(!hosts[0].initialize(context) && !hosts[0].pci_.master && !Model::running);
    Model::dead = false;
    CHECK(hosts[1].initialize(context));
    CHECK(hosts[1].unwind(Status::busy()).code() == StatusCode::busy && !hosts[1].pci_.master && !Model::running);
}

void open_reader()
{
    for (usize i = 0; i < 3; ++i)
    {
        CHECK(seat.add_input(*inputs[i], usb::input_devices[i]).value() == i);
    }
    CHECK(seat.acquire(1, [](auto) { return false; }));
    Model::change(3, keyboard);
    settle();
    CHECK(!seat.service(ticks));
    ok_input_event batch[8]{};
    Model::report(3, {5, 0, 4, 0, 0, 0, 0, 0});
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 4);
    Model::change(3, empty);
    CHECK(!seat.service(ticks));
    CHECK(!seat.input_readable(1, 0));
    CHECK(!seat.service(ticks));
    CHECK(seat.input_readable(1, 0));
    // The marker first, then the releases and their SYN.
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 5);
    CHECK(batch[0].type == OK_INPUT_TYPE_SYN && batch[0].code == OS_INPUT_SYN_DROPPED);
    CHECK(batch[1].code == 29 && !batch[1].value && batch[3].code == 56 && !batch[3].value);
    CHECK(batch[4].type == OK_INPUT_TYPE_SYN && batch[4].code == OK_INPUT_SYN_REPORT);
    CHECK(seat.read_input(1, 0, ticks, batch).status().code() == StatusCode::would_block);
    Model::change(5, keyboard, false);
    ticks += 20'000'000;
    settle();
    CHECK(!seat.service(ticks));
    Model::report(5, {0, 0, 42, 0, 0, 0, 0, 0});
    CHECK(!seat.service(ticks));
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 2);
    CHECK(batch[0].code == 14 && batch[0].value == 1);
    Model::change(5, empty);
    CHECK(!seat.service(ticks));
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 3);
    CHECK(seat.input_count() == 3 && seat.release(1));
    settle();
    check_empty();
}

void failures()
{
    Model::unplug_control = true;
    Model::change(1, keyboard);
    const auto start = ticks;
    CHECK(!poll() && ticks - start < timeout_ns);
    check_empty();
    Model::change_during_reset = true;
    Model::change(1, keyboard);
    CHECK(!once());
    CHECK(!once());
    check_empty();
    CHECK(!poll(1) && controller.device(0)->product == mouse);
    Model::change(1, empty);
    CHECK(!poll());
    for (auto type : {trb_address_device, trb_configure_endpoint})
    {
        Model::fail = type;
        Model::change(1, keyboard);
        CHECK(!poll());
        check_empty();
        ticks += timeout_ns;
        CHECK(!poll() && controller.device_count() == 1);
        Model::change(1, empty);
        lose(0);
        check_empty();
    }
    Model::bad_length = true;
    Model::change(1, keyboard);
    CHECK(!poll() && !controller.device(0));
    Model::bad_length = false;
    Model::bad_packet = true;
    Model::change(1, keyboard);
    CHECK(!poll());
    check_empty();
    Model::bad_packet = false;
    Model::delay = trb_enable_slot;
    Model::change(1, keyboard);
    CHECK(!poll() && !controller.device_count());
    ticks += timeout_ns;
    CHECK(!once() && !controller.device_count());
    Model::resume();
    ticks += timeout_ns;
    CHECK(!poll() && controller.device_count() == 1);
    Model::delay = trb_disable_slot;
    Model::change(1, mouse);
    lose(0);
    CHECK(!controller.device_count() && memory_.dcbaa[1]);
    ticks += timeout_ns;
    CHECK(!poll() && memory_.dcbaa[1]);
    Model::resume();
    CHECK(!poll() && controller.device(0)->product == mouse);
    Model::fail = trb_disable_slot;
    Model::change(1, empty);
    CHECK(!poll() && memory_.dcbaa[1]);
    ticks += timeout_ns;
    CHECK(!poll());
    check_empty();
}

void takeover()
{
    Model::change(1, keyboard);
    settle();
    Model::change(2, keyboard, true, usb::Speed::super);
    settle();
    CHECK(controller.device_count() == 2);
    Model::tap(2, 6);
    CHECK(Model::queued[2] == 2);
    const auto posted = Model::posted;
    Model::fail = trb_disable_slot;
    Model::change(1, empty);
    settle();
    lose(0);
    CHECK(!Model::fail && memory_.dcbaa[1] && Model::posted == posted + 1);
    Model::report(2, {0, 0, 4, 0, 0, 0, 0, 0});
    CHECK(once() == 2);
    expect(0, OK_INPUT_TYPE_KEY, OK_INPUT_KEY_A, 1);
    Model::change(2, empty);
    ticks += timeout_ns;
    CHECK(poll() == 2);
    check_empty();
}

void tablet_retry()
{
    for (bool timeout : {true, false})
    {
        const auto reads = Model::descriptors;
        Model::hold_descriptor = timeout;
        Model::refuse_descriptor = !timeout;
        Model::change(1, tablet);
        settle(2);
        CHECK(Model::descriptors == reads + 1);
        if (timeout)
        {
            CHECK(Model::deferred.parameter && controller.device_count() == 1);
            ticks += timeout_ns;
            CHECK(!once() && !controller.device_count() && memory_.dcbaa[1]);
            Model::resume(); // A late status cannot make the failed device live again.
            settle();
        }
        check_empty();
        Model::refuse_descriptor = false;
        ticks += timeout_ns;
        settle(2);
        CHECK(Model::descriptors == reads + 2);
        Model::report(1, {100, 0});
        CHECK(once(2) == 3);
        expect(0, OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, 32767);
        Model::change(1, empty);
        settle(2);
        check_empty();
    }

    Model::unsupported = true;
    const auto reads = Model::descriptors;
    Model::change(1, tablet);
    settle();
    ticks += 2 * timeout_ns;
    settle();
    CHECK(controller.device_count() == 1 && Model::descriptors == reads + 1);
    Model::unsupported = false;
    Model::change(1, empty);
    settle();
    check_empty();
}

void tablet_replacement()
{
    Model::change(1, tablet);
    settle(2);
    Model::report(1, {80, 70, 0});
    CHECK(once(2) == 3);
    const auto& input = devices[static_cast<usize>(Kind::tablet)];
    CHECK(input.positioned_ && input.x_ == 80 && input.y_ == 70);
    Model::change(1, empty);
    lose(2);
    CHECK(!input.positioned_ && !input.x_ && !input.y_);

    Model::change(1, tablet);
    settle(2);
    // Neither null axis can borrow a position from the old tablet.
    Model::report(1, {255, 20, 1});
    CHECK(!once(2));
    Model::report(1, {40, 255, 1});
    CHECK(!once(2));
    Model::report(1, {40, 20, 1});
    CHECK(once(2) == 4);
    expect(0, OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, 13107);
    expect(1, OK_INPUT_TYPE_ABS, OK_INPUT_ABS_Y, 6553);
    expect(2, OK_INPUT_TYPE_KEY, OK_INPUT_BTN_LEFT, 1);
    expect(3, OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0);

    // Once positioned, a null axis must not swallow a release.
    Model::report(1, {255, 50, 0});
    CHECK(once(2) == 4);
    expect(0, OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, 13107);
    expect(1, OK_INPUT_TYPE_ABS, OK_INPUT_ABS_Y, 16384);
    expect(2, OK_INPUT_TYPE_KEY, OK_INPUT_BTN_LEFT, 0);
    expect(3, OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0);
    Model::change(1, empty);
    lose(2);
    check_empty();
}

void nonblocking()
{
    const auto start = Model::dequeue;
    for (usize i = 0; i < 40; ++i)
    {
        Model::event(0, 1u << 24, trb_port_change << 10);
    }
    CHECK(!once() && Model::dequeue == (start + 16) % event_ring_size);
    settle();
    CHECK(Model::dequeue == Model::event_index);

    Model::change(2, mouse);
    settle(1);
    Model::hold_reset = true;
    Model::change(1, keyboard);
    CHECK(!once() && Model::submissions == 1);
    CHECK(!once() && !Model::submissions);
    Model::report(2, {0, 3, 0});
    CHECK(once(1) == 2 && !Model::submissions);
    ticks += timeout_ns;
    CHECK(!once() && controller.device_count() == 1);
    Model::hold_reset = false;
    Model::hold_control = true;
    ticks += timeout_ns;
    settle();
    CHECK(Model::deferred.parameter && controller.device_count() == 1);
    Model::report(2, {0, 4, 0});
    CHECK(once(1) == 2 && !Model::submissions);
    Model::resume();
    settle();
    CHECK(controller.device_count() == 2);

    Model::delay = trb_disable_slot;
    Model::change(1, empty);
    CHECK(once() <= 1 && Model::deferred.parameter);
    for (int pass = 0; pass < 2; ++pass)
    {
        Model::report(2, {0, 5, 0});
        CHECK(once(1) == 2 && !Model::submissions);
        ticks += timeout_ns;
    }
    Model::resume();
    Model::change(2, empty);
    settle(1);
    check_empty();
}

void full_queues()
{
    Model::change(1, mouse);
    Model::change(2, keyboard);
    settle(2);
    Model::report(1, {1, 0, 0});
    Model::report(2, {2, 0, 4, 0, 0, 0, 0, 0});
    CHECK(once(1) == 2 && once() == 3);
    // Only the tablet polls. Neither source sends anything after release.
    const auto posted = Model::posted;
    for (int i = 0; i < 11; ++i)
    {
        Model::report(1, {1, static_cast<u8>(i + 1), 0});
        Model::report(2, {2, 0, 4, 0, 0, 0, 0, 0});
        CHECK(!once(2));
    }
    Model::report(1, {0, 0, 0});
    Model::report(2, {0, 0, 5, 0, 0, 0, 0, 0});
    CHECK(!once(2));
    CHECK(Model::posted == posted + 16);
    const auto count = once(1);
    CHECK(count == 24);
    for (usize i = 0; i < 11; ++i)
    {
        expect(2 * i, OK_INPUT_TYPE_REL, OK_INPUT_REL_X, static_cast<i32>(i + 1));
    }
    expect(count - 2, OK_INPUT_TYPE_KEY, OK_INPUT_BTN_LEFT, 0);
    CHECK(once() == 4);
    expect(0, OK_INPUT_TYPE_KEY, 42, 0);
    expect(1, OK_INPUT_TYPE_KEY, 30, 0);
    expect(2, OK_INPUT_TYPE_KEY, 48, 1);
    CHECK(Model::posted == posted + 24);
    Model::report(1, {0, 7, 0});
    CHECK(once(1) == 2);
    expect(0, OK_INPUT_TYPE_REL, OK_INPUT_REL_X, 7);
    Model::change(1, empty);
    Model::change(2, empty);
    CHECK(poll() == 2);
    check_empty();
}

// Polls for the lease holder until every device is set up again and a tablet's
// queue is read out. Nothing may reach the holder.
void quiet(u32 index = 0)
{
    for (int pass = 0; pass < 96; ++pass)
    {
        CHECK(!seat.service(ticks) && !seat.input_readable(2, index));
    }
}

void acquire()
{
    CHECK(seat.acquire(2, [](auto) { return false; }));
}

// Nothing from before the lease arrives, wherever it waits.
void lease_backlog()
{
    Model::change(1, keyboard);
    settle();
    // In the event ring, beyond one poll's budget.
    for (usize i = 0; i < event_ring_size - 4; ++i)
    {
        Model::event(0, 1u << 24, trb_port_change << 10);
    }
    Model::report(1, {0, 0, 4, 0, 0, 0, 0, 0});
    acquire();
    quiet();
    CHECK(seat.release(2));
    // As decoded records, ready reports and in the keyboard.
    for (u8 i = 0; i < buffers; ++i)
    {
        const u8 first = i % 2 ? 4 : 10;
        Model::report(1, {0, 0, first, u8(first + 1), u8(first + 2), u8(first + 3), u8(first + 4), u8(first + 5)});
        CHECK(!once(i ? 1 : 0, 0));
    }
    for (u8 usage : {6, 7, 8})
    {
        Model::tap(1, usage);
    }
    CHECK(Model::queued[1]);
    acquire();
    quiet();
    CHECK(!Model::queued[1] && seat.release(2));
    // In a keyboard that has transfers left: its next interval sends it.
    Model::slow = true;
    Model::tap(1, 6);
    acquire();
    Model::slow = false;
    Model::flush_keys(1);
    quiet();
    Model::tap(1, 7);
    ok_input_event batch[8]{};
    CHECK(seat.read_input(2, 0, ticks, batch).value() == 4);
    CHECK(batch[0].code == 32 && batch[0].value && batch[2].code == 32 && !batch[2].value);
    CHECK(seat.release(2));
    Model::change(1, empty);
    settle();
    check_empty();
}

// Events that found the ring full are gone. The transfers they completed are
// not outstanding any more, and nothing else would tell.
void ring_overflow()
{
    Model::change(1, keyboard);
    settle();
    acquire();
    quiet();
    CHECK(seat.release(2));
    for (int i = 0; i < 31; ++i)
    {
        Model::change(5, mouse);
        Model::change(5, empty);
    }
    Model::tap(1, 4);
    Model::tap(1, 5);
    // The same with a holder that did not read for long.
    for (bool held : {false, true})
    {
        if (!held)
        {
            acquire();
        }
        else
        {
            for (usize i = 0; i < event_ring_size; ++i)
            {
                Model::event(0, 1u << 24, trb_port_change << 10);
            }
            Model::tap(1, 4);
            Model::tap(1, 5);
        }
        settle();
        ok_input_event batch[8]{};
        static_cast<void>(seat.read_input(2, 0, ticks, batch)); // The loss.
        static_cast<void>(seat.read_input(2, 0, ticks, batch));
        Model::tap(1, 7);
        CHECK(seat.read_input(2, 0, ticks, batch).value() == 4);
        CHECK(batch[0].code == 32 && batch[0].value && batch[2].code == 32 && !batch[2].value);
    }
    CHECK(seat.release(2));
    Model::change(1, empty);
    settle();
    check_empty();
}

// An error halts the endpoint and takes the release with it.
void halted_endpoint()
{
    Model::change(1, keyboard);
    settle();
    Model::report(1, {0, 0, 4, 0, 0, 0, 0, 0});
    CHECK(once() == 2);
    for (auto& slot : Model::slots)
    {
        if (slot.active && slot.port == 1)
        {
            const auto id = static_cast<u32>(&slot - Model::slots);
            Model::event(
                dma(slot.interrupt.take(trb_normal)),
                6u << 24,
                (id << 24) | (3u << 16) | (trb_transfer_event << 10)
            );
        }
    }
    CHECK(poll() == 2);
    expect(0, OK_INPUT_TYPE_KEY, 30, 0);
    CHECK(!controller.device_count());
    ticks += timeout_ns;
    settle();
    Model::tap(1, 5);
    CHECK(once() == 4);
    Model::change(1, empty);
    settle();
    check_empty();
}

// A mouse on the port that the keyboard had when it was reset gets no priority
// over the mouse that has the node.
void returning_kind()
{
    for (u8 pair = 0; pair < 25; ++pair)
    {
        // Every pair, as the next scan can begin at any port.
        const u8 first = 1 + pair / 5, second = 1 + pair % 5;
        if (first == second)
        {
            continue;
        }
        Model::change(first, keyboard);
        Model::change(second, mouse);
        settle();
        acquire(); // Resets both.
        Model::change(first, mouse);
        settle();
        CHECK(controller.device_count() == 2);
        Model::report(second, {0, 7, 0});
        ok_input_event batch[8]{};
        CHECK(seat.read_input(2, 1, ticks, batch).value() == 2);
        CHECK(batch[0].type == OK_INPUT_TYPE_REL && batch[0].value == 7);
        CHECK(seat.release(2));
        Model::change(first, empty);
        Model::change(second, empty);
        settle();
        check_empty();
    }
}

// Leaves the keyboard on `port` without an outstanding transfer.
void exhaust(u8 port)
{
    CHECK(seat.acquire(1, [](auto) { return false; }));
    settle();
    CHECK(seat.release(1));
    for (u8 usage : {4, 5, 6})
    {
        Model::tap(port, usage);
    }
    CHECK(Model::queued[port] == 2);
}

void expect_tap(u8 port)
{
    ok_input_event batch[8]{};
    CHECK(seat.read_input(2, 0, ticks, batch).status().code() == StatusCode::would_block);
    Model::tap(port, 7);
    CHECK(seat.read_input(2, 0, ticks, batch).value() == 4);
    CHECK(batch[0].code == 32 && batch[0].value && batch[2].code == 32 && !batch[2].value);
}

// A device waiting for a host entry cannot take the one a reset frees.
void reset_keeps_entry()
{
    for (bool fails : {false, true})
    {
        for (u8 port = 2; port <= 5; ++port)
        {
            Model::change(port, port == 2 ? keyboard : other);
            settle();
        }
        Model::change(1, other);
        settle();
        CHECK(controller.device_count() == 4);
        exhaust(2);
        CHECK(seat.acquire(2, [](auto) { return false; }));
        if (fails)
        {
            Model::fail = trb_address_device;
        }
        settle();
        CHECK(!Model::fail && controller.device_count() == 4);
        CHECK(controller.device(0)->port == (fails ? 1 : 2));
        if (fails)
        {
            // The keyboard gets the next free place, after its delay.
            ticks += timeout_ns;
            Model::change(1, empty);
            settle();
            CHECK(controller.device(0)->port == 2);
        }
        expect_tap(2);
        // Unplugged during the reset, it gives the entry to the waiting device.
        Model::change(1, other);
        settle();
        CHECK(seat.release(2));
        exhaust(2);
        CHECK(seat.acquire(2, [](auto) { return false; }));
        Model::change(2, empty);
        settle();
        CHECK(controller.device_count() == 4 && controller.device(0)->port == 1);
        CHECK(seat.release(2));
        for (u8 port : {1, 3, 4, 5})
        {
            Model::change(port, empty);
        }
        settle();
        check_empty();
    }
}

// A second keyboard types only once the first one is gone or fails.
void reset_keeps_node()
{
    enum class Outcome
    {
        returns,
        returns_again,
        gone,
        command_fails,
        disable_fails
    };
    for (auto outcome :
         {Outcome::returns, Outcome::returns_again, Outcome::gone, Outcome::command_fails, Outcome::disable_fails})
    {
        Model::change(1, mouse);
        settle();
        Model::change(2, keyboard);
        settle();
        // The duplicate comes first in the host's order.
        Model::change(1, keyboard);
        settle();
        CHECK(controller.device(0)->port == 1 && controller.device(1)->port == 2);
        exhaust(2);
        // The acquisition's first polls already submit the command.
        Model::fail = outcome == Outcome::disable_fails ? u32{trb_disable_slot} : 0;
        CHECK(seat.acquire(2, [](auto) { return false; }));
        u8 working = 1;
        switch (outcome)
        {
            case Outcome::returns_again:
                // Taken again while the keyboard is being configured.
                Model::delay = trb_configure_endpoint;
                settle();
                CHECK(Model::deferred.parameter && seat.release(2));
                CHECK(seat.acquire(2, [](auto) { return false; }));
                Model::resume();
                working = 2;
                break;
            case Outcome::returns:
                working = 2;
                break;
            case Outcome::gone:
                Model::change(2, empty);
                break;
            case Outcome::command_fails:
                Model::fail = trb_address_device;
                break;
            case Outcome::disable_fails:
                break;
        }
        settle();
        CHECK(!Model::fail);
        expect_tap(working);
        ticks += timeout_ns;
        settle();
        expect_tap(working);
        CHECK(seat.release(2));
        Model::change(1, empty);
        Model::change(2, empty);
        settle();
        check_empty();
    }
}

// With many ports one call does not reach the reset device's. The duplicate,
// configured again first, still leaves it the node.
void slow_scan()
{
    CHECK(Model::ports == 255);
    Model::change(1, tablet);
    settle(1);
    Model::change(2, mouse);
    settle(1);
    Model::change(1, mouse);
    settle(1);
    CHECK(controller.device(0)->port == 1 && controller.device(1)->port == 2);
    CHECK(inputs[1]->deactivate());
    for (usize i = 0; i < in_flight; ++i)
    {
        Model::report(2, {0, 5, 0});
    }
    CHECK(inputs[1]->activate());
    CHECK(!poll(1));
    settle(1);
    CHECK(controller.device_count() == 2);
    Model::report(2, {0, 7, 0});
    CHECK(once(1) == 2);
    expect(0, OK_INPUT_TYPE_REL, OK_INPUT_REL_X, 7);
    Model::change(1, empty);
    Model::change(2, empty);
    settle(1);
    check_empty();
}

// The compositor's reader over a mouse that is unplugged and replaced.
void compositor_reader()
{
    constexpr u32 node = 1;
    comp_server server{};
    input_losses dropped{};
    auto dispatch = [&] { dispatch_input(&server, node, static_cast<int>(node), &dropped); };
    auto button = [&](bool down)
    {
        Model::report(1, {down, 0, 0});
        dispatch();
    };
    Model::change(1, mouse);
    settle();
    acquire();
    quiet();
    input_baseline(static_cast<int>(node), &dropped);
    button(true);
    button(false);
    CHECK(server.presses == 1 && server.clicks == 1 && !server.cancels);
    // The release of an unplugged mouse is no click, and the next press is one.
    button(true);
    Model::change(1, mouse);
    settle(2);
    dispatch();
    dispatch();
    CHECK(server.presses == 2 && server.clicks == 1 && server.cancels == 1);
    button(true);
    button(false);
    CHECK(server.presses == 3 && server.clicks == 2);
    // Motion waits unread. The loss is seen before the read, or during it.
    for (bool during : {false, true})
    {
        Model::report(1, {0, 5, 0});
        CHECK(!seat.service(ticks));
        Model::change(1, mouse);
        if (during)
        {
            housekeeping = 2;
        }
        else
        {
            CHECK(!seat.service(ticks) && !seat.service(ticks));
            CHECK(seat.input_readable(2, node)); // The loss wakes the reader.
        }
        dispatch();
        settle(2);
        const auto before = server.presses;
        button(true);
        button(false);
        CHECK(server.presses == before + 1 && server.clicks == server.presses - 1);
    }
    CHECK(seat.release(2));
    // What another holder lost is no loss of this lease.
    CHECK(seat.acquire(1, [](auto) { return false; }));
    settle();
    for (u32 i = 0; i < seat.input_info(node).value().queue_capacity; ++i)
    {
        Model::report(1, {0, 5, 0});
        CHECK(!seat.service(ticks));
    }
    CHECK(seat.input_info(node).value().dropped != dropped.seat && seat.release(1));
    acquire();
    quiet();
    input_baseline(static_cast<int>(node), &dropped);
    button(true);
    button(false);
    CHECK(server.presses == 6);
    CHECK(seat.release(2));
    Model::change(1, empty);
    settle();
    check_empty();
}

void lease_during_setup()
{
    for (auto step : {trb_address_device, trb_configure_endpoint})
    {
        Model::change(1, keyboard);
        Model::delay = step;
        settle();
        CHECK(Model::deferred.parameter);
        Model::tap(1, 6);
        CHECK(seat.acquire(1, [](auto) { return false; }));
        Model::resume();
        settle();
        CHECK(!once());
        Model::tap(1, 4);
        CHECK(once() == 4);
        expect(0, OK_INPUT_TYPE_KEY, OK_INPUT_KEY_A, 1);
        CHECK(seat.release(1));
        Model::change(1, empty);
        settle();
        check_empty();
    }
}

// Taking the seat drops what a tablet has, but neither its place nor the first
// click, and every click says where it is.
void first_tablet_click()
{
    Model::change(1, tablet);
    settle(2);
    ok_input_event batch[8]{};
    for (u8 moves : {1, 11, 16})
    {
        for (u8 i = 0; i < moves; ++i)
        {
            Model::move(1, i, i);
        }
        Model::press(1, true);
        Model::press(1, false);
        Model::move(1, 100, 50);
        const auto resets = Model::allocated;
        acquire();
        quiet(2);
        CHECK(!Model::queued[1] && Model::allocated == resets);
        for (bool down : {true, false})
        {
            Model::press(1, down);
            CHECK(seat.read_input(2, 2, ticks, batch).value() == 4);
            CHECK(batch[0].type == OK_INPUT_TYPE_ABS && batch[0].code == OK_INPUT_ABS_X && batch[0].value == 32767);
            CHECK(batch[1].type == OK_INPUT_TYPE_ABS && batch[1].code == OK_INPUT_ABS_Y && batch[1].value == 16384);
            CHECK(batch[2].type == OK_INPUT_TYPE_KEY && batch[2].code == OK_INPUT_BTN_LEFT && batch[2].value == down);
            CHECK(batch[3].type == OK_INPUT_TYPE_SYN);
        }
        CHECK(seat.release(2));
    }
    // One that moves all the time is not silent for long.
    acquire();
    usize reports = 0;
    while (!seat.input_readable(2, 2))
    {
        CHECK(++reports <= stale_limit);
        Model::move(1, static_cast<u8>(reports), 0);
        CHECK(!seat.service(ticks));
    }
    CHECK(reports > 28 && seat.release(2));
    Model::change(1, empty);
    settle(2);
    check_empty();
}

void dropped_release()
{
    Model::change(1, keyboard);
    settle();
    CHECK(seat.acquire(1, [](auto) { return false; }));
    settle();
    auto info = seat.input_info(0).value();
    Model::report(1, {2, 0, 0, 0, 0, 0, 0, 0});
    ok_input_event batch[2]{};
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 2);
    comp_pressed pressed{};
    CHECK(batch[0].code == 42 && comp_pressed_change(&pressed, 0, batch[0].code, batch[0].value));
    Model::report(1, {0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(!seat.service(ticks));
    for (u32 i = 0; i < info.queue_capacity / 4; ++i)
    {
        Model::report(1, {0, 0, 4, 0, 0, 0, 0, 0});
        Model::report(1, {0, 0, 0, 0, 0, 0, 0, 0});
        CHECK(!seat.service(ticks));
    }
    CHECK(seat.input_info(0).value().dropped == info.dropped + 2);
    // Another device still owns the same button. Drop only the partial frame and Shift.
    comp_pointer_frame pending{};
    pending.dx = 8;
    CHECK(comp_frame_button(&pending, OK_INPUT_BTN_RIGHT, 1));
    CHECK(comp_pressed_change(&pressed, 0, OK_INPUT_BTN_LEFT, 1));
    CHECK(!comp_pressed_change(&pressed, 1, OK_INPUT_BTN_LEFT, 1));
    u32 released = 0;
    comp_input_lost(
        &pressed,
        &pending,
        0,
        [](void* data, u32 code)
        {
            CHECK(code == 42);
            ++*static_cast<u32*>(data);
        },
        &released
    );
    CHECK(released == 1 && !pending.dx && !pending.buttons);
    CHECK(comp_pressed_change(&pressed, 1, 42, 1) && comp_pressed_change(&pressed, 1, 42, 0));
    CHECK(comp_pressed_change(&pressed, 1, OK_INPUT_BTN_LEFT, 0));
    CHECK(seat.release(1));
    Model::change(1, empty);
    settle();
    check_empty();
}

// A tablet's button held since before the lease: its release ends no press,
// also not one that another device holds.
void lease_change()
{
    Model::change(1, tablet);
    settle(2);
    Model::press(1, true);
    acquire();
    quiet(2);
    Model::press(1, false);
    ok_input_event batch[8]{};
    CHECK(seat.read_input(2, 2, ticks, batch).value() == 4);
    CHECK(batch[2].code == OK_INPUT_BTN_LEFT && !batch[2].value);
    comp_pressed pressed{};
    CHECK(comp_pressed_change(&pressed, 3, OK_INPUT_BTN_LEFT, 1));
    CHECK(!comp_pressed_change(&pressed, 2, OK_INPUT_BTN_LEFT, batch[2].value));
    CHECK(comp_pressed_change(&pressed, 3, OK_INPUT_BTN_LEFT, 0));
    CHECK(seat.release(2));
    Model::change(1, empty);
    settle();
    check_empty();
}

void reserved_nodes()
{
    CHECK(seat.acquire(1, [](auto) { return false; }));
    ok_input_device_info info[3]{};
    for (u32 index = 0; index < 3; ++index)
    {
        info[index] = seat.input_info(index).value();
    }
    CHECK(run_seatprobe(info, nullptr, 0));
    Model::change(1, mouse);
    settle();
    Model::report(1, {0, 8, 0});
    ok_input_event batch[4]{};
    CHECK(seat.read_input(1, 1, ticks, batch).value() == 2);
    CHECK(run_seatprobe(info, batch, 0));
    CHECK(run_seatprobe(info, batch, 1));
    Model::change(1, empty);
    settle();
    CHECK(seat.release(1));
    check_empty();
}

void boot(std::string_view scenario)
{
    if (scenario == "luns" || scenario == "report-luns")
    {
        controller.publish_ =
            [](const NativeModuleContext&, ModuleDeviceClass, std::string_view, std::string_view, void*)
        { return Status{}; };
        controller.withdraw_ = [](const NativeModuleContext&, std::string_view) { return Status{}; };
        CHECK(controller.initialize({}) && !controller.storage(0));
        Model::multiple = true;
        const bool uas = scenario == "report-luns";
        Model::change(1, uas ? attached_scsi : storage, true, usb::Speed::high);
        for (unsigned i = 0; i < 40; ++i)
        {
            controller.service();
        }
        auto* first = controller.storage(0);
        auto* second = controller.storage(1);
        CHECK(
            first && second && first != second && first->model() == "Acme Stick SN41"
            && second->model() == first->model()
        );
        CHECK(first->device().geometry().block_count == 64);
        CHECK(second->device().geometry().block_count == (uas ? 73 : 65));
        if (uas)
        {
            CHECK(!controller.storage(2));
        }
        else
        {
            CHECK(controller.storage(15) && controller.storage(15)->device().geometry().block_count == 79);
            Model::empty_card = true;
            CHECK(!second->medium()->check() && !second->device().flush());
            CHECK(first->medium()->check() && first->device().flush());
            Model::empty_card = false;
            CHECK(second->medium()->reopen() && second->device().flush());
        }
        Model::change(1, empty);
        controller.service();
        CHECK(!first->device().flush() && !second->device().flush());
        CHECK(!controller.storage(0) && !controller.storage(1));
        return;
    }
    if (scenario == "disk" || scenario == "disk-root")
    {
        static os::drivers::BlockDriver* objects[2]{};
        controller.publish_ = [](const NativeModuleContext&,
                                 ModuleDeviceClass kind,
                                 std::string_view name,
                                 std::string_view interface,
                                 void* object)
        {
            CHECK(kind == ModuleDeviceClass::block && interface == os::drivers::block_interface);
            CHECK(name == "usb-block0" || name == "usb-block1");
            objects[name.back() - '0'] = static_cast<os::drivers::BlockDriver*>(object);
            return Status{};
        };
        controller.withdraw_ = [](const NativeModuleContext&, std::string_view) { return Status::busy(); };
        Model::change(1, storage);
        CHECK(controller.initialize({}) && objects[0]);
        auto& old = objects[0]->device();
        CHECK(old.geometry().block_count == 64);
        std::byte sector[512]{};
        CHECK(old.read_blocks(1, sector) && sector[0] == std::byte{42});
        Model::pull_read = true;
        CHECK(!old.read_blocks(0, sector));
        Model::pull_read = false;
        Model::change(1, storage);
        for (unsigned n = 0; n < 32; ++n)
        {
            controller.service();
        }
        CHECK(objects[1] && objects[1]->device().read_blocks(0, sector));
        CHECK(!old.flush() && !old.write_blocks(0, sector));
        Model::fail_sync = scenario == "disk";
        if (scenario == "disk-root")
        {
            // The seal still writes after the producers have stopped, then ends the host itself.
            auto& root = *objects[1];
            CHECK(root.shutdown_capability() && root.preflight_shutdown());
            CHECK(controller.shutdown(ModuleShutdownPhase::stop) && Model::running);
            CHECK(controller.service().code() == StatusCode::no_device);
            CHECK(root.device().read_blocks(0, sector) && root.device().flush());
            CHECK(root.stop_shutdown() && !Model::running && !root.device().flush());
            CHECK(controller.shutdown(ModuleShutdownPhase::stop));
            return;
        }
        // The host still stops, or the root would lose its seal. The disk keeps
        // the failure for the verdict.
        CHECK(controller.shutdown(ModuleShutdownPhase::stop) && !Model::running);
        CHECK(controller.shutdown(ModuleShutdownPhase::stop));
        CHECK(objects[0]->shutdown_capability());
        CHECK(objects[1]->shutdown_capability().code() == StatusCode::io_error);
        return;
    }
    if (scenario == "stall")
    {
        static os::drivers::BlockDriver* disk{};
        controller.publish_ =
            [](const NativeModuleContext&, ModuleDeviceClass, std::string_view, std::string_view, void* object)
        {
            disk = static_cast<os::drivers::BlockDriver*>(object);
            return Status{};
        };
        Model::refuse_serial = Model::refuse_max = true;
        Model::change(1, storage);
        CHECK(controller.initialize({}) && disk && disk->model() == "Acme Stick" && Model::recoveries == 2);
        auto& block = disk->device();
        const auto generation = controller.generation();
        std::byte sector[512]{};

        struct Case
        {
            Trouble trouble;
            bool survives;
            unsigned halts, resets;
        };

        for (const auto& c :
             {Case{Trouble::data, false, 1, 0},
              Case{Trouble::status, true, 1, 0},
              Case{Trouble::status_twice, false, 2, 1},
              Case{Trouble::garbled, false, 0, 1},
              Case{Trouble::command, false, 1, 1}})
        {
            // Long enough to pass the end of the rings between two troubles.
            for (unsigned n = 0; n < 20; ++n)
            {
                CHECK(block.read_blocks(n, sector) && sector[511] == std::byte{42});
            }
            Model::recoveries = Model::cleared = Model::rebuilt = 0;
            Model::trouble = c.trouble;
            const auto status = block.read_blocks(1, sector);
            CHECK(status.ok() == c.survives && (status || status.code() == StatusCode::io_error));
            CHECK(Model::recoveries == c.halts && Model::rebuilt == c.resets);
            CHECK(Model::cleared == c.halts + 2 * c.resets && Model::trouble == Trouble::none);
            CHECK(block.read_blocks(1, sector) && block.flush());
        }
        CHECK(controller.generation() == generation && Model::allocated == 1);
        // Silence still ends the disk.
        Model::trouble = Trouble::silent;
        CHECK(!block.read_blocks(1, sector) && block.flush().code() == StatusCode::no_device);
        return;
    }
    if (scenario == "uas" || scenario == "streams")
    {
        static os::drivers::BlockDriver* disk{};
        controller.publish_ =
            [](const NativeModuleContext&, ModuleDeviceClass, std::string_view, std::string_view, void* object)
        {
            disk = static_cast<os::drivers::BlockDriver*>(object);
            return Status{};
        };
        Model::change(1, attached_scsi, true, scenario == "uas" ? usb::Speed::high : usb::Speed::super);
        CHECK(controller.initialize({}) && disk && disk->model() == "Acme Stick SN41");
        auto& block = disk->device();
        std::byte sector[512]{};
        for (const auto trouble : {Trouble::refused, Trouble::midway})
        {
            for (unsigned n = 0; n < 40; ++n)
            {
                CHECK(block.read_blocks(n, sector) && sector[511] == std::byte{42} && block.flush());
            }
            Model::recoveries = 0;
            Model::trouble = trouble;
            // The answer comes at once although the data never does.
            const auto start = ticks;
            CHECK(block.read_blocks(1, sector).code() == StatusCode::io_error);
            CHECK(ticks - start < timeout_ns && Model::trouble == Trouble::none);
            CHECK(Model::recoveries == (trouble == Trouble::midway || scenario == "streams"));
        }
        CHECK(block.read_blocks(1, sector) && block.flush() && Model::allocated == 1);
        Model::trouble = Trouble::silent;
        CHECK(!block.read_blocks(1, sector) && block.flush().code() == StatusCode::no_device);
        return;
    }
    if (scenario == "hub")
    {
        Model::change(1, hub, true, usb::Speed::high);
        Model::kind[2] = keyboard;
        Model::kind[3] = mouse;
        CHECK(controller.initialize({}) && controller.device_count() == 3);
        CHECK(Model::powered == 2 && Model::resets == 2);
        CHECK(class_driver->bind(controller, 3));
        Model::report(2, {0, 0, 4, 0, 0, 0, 0, 0});
        display::InputSample data[8]{};
        CHECK(inputs[0]->poll(data) == 2 && data[0].record.code == 30);
        Model::child[1] = 265;
        Model::changed[1] = 8;
        for (unsigned i = 0; i < 8; ++i)
        {
            inputs[0]->poll(data);
        }
        CHECK(!(Model::child[1] & 256) && controller.device_count() == 2);
        Model::change(1, empty);
        for (unsigned i = 0; i < 12; ++i)
        {
            inputs[0]->poll(data);
        }
        CHECK(!controller.device_count() && Model::disabled == 3);
        return;
    }
    if (scenario == "bounded")
    {
        Model::bad_length = true;
        Model::change(1, keyboard);
        CHECK(controller.initialize({}));
        for (unsigned i = 0; i < 6; ++i)
        {
            ticks += timeout_ns;
            for (unsigned n = 0; n < 32; ++n)
            {
                controller.service();
            }
        }
        CHECK(Model::allocated == 3 && !controller.device_count());
        Model::bad_length = false;
        Model::change(1, keyboard);
        for (unsigned n = 0; n < 32; ++n)
        {
            controller.service();
        }
        CHECK(controller.device_count() == 1);
        return;
    }
    if (scenario == "pull")
    {
        CHECK(controller.initialize({}));
        for (unsigned pull = 0; pull <= 12; ++pull)
        {
            Model::change(1, keyboard);
            for (unsigned i = 0; i <= pull; ++i)
            {
                controller.service();
            }
            Model::change(1, empty);
            for (unsigned n = 0; n < 32; ++n)
            {
                controller.service();
            }
            CHECK(!controller.device_count() && Model::allocated == Model::disabled);
        }
        return;
    }
    if (scenario == "reports")
    {
        HidDevice<display::InputDevice> device;
        constexpr u8 keyboard_fields[]{5,    7, 0x85, 1,    0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8,
                                       0x81, 2, 0x19, 0,    0x29, 127,  0x25, 127,  0x75, 8, 0x95, 6, 0x81, 0, 5,    12,
                                       0x85, 2, 9,    0xe9, 0x25, 1,    0x75, 1,    0x95, 1, 0x81, 2};
        CHECK(usb::hid::parse_pointer(keyboard_fields, device.layout_, &device.keyboard_, true));
        u8 keys[]{1, 2, 4, 4, 0, 0, 0, 0};
        device.keyboard_report(keys, sizeof(keys));
        CHECK(device.queue_.count == 3 && device.queue_.records[0].code == 42 && device.queue_.records[1].code == 30);
        u8 volume[]{2, 1};
        device.keyboard_report(volume, 2);
        CHECK(device.queue_.count == 5 && device.queue_.records[3].code == 115);
        device.keyboard_report(keys, 3);
        CHECK(device.queue_.count == 5);
        constexpr u8 mouse_fields[]{5,    9,  0x19, 1,   0x29, 5,   0x15, 0, 0x25, 1, 0x75, 1,  0x95, 5,
                                    0x81, 2,  0x75, 3,   0x95, 1,   0x81, 1, 5,    1, 9,    48, 9,    49,
                                    9,    56, 0x15, 129, 0x25, 127, 0x75, 8, 0x95, 3, 0x81, 6};
        CHECK(usb::hid::parse_pointer(mouse_fields, device.layout_, nullptr, true));
        u8 wheel[]{16, 4, 254, 255};
        device.queue_.count = 0;
        device.mouse_report(wheel, 3);
        CHECK(!device.queue_.count);
        device.mouse_report(wheel, 4);
        CHECK(
            device.queue_.count == 5 && device.queue_.records[0].code == 0x114 && device.queue_.records[3].value == -1
        );
        return;
    }
    Model::change(1, tablet);
    if (scenario == "duplicate")
    {
        CHECK(controller.initialize({}) && class_driver->bind(controller, 3));
        auto& device = controller.memory_->devices[0];
        CHECK(device.live && device.interrupt_running);
        const auto trb = controller.dma(&device.interrupt.trbs[0]);
        controller.interrupt_complete(device.slot, device.dci, trb, code_success << 24);
        CHECK(device.ready_count == 1);
        controller.interrupt_complete(device.slot, device.dci, trb, code_success << 24);
        CHECK(!device.live && !device.interrupt_running && !device.ready_count);
        return;
    }
    if (scenario == "retry")
    {
        Model::hold_descriptor = true;
    }
    else if (scenario == "disconnect")
    {
        Model::change(1, keyboard);
        Model::change(2, mouse);
        Model::change(3, tablet);
        Model::unplug_on_protocol = 1;
    }
    else if (scenario == "late")
    {
        Model::change(2, mouse);
        Model::change(3, other);
        Model::delay_address = 3;
    }
    else
    {
        CHECK(scenario == "priority" || scenario == "gone");
        Model::refuse_descriptor = true;
        Model::unplug_on_protocol = scenario == "gone" ? 1 : 0;
        Model::change(2, mouse);
    }
    CHECK(controller.initialize({}));
    CHECK(class_driver->bind(controller, scenario == "priority" ? 1 : 2));
    if (scenario == "priority" || scenario == "gone")
    {
        CHECK((inputs[0] != nullptr) == (scenario == "gone") && inputs[1] && !inputs[2]);
        Model::report(2, {0, 7, 0});
        CHECK(once(1) == 2);
        return;
    }
    CHECK(inputs[2]);
    if (scenario == "retry")
    {
        CHECK(Model::descriptors == 1 && !controller.device_count());
        Model::resume();
        ticks += timeout_ns;
        settle(2);
        CHECK(Model::descriptors == 2);
    }
    else
    {
        CHECK(!inputs[0] && inputs[1] && controller.device_count() == 2);
        if (scenario == "late")
        {
            CHECK(!Model::posted && !Model::descriptors);
            Model::resume();
            settle(2);
            CHECK(Model::disabled == 1 && Model::allocated == 3 && Model::posted == 2);
        }
        Model::report(2, {0, 7, 0});
        CHECK(once(1) == 2);
    }
    Model::report(scenario == "disconnect" ? 3 : 1, {100, 0});
    CHECK(once(2) == 3);
    expect(0, OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, scenario == "disconnect" ? 100 : 32767);
}

// The native seat cancels frame actions on loss, but commits them on release.
struct Window final : display::InputTaker
{
    bool grabbed{}, closed{};
    unsigned losses{}, presses{};

    bool takes() override
    {
        return true;
    }

    void input_lost(u32 device, u64) override
    {
        CHECK(device == 1 && grabbed);
        grabbed = false;
        ++losses;
    }

    bool input(u32 device, std::span<const ok_input_event> events, const std::array<display::InputAxis, 2>&) override
    {
        CHECK(device == 1);
        for (const auto& event : events)
        {
            if (event.type == OK_INPUT_TYPE_KEY && event.code == OK_INPUT_BTN_LEFT)
            {
                if (event.value)
                {
                    CHECK(presses == losses);
                    ++presses;
                }
                else if (grabbed)
                {
                    closed = true;
                }
                grabbed = event.value;
            }
        }
        return true;
    }

    void seat_lost(u32, bool) override
    {
    }

    void retirement_blanked(u32) override
    {
    }

    void finish_input() override
    {
    }

    u64 blanks(u64) override
    {
        return 0;
    }

    void blanked(u64, bool) override
    {
    }

    Result<bool> begin_present(u32, u32) override
    {
        return true;
    }

    void presented(u32, u32) override
    {
    }
};

void native_loss()
{
    static Window window;
    Model::change(1, mouse);
    settle();
    CHECK(seat.acquire(1, [](auto) { return false; }));
    settle();
    seat.set_input_taker(window);
    Model::report(1, {1, 0, 0});
    CHECK(!seat.service(ticks) && window.grabbed);
    Model::change(1, mouse);
    settle(2); // Replacement already active when the mouse node is next polled.
    Model::report(1, {1, 0, 0});
    CHECK(!seat.service(ticks) && window.losses == 1 && !window.grabbed);
    CHECK(!seat.service(ticks) && window.presses == 2 && !window.closed);
    Model::change(1, empty);
    CHECK(!seat.service(ticks) && window.losses == 2 && !window.grabbed);
    CHECK(!seat.service(ticks) && !window.closed);
    CHECK(seat.release(1));
}

void reuse()
{
    Model::change(2, keyboard);
    Model::change(3, mouse);
    Model::change(4, keyboard);
    Model::change(5, other);
    CHECK(!poll() && controller.device_count() == 4);
    const auto mouse_id = controller.device(1)->generation;
    Model::change(1, tablet);
    CHECK(!poll() && controller.device(0)->port == 2);
    Model::change(2, empty);
    lose(0);
    CHECK(controller.device(0)->port == 1);
    CHECK(controller.device(1)->generation == mouse_id);
    Model::report(4, {0, 0, 4, 0, 0, 0, 0, 0});
    CHECK(poll() == 2);
    Model::change(1, empty);
    Model::change(4, empty);
    Model::change(5, empty);
    CHECK(poll() == 2 && !controller.device(0) && controller.device(1)->generation == mouse_id);
    for (usize i = 0; i < 1024; ++i)
    {
        Model::change(1, keyboard);
        CHECK(!poll() && controller.device_count() == 2);
        Model::report(1, {0, 0, 4, 0, 0, 0, 0, 0});
        CHECK(poll() == 2);
        expect(0, 1, 30, 1);
        Model::change(1, empty);
        CHECK(poll() == 2);
        expect(0, 1, 30, 0);
        CHECK(Model::allocated == Model::disabled + 1);
        Model::report(3, {0, 1, 0});
        CHECK(poll(1) == 2 && controller.device(1)->generation == mouse_id);
    }
    Model::change(3, empty);
    CHECK(!poll());
    check_empty();
}
} // namespace

static int node_info(int node, unsigned long request, ok_input_device_info* info)
{
    CHECK(request == OK_INPUT_IOC_GET_INFO);
    *info = seat.input_info(static_cast<u32>(node)).value();
    return 0;
}

static ssize_t node_read(int node, ok_input_event* events, size_t bytes)
{
    for (; housekeeping; --housekeeping)
    {
        CHECK(!seat.service(ticks));
    }
    const auto got = seat.read_input(2, static_cast<u32>(node), ticks, {events, bytes / sizeof(*events)});
    return got ? static_cast<ssize_t>(got.value() * sizeof(*events)) : -1;
}

static void comp_seat_input_lost(comp_server* server, unsigned device, u32, u32)
{
    comp_input_lost(
        &server->pressed,
        &server->frame,
        device,
        [](void* data, u32) { ++*static_cast<unsigned*>(data); },
        &server->cancels
    );
}

static void comp_seat_input(comp_server* server, unsigned device, u32 type, u32 code, i32 value, u64)
{
    if (comp_frame_accept(&server->frame, type, code) && type == OK_INPUT_TYPE_KEY
        && comp_pressed_change(&server->pressed, device, code, value))
    {
        ++(value ? server->presses : server->clicks);
    }
}

namespace ok
{
Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(const NativeModuleContext&, usize bytes, u64)
{
    CHECK(bytes == sizeof(memory_));
    return DmaCoherentBuffer{&memory_, dma(&memory_), {}, bytes};
}

Status native_module_dma_free_coherent(const DmaCoherentBuffer& buffer)
{
    CHECK(buffer.cpu == &memory_ && !Model::running);
    return {};
}

Status arch::initialize_clock()
{
    return Status::success();
}

Result<u64> arch::monotonic_nanoseconds()
{
    ticks += 1'000'000;
    return ticks;
}

void native_module_log(const NativeModuleContext&, std::string_view)
{
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    std::abort();
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass type,
    std::string_view name,
    std::string_view interface,
    void* object
)
{
    if (name == usb::host_device)
    {
        return Status::busy();
    }
    if (type == ModuleDeviceClass::generic)
    {
        CHECK(name == usb::hid_device && interface == usb::class_interface && !class_driver);
        class_driver = static_cast<usb::ClassDriver*>(object);
        return Status::success();
    }
    CHECK(type == ModuleDeviceClass::input && interface == display::input_interface);
    for (usize i = 0; i < 3; ++i)
    {
        if (name == usb::input_devices[i])
        {
            CHECK(!inputs[i]);
            inputs[i] = static_cast<display::InputDevice*>(object);
            return Status::success();
        }
    }
    return Status::not_found();
}
} // namespace ok

int main(int argc, char** argv)
{
    NativeModuleContext context{};
    CHECK(ok_native_module_descriptor.init(context) && registered_shutdown);
    if (argc > 1 && std::string_view(argv[1]) != "limited")
    {
        boot(argv[1]);
        std::printf(
            "USB_HOTPLUG_PASS scope=boot scenario=%s checks=%lu\n",
            argv[1],
            static_cast<unsigned long>(checks)
        );
        return 0;
    }
    if (argc > 1)
    {
        Model::ports = 255;
        Model::change(1, tablet);
        Model::change(2, mouse);
    }
    else
    {
        failed_start();
    }
    CHECK(controller.initialize({}));
    CHECK(class_driver->bind(controller, argc > 1 ? 2 : 3));
    if (argc > 1)
    {
        CHECK(!inputs[0] && inputs[1] && inputs[2]);
        CHECK(inputs[2]->axis(0).value().maximum == 100);
        for (usize i = 3; i <= Model::ports; ++i)
        {
            Model::state[i] = Model::power | connection_change;
        }
        CHECK(!once(1) && Model::accesses <= 2 + 16 + 1);
        CHECK(!(Model::state[8] & connection_change) && (Model::state[9] & connection_change));
        settle(1);
        CHECK(!(Model::state[255] & connection_change));
        const auto posted = Model::posted;
        Model::change(2, keyboard);
        lose(1);
        CHECK(Model::posted == posted);
        Model::change(2, mouse);
        CHECK(!poll(1) && Model::posted == posted + 1);
        Model::change(1, empty);
        Model::change(2, empty);
        lose(1);
        check_empty();
        slow_scan();
    }
    else
    {
        CHECK(inputs[0] && inputs[1] && inputs[2]);
        reconnect();
        open_reader();
        failures();
        takeover();
        tablet_retry();
        tablet_replacement();
        nonblocking();
        full_queues();
        lease_backlog();
        ring_overflow();
        halted_endpoint();
        returning_kind();
        reset_keeps_entry();
        reset_keeps_node();
        compositor_reader();
        lease_during_setup();
        first_tablet_click();
        lease_change();
        dropped_release();
        reserved_nodes();
        reuse();
        native_loss();
    }
    CHECK(registered_shutdown(ModuleShutdownPhase::capability));
    CHECK(registered_shutdown(ModuleShutdownPhase::preflight) && Model::running);
    CHECK(registered_shutdown(ModuleShutdownPhase::stop));
    CHECK(!once(1) && !Model::accesses);
    Model::ignore_halt = true;
    CHECK(!controller.halt_reset() && Model::running);
    Model::ignore_halt = false;
    CHECK(controller.halt_reset() && !Model::running);
    std::printf("USB_HOTPLUG_PASS scope=hosted-model checks=%lu\n", static_cast<unsigned long>(checks));
}
