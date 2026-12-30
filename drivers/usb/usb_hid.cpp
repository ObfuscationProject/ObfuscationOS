// Native module "usb-hid". The boot glue binds os.usb.class-driver.v10 to
// the xHCI host. Seat nodes persist so polling can find the next device
// even when the last one is gone. Use report protocol when a layout is available.

#include <ok/arch/clock.hpp>
#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/uapi/input.h>
#include "../input/loss.h"
#include "../module_lifecycle.hpp"
#include "../virtio/poll.hpp"
#include "hid_report.hpp"
#include "usb.hpp"

namespace
{
using namespace ok;
namespace usb = os::drivers::usb;

// HID keyboard usages 0x00..0x52 to evdev key codes (0: none).
constexpr u8 usage_keys[0x53] = {
    0,   0,   0,   0,  30, 48, 46, 32, 18,  33,  34,  35,  23,  36,  37,  38,  // 0x00
    50,  49,  24,  25, 16, 19, 31, 20, 22,  47,  17,  45,  21,  44,  2,   3,   // 0x10
    4,   5,   6,   7,  8,  9,  10, 11, 28,  1,   14,  15,  57,  12,  13,  26,  // 0x20
    27,  43,  43,  39, 40, 41, 51, 52, 53,  58,  59,  60,  61,  62,  63,  64,  // 0x30
    65,  66,  67,  68, 87, 88, 99, 70, 119, 110, 102, 104, 111, 107, 109, 106, // 0x40
    105, 108, 103,                                                             // 0x50
};
// Modifier bits 0..7 of a boot report.
constexpr u16 modifier_keys[8] = {29, 42, 56, 125, 97, 54, 100, 126};

struct Queue
{
    static constexpr usize capacity = 128; // Twelve tablet reports fit at nine records each.
    display::InputRecord records[capacity]{};
    usize head{0}, count{0};

    void push(display::InputRecord record)
    {
        if (count == capacity)
        {
            head = (head + 1) % capacity;
            --count;
        }
        records[(head + count++) % capacity] = record;
    }
};

enum class Kind : u8
{
    keyboard,
    mouse,
    tablet
};

usb::Host& service_host();
void service();
u64 host_generation();

// A tablet keeps its position only without a reset, so its own queue is read
// out instead. It is empty once no report came for a while in which transfers
// were posted, and in any case after more reports than the host's buffers
// (12) and the queue (QEMU: 16) can hold together. A stalled guest finds the
// time over at once: enough polls must also have looked at the event ring.
constexpr u64 quiet_ns = 50'000'000;
constexpr u32 quiet_polls = 8, stale_reports = 32;

template <typename Input>
class HidDevice final : public Input
{
public:
    void attach(usb::Host& host, usize index, const usb::hid::PointerReport& layout, const usb::hid::Keyboard& keyboard)
    {
        const auto& info = *host.device(index);
        host_ = &host;
        index_ = index;
        generation_ = info.generation;
        port_ = info.port;
        returning_ = 0;
        layout_ = layout;
        keyboard_ = keyboard;
        // Only a tablet gets this far with old input.
        draining_ = info.generation <= reset_after_;
        drained_ = quiet_ = 0;
    }

    bool matches(const usb::Host* host) const
    {
        // A published hotplug node may be vacant between devices.
        if (!host_)
        {
            return true;
        }
        const auto* info = host_->device(index_);
        return host_ == host && info && info->generation == generation_;
    }

    void stop()
    {
        host_ = nullptr;
        stopped_ = true;
    }

    bool attached() const
    {
        return host_ != nullptr;
    }

    // Port of the device that an input reset took from this node, else 0.
    u8 returning() const
    {
        return returning_;
    }

    // It may hold input from before the lease or the node's last device.
    bool stale(const usb::DeviceInfo& info) const
    {
        return kind_ != Kind::tablet && info.generation <= reset_after_;
    }

    void check_connection()
    {
        if (host_)
        {
            const auto* info = host_->device(index_);
            if (!info || info->generation != generation_)
            {
                detach();
            }
        }
    }

    void prepare(Kind kind)
    {
        kind_ = kind;
        // Readers cache the range when opening a node.
        if (attached() && kind == Kind::tablet)
        {
            axes_[0] = {layout_.x.minimum, layout_.x.maximum, 0};
            axes_[1] = {layout_.y.minimum, layout_.y.maximum, 0};
        }
    }

    u32 capabilities() const override
    {
        u32 types = (1u << OK_INPUT_TYPE_SYN) | (1u << OK_INPUT_TYPE_KEY);
        if (kind_ != Kind::keyboard)
        {
            types |= 1u << OK_INPUT_TYPE_REL;
        }
        if (kind_ == Kind::tablet)
        {
            types |= 1u << OK_INPUT_TYPE_ABS;
        }
        return types;
    }

    Result<display::InputAxis> axis(u16 code) const override
    {
        if (kind_ != Kind::tablet || code > OK_INPUT_ABS_Y)
        {
            return Status::not_found("the USB HID device has no such absolute axis");
        }
        return axes_[code];
    }

    // The new holder gets nothing from before its lease. No count of transfers
    // tells what a keyboard still holds, so it is reset; so is a mouse.
    Status activate() override
    {
        usb::Guard guard(service_host());
        if (!guard)
        {
            return Status::busy();
        }
        loss_pending_ = false;
        if (attached() && kind_ == Kind::tablet)
        {
            forget();
            draining_ = true;
            drained_ = quiet_ = 0;
        }
        else if (attached())
        {
            host_->discard(index_, usb::Host::DiscardReason::stale_input);
            leave();
        }
        reset_after_ = host_generation();
        queue_.head = queue_.count = 0;
        for (auto& down : down_)
        {
            down = false;
        }
        return Status::success();
    }

    Status deactivate() override
    {
        return Status::success();
    }

    usize poll(std::span<display::InputSample> out) override
    {
        if (stopped_)
        {
            return 0;
        }
        usb::Guard guard(service_host());
        if (!guard)
        {
            return 0;
        }
        service();
        // Leave room for eight modifier changes, six releases, six presses and SYN.
        const usize max_records = keyboard_.count ? Queue::capacity : 8 + 6 + 6 + 1;
        u8 report[64];
        for (usize guard = 0; host_ && guard < 16; ++guard)
        {
            if (queue_.count + max_records > Queue::capacity)
            {
                break;
            }
            auto got = host_->interrupt(index_, report);
            if (!got)
            {
                detach();
                break;
            }
            if (!got.value())
            {
                settle();
                break;
            }
            const auto waiting = queue_.count;
            switch (kind_)
            {
                case Kind::keyboard:
                    keyboard_report(report, got.value());
                    break;
                case Kind::mouse:
                    mouse_report(report, got.value());
                    break;
                case Kind::tablet:
                    tablet_report({report, got.value()});
                    break;
            }
            if (draining_)
            {
                // Its buttons are the state the next report is compared with.
                queue_.count = waiting;
                quiet_ = 0;
                draining_ = ++drained_ < stale_reports;
            }
        }
        if (loss_pending_)
        {
            // Cancel native grabs before raw releases or replacement input.
            loss_pending_ = false;
            this->report_loss();
            return 0;
        }
        usize moved = 0;
        while (queue_.count && moved < out.size())
        {
            const auto record = queue_.records[queue_.head];
            out[moved++] = {record, display::InputOrigin::poll};
            if (record.type == OK_INPUT_TYPE_KEY)
            {
                down_[record.code] = record.value != 0;
            }
            queue_.head = (queue_.head + 1) % Queue::capacity;
            --queue_.count;
        }
        return moved;
    }

private:
    // A poll without a report.
    void settle()
    {
        if (!draining_)
        {
            return;
        }
        const auto now = arch::monotonic_nanoseconds();
        if (!quiet_++ && now)
        {
            quiet_since_ = now.value();
        }
        draining_ = quiet_ < quiet_polls || !now || now.value() - quiet_since_ < quiet_ns;
    }

    void forget()
    {
        for (auto& id : pressed_)
        {
            id = 0;
        }
        modifiers_ = buttons_ = 0;
        for (auto& usage : keys_)
        {
            usage = 0;
        }
        x_ = y_ = 0;
        positioned_ = false;
    }

    void leave()
    {
        if (host_->returning(port_))
        {
            returning_ = port_;
        }
        host_ = nullptr;
        draining_ = false;
        layout_ = {};
        forget();
    }

    // The marker comes before everything else: what the reader has of this
    // device is void, and the releases after it end no press. The SYN keeps
    // the replacement's first frame apart.
    void detach()
    {
        loss_pending_ = true;
        // A standby or half-configured device had no transfers to drain.
        reset_after_ = host_generation();
        leave();
        queue_.head = queue_.count = 0;
        queue_.push({OK_INPUT_TYPE_SYN, OS_INPUT_SYN_DROPPED, static_cast<i32>(++losses_)});
        // Only release presses already handed to the seat. A second detach
        // can interrupt a partially drained batch of releases.
        for (u16 code = 0; code < std::size(down_); ++code)
        {
            if (down_[code])
            {
                key(code, false);
            }
        }
        queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }

    void key(u16 code, bool pressed)
    {
        queue_.push({OK_INPUT_TYPE_KEY, code, pressed ? 1 : 0});
    }

    static u16 key_code(u32 usage)
    {
        if ((usage >> 16) == 12)
        {
            switch (usage & 65535)
            {
                case 0xe2:
                    return 113;
                case 0xe9:
                    return 115;
                case 0xea:
                    return 114;
                case 0xcd:
                    return 164;
                case 0xb5:
                    return 163;
                case 0xb6:
                    return 165;
                case 0xb7:
                    return 166;
                default:
                    return 0;
            }
        }
        if ((usage >> 16) != 7)
        {
            return 0;
        }
        usage &= 65535;
        if (usage < std::size(usage_keys))
        {
            return usage_keys[usage];
        }
        if (usage >= 224 && usage < 232)
        {
            return modifier_keys[usage - 224];
        }
        if (usage >= 104 && usage <= 115)
        {
            return usage + 79;
        }
        constexpr u8 more[]{69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71, 72, 73, 82, 83, 86, 127, 116, 117};
        return usage - 83 < std::size(more) ? more[usage - 83] : 0;
    }

    void key_fields(std::span<const u8> bytes)
    {
        if (bytes.empty())
        {
            return;
        }
        const u16 id = keyboard_.numbered ? bytes[0] : 256;
        if (!id)
        {
            return;
        }
        if (keyboard_.numbered)
        {
            bytes = bytes.subspan(1);
        }
        bool next[256]{};
        bool found = false;
        for (usize i = 0; i < keyboard_.count; ++i)
        {
            auto g = keyboard_.groups[i];
            if (g.id != (id & 255))
            {
                continue;
            }
            found = true;
            for (usize n = 0; n < g.count; ++n)
            {
                i32 value;
                if (!usb::hid::read_field(bytes, g.field, value))
                {
                    return;
                }
                g.field.bit += g.field.bits;
                if (!value)
                {
                    continue;
                }
                if (g.array && (g.usage >> 16) == 7 && value <= 3)
                {
                    return;
                }
                const auto offset =
                    g.array ? static_cast<u32>(value) - static_cast<u32>(g.field.minimum) : static_cast<u32>(n);
                if (offset > 65535 - (g.usage & 65535))
                {
                    return;
                }
                if (auto code = key_code(g.usage + offset))
                {
                    next[code] = true;
                }
            }
        }
        if (!found)
        {
            return;
        }
        usize count = 0;
        for (usize i = 0; i < 256; ++i)
        {
            count += next[i] || (pressed_[i] && pressed_[i] != id);
        }
        if (count > 60)
        {
            return;
        }
        const auto before = queue_.count;
        // A letter in the same report must see the new modifiers.
        auto emit = [&](u16 i)
        {
            if (pressed_[i] == id && !next[i])
            {
                key(i, false);
                pressed_[i] = 0;
            }
            if (!pressed_[i] && next[i])
            {
                key(i, true);
                pressed_[i] = id;
            }
        };
        for (auto code : modifier_keys)
        {
            emit(code);
        }
        for (u16 i = 0; i < 256; ++i)
        {
            emit(i);
        }
        if (before != queue_.count)
        {
            queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
        }
    }

    void keyboard_report(const u8* report, usize length)
    {
        if (keyboard_.count)
        {
            return key_fields({report, length});
        }
        if (length < 8)
        {
            return;
        }
        bool changed = false;
        const u8 modifiers = report[0];
        for (u8 bit = 0; bit < 8; ++bit)
        {
            if ((modifiers ^ modifiers_) & (1u << bit))
            {
                key(modifier_keys[bit], (modifiers >> bit) & 1);
                changed = true;
            }
        }
        modifiers_ = modifiers;
        if (report[2] == 1)
        {
            return; // Rollover error: keep the previous state.
        }
        auto contains = [](const u8* keys, u8 usage)
        {
            for (usize i = 0; i < 6; ++i)
            {
                if (keys[i] == usage)
                {
                    return true;
                }
            }
            return false;
        };
        for (usize i = 0; i < 6; ++i)
        {
            const u8 old = keys_[i];
            if (old && !contains(report + 2, old) && old < sizeof(usage_keys) && usage_keys[old])
            {
                key(usage_keys[old], false);
                changed = true;
            }
        }
        for (usize i = 0; i < 6; ++i)
        {
            const u8 now = report[2 + i];
            if (now && !contains(keys_, now) && now < sizeof(usage_keys) && usage_keys[now])
            {
                key(usage_keys[now], true);
                changed = true;
            }
        }
        for (usize i = 0; i < 6; ++i)
        {
            keys_[i] = report[2 + i];
        }
        if (changed)
        {
            queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
        }
    }

    void mouse_report(const u8* report, usize length)
    {
        if (layout_.relative)
        {
            std::span<const u8> bytes{report, length};
            if (layout_.id)
            {
                if (bytes.empty() || bytes[0] != layout_.id)
                {
                    return;
                }
                bytes = bytes.subspan(1);
            }
            i32 x, y, wheel = 0;
            if (bytes.size() < layout_.length || !usb::hid::read_field(bytes, layout_.x, x)
                || !usb::hid::read_field(bytes, layout_.y, y))
            {
                return;
            }
            for (u8 bit = 0; bit < usb::hid::max_buttons; ++bit)
            {
                i32 b;
                if (usb::hid::read_field(bytes, layout_.buttons[bit], b) && bool(buttons_ & (1 << bit)) != bool(b))
                {
                    key(OK_INPUT_BTN_LEFT + bit, b);
                    buttons_ ^= 1 << bit;
                }
            }
            if (x)
            {
                queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_X, x});
            }
            if (y)
            {
                queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_Y, y});
            }
            if (usb::hid::read_field(bytes, layout_.wheel, wheel) && wheel)
            {
                queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_WHEEL, wheel});
            }
            queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
            return;
        }
        if (length < 3)
        {
            return;
        }
        const u8 buttons = report[0] & 7;
        constexpr u16 codes[3]{OK_INPUT_BTN_LEFT, OK_INPUT_BTN_RIGHT, OK_INPUT_BTN_MIDDLE};
        for (u8 bit = 0; bit < 3; ++bit)
        {
            if ((buttons ^ buttons_) & (1u << bit))
            {
                key(codes[bit], (buttons >> bit) & 1);
            }
        }
        buttons_ = buttons;
        const auto dx = static_cast<i8>(report[1]), dy = static_cast<i8>(report[2]);
        if (dx)
        {
            queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_X, dx});
        }
        if (dy)
        {
            queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_Y, dy});
        }
        if (length >= 4 && report[3])
        {
            queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_WHEEL, static_cast<i8>(report[3])});
        }
        queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }

    // A 64-bit division is a compiler library call on 32-bit profiles, and
    // the kernel exports none; this one needs shifts by one only.
    static constexpr u64 quotient(u64 value, u64 divisor)
    {
        u64 result = 0, rest = 0;
        for (u32 bit = 0; bit < 64; ++bit)
        {
            rest = (rest << 1) | (value >> 63);
            value <<= 1;
            result <<= 1;
            if (rest >= divisor)
            {
                rest -= divisor;
                result |= 1;
            }
        }
        return result;
    }

    static_assert(quotient(0xffffffffull * 32767 + 0x7fffffff, 0xffffffff) == 32767);
    static_assert(quotient(1000001, 1000) == 1000 && quotient(999, 1000) == 0 && quotient(~0ull, 1) == ~0ull);

    static i32 scale(i32 value, const usb::hid::Field& field, display::InputAxis axis)
    {
        if (field.minimum == axis.minimum && field.maximum == axis.maximum)
        {
            return value;
        }
        const u64 width = i64{field.maximum} - field.minimum;
        const u64 offset = i64{value} - field.minimum;
        const u64 range = i64{axis.maximum} - axis.minimum;
        return static_cast<i32>(axis.minimum + static_cast<i64>(quotient(offset * range + width / 2, width)));
    }

    void tablet_report(std::span<const u8> report)
    {
        if (layout_.id)
        {
            if (report.empty() || report[0] != layout_.id)
            {
                return;
            }
            report = report.subspan(1);
        }
        i32 raw_x = 0, raw_y = 0;
        const bool has_x = usb::hid::read_field(report, layout_.x, raw_x);
        const bool has_y = usb::hid::read_field(report, layout_.y, raw_y);
        // A null axis has no fallback until this tablet has a position.
        if (!positioned_ && (!has_x || !has_y))
        {
            return;
        }
        const i32 x = has_x ? raw_x : x_;
        const i32 y = has_y ? raw_y : y_;
        i32 value = 0;
        u8 buttons = buttons_;
        for (u8 bit = 0; bit < usb::hid::max_buttons; ++bit)
        {
            if (usb::hid::read_field(report, layout_.buttons[bit], value))
            {
                const u8 mask = static_cast<u8>(1u << bit);
                buttons = static_cast<u8>(value ? buttons | mask : buttons & ~mask);
            }
        }
        const i32 wheel = usb::hid::read_field(report, layout_.wheel, value) ? value : 0;
        if (positioned_ && x == x_ && y == y_ && buttons == buttons_ && !wheel)
        {
            return;
        }
        // Always both axes: the reader may have lost one, or moved the pointer
        // with another device, and a button acts where this tablet is.
        x_ = x;
        y_ = y;
        positioned_ = true;
        queue_.push({OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, scale(x, layout_.x, axes_[0])});
        queue_.push({OK_INPUT_TYPE_ABS, OK_INPUT_ABS_Y, scale(y, layout_.y, axes_[1])});
        constexpr u16
            codes[usb::hid::max_buttons]{OK_INPUT_BTN_LEFT, OK_INPUT_BTN_RIGHT, OK_INPUT_BTN_MIDDLE, 0x113, 0x114};
        for (u8 bit = 0; bit < usb::hid::max_buttons; ++bit)
        {
            if ((buttons ^ buttons_) & (1u << bit))
            {
                key(codes[bit], (buttons >> bit) & 1);
            }
        }
        buttons_ = buttons;
        if (wheel)
        {
            queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_WHEEL, wheel});
        }
        queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }

    usb::Host* host_{nullptr};
    usize index_{0};
    u64 generation_{0}, reset_after_{0};
    u8 port_{0}, returning_{0};
    bool stopped_{};
    bool loss_pending_{false}, draining_{false};
    u32 losses_{0}, drained_{0}, quiet_{0}; // quiet_ counts polls.
    u64 quiet_since_{0};
    bool down_[OK_INPUT_BTN_LEFT + usb::hid::max_buttons]{};
    display::InputAxis axes_[2]{{0, 32767, 0}, {0, 32767, 0}};
    Kind kind_{Kind::keyboard};
    usb::hid::PointerReport layout_{};
    usb::hid::Keyboard keyboard_{};
    i32 x_{0}, y_{0};
    bool positioned_{false};
    u16 pressed_[256]{};
    u8 modifiers_{0}, buttons_{0};
    u8 keys_[6]{};
    Queue queue_{};
};

constexpr usize kinds = std::size(usb::input_devices);
HidDevice<display::InputDevice> devices[kinds]; // Indexed by Kind: the first device of each.

class Hid final : public usb::ClassDriver
{
    struct Candidate
    {
        u8 port{};
        Kind kind{};
    };

public:
    Status bind(usb::Host& host, usize available_inputs) override
    {
        if (host_ || stopped_)
        {
            return Status::busy("usb-hid is already bound");
        }
        host_ = &host;
        Candidate boot[usb::max_devices]{};
        enum class Priority
        {
            spare,
            pending,
            attached
        };
        Priority priority[kinds]{};
        auto rank = [&]
        {
            usize attached = 0;
            for (usize slot = 0; slot < kinds; ++slot)
            {
                priority[slot] = devices[slot].attached() ? Priority::attached : Priority::spare;
                attached += devices[slot].attached();
            }
            for (usize index = 0; index < usb::max_devices; ++index)
            {
                const auto& candidate = boot[index];
                auto& level = priority[static_cast<usize>(candidate.kind)];
                // A live, processed generation with no attachment is unsupported.
                if (candidate.port && level == Priority::spare && (!host.device(index) || !seen_[index])
                    && host.connected_port(candidate.port))
                {
                    level = Priority::pending;
                }
            }
            return attached;
        };

        // Setup can free an earlier place, even for a duplicate we passed over.
        while (rank() < available_inputs)
        {
            usize index = 0;
            for (; index < usb::max_devices; ++index)
            {
                if (!boot[index].port && discover(index, &boot[index]))
                {
                    break;
                }
            }
            if (index == usb::max_devices)
            {
                break;
            }
            const auto start = arch::monotonic_nanoseconds();
            if (!start)
            {
                return start.status();
            }
            os::drivers::detail::PollLimit limit{start.value()};
            while (step_ != Step::idle)
            {
                service();
                if (step_ == Step::idle)
                {
                    break;
                }
                auto now = arch::monotonic_nanoseconds();
                if (!now || limit.expired(now.value()) || now.value() - start.value() >= 5'000'000'000)
                {
                    // The host can still hold bytes_ until it resets.
                    return Status::io_error("USB HID setup timed out");
                }
            }
        }
        for (auto level : {Priority::attached, Priority::pending, Priority::spare})
        {
            for (usize slot = 0; slot < kinds && available_inputs; ++slot)
            {
                if (priority[slot] != level)
                {
                    continue;
                }
                auto& device = devices[slot];
                device.prepare(static_cast<Kind>(slot));
                if (auto status = native_module_publish_device(
                        *context_,
                        ModuleDeviceClass::input,
                        usb::input_devices[slot],
                        display::input_interface,
                        static_cast<display::InputDevice*>(&device)
                    );
                    !status)
                {
                    for (usize i = 0; i < kinds; ++i)
                    {
                        if (!published_[i])
                        {
                            continue;
                        }
                        auto removed = native_module_withdraw_device(*context_, usb::input_devices[i]);
                        if (removed)
                        {
                            published_[i] = false;
                        }
                        else
                        {
                            status = removed;
                        }
                    }
                    return status;
                }
                published_[slot] = true;
                --available_inputs;
            }
        }
        bound_ = true;
        return Status::success();
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
        if (phase == ModuleShutdownPhase::stop)
        {
            if (!stopped_)
            {
                stopped_ = true;
                for (auto& device : devices)
                {
                    device.stop();
                }
            }
            return {};
        }
        // The class module can be loaded on a board without a host.
        if (!context_ || stopped_ || bound_ != (host_ != nullptr))
        {
            return Status::unsupported("USB HID bind did not complete");
        }
        for (usize i = 0; i < kinds; ++i)
        {
            if (!devices[i].matches(published_[i] ? host_ : nullptr))
            {
                return Status::unsupported("USB HID host changed");
            }
        }
        return phase == ModuleShutdownPhase::capability || phase == ModuleShutdownPhase::preflight
                   ? Status{}
                   : Status::unsupported();
    }

    u64 generation() const
    {
        return host_ ? host_->generation() : 0;
    }

    void service()
    {
        const auto status = host_->service();
        for (auto& device : devices)
        {
            device.check_connection();
        }
        if (status.code() == StatusCode::would_block)
        {
            return;
        }
        if (step_ != Step::idle)
        {
            advance(status);
            return;
        }
        // A node goes back to the device that an input reset took from it.
        // Its port can hold another kind of device by now, which gets no priority.
        for (usize index = 0; index < usb::max_devices; ++index)
        {
            const auto* info = host_->device(index);
            const auto slot = info ? slot_of(*info) : kinds;
            if (slot < kinds && info->port == devices[slot].returning() && discover(index))
            {
                return;
            }
        }
        for (usize index = 0; index < usb::max_devices; ++index)
        {
            if (discover(index))
            {
                break;
            }
        }
    }

    Status unload()
    {
        if (auto status = shutdown(ModuleShutdownPhase::stop); !status)
        {
            return status;
        }
        for (usize i = 0; i < kinds; ++i)
        {
            if (published_[i])
            {
                if (auto s = native_module_withdraw_device(*context_, usb::input_devices[i]); !s)
                {
                    return s;
                }
                published_[i] = false;
            }
        }
        return native_module_withdraw_device(*context_, usb::hid_device);
    }

    usb::Host* host() const
    {
        return host_;
    }

    NativeModuleContext* context_{nullptr};

private:
    enum class Step : u8
    {
        idle,
        protocol,
        descriptor,
        set_idle,
        interrupt
    };

    // The node a device can serve, or `kinds`.
    static usize slot_of(const usb::DeviceInfo& info)
    {
        if (info.interface_class != 3 || !info.endpoint)
        {
            return kinds;
        }
        if (info.interface_subclass == 1)
        {
            return info.interface_protocol == 1   ? static_cast<usize>(Kind::keyboard)
                   : info.interface_protocol == 2 ? static_cast<usize>(Kind::mouse)
                                                  : kinds;
        }
        return info.report_descriptor_length && info.report_descriptor_length <= sizeof(bytes_)
                   ? static_cast<usize>(Kind::tablet)
                   : kinds;
    }

    bool discover(usize index, Candidate* boot = nullptr)
    {
        const auto* info = host_->device(index);
        if (standby_[index] && info && info->generation == seen_[index])
        {
            const usize pending = static_cast<usize>(pending_[index]);
            if (devices[pending].attached() || (bound_ && !published_[pending]))
            {
                return false;
            }
            seen_[index] = 0;
        }
        standby_[index] = false;
        const auto slot = info && info->generation != seen_[index] ? slot_of(*info) : kinds;
        if (slot == kinds
            || (info->interface_subclass == 1 && (devices[slot].attached() || (!boot && !published_[slot]))))
        {
            return false;
        }
        // A duplicate waits while the node's own device is being reset.
        if (const auto port = devices[slot].returning(); port != info->port && host_->returning(port))
        {
            return false;
        }
        // Leave duplicates eligible for takeover when their node is free.
        seen_[index] = info->generation;
        index_ = index;
        kind_ = static_cast<Kind>(slot);
        if (boot)
        {
            *boot = {info->port, kind_};
        }
        layout_ = {};
        keyboard_ = {};
        if (info->report_descriptor_length && info->report_descriptor_length <= sizeof(bytes_))
        {
            submit(
                Step::descriptor,
                host_->control(
                    index,
                    {0x81, 6, 0x2200, info->interface_number},
                    {bytes_, info->report_descriptor_length}
                )
            );
        }
        else
        {
            submit(Step::protocol, host_->control(index, {0x21, 0x0b, 0, info->interface_number}, {}));
        }
        return true;
    }

    void submit(Step step, Status status)
    {
        if (!status)
        {
            if (status.code() == StatusCode::busy)
            {
                seen_[index_] = 0;
            }
            else
            {
                host_->discard(index_);
            }
            step_ = Step::idle;
            return;
        }
        step_ = step;
    }

    void advance(Status status)
    {
        const auto step = step_;
        step_ = Step::idle;
        const auto* info = host_->device(index_);
        if (!info || info->generation != seen_[index_])
        {
            return;
        }
        if (step == Step::descriptor && status)
        {
            const std::span<const u8> desc{bytes_, info->report_descriptor_length};
            if (usb::hid::parse_pointer(desc, layout_, &keyboard_, true) && keyboard_.count)
            {
                kind_ = Kind::keyboard;
            }
            else if (layout_.relative)
            {
                kind_ = Kind::mouse;
            }
            else if (usb::hid::parse_pointer(desc, layout_))
            {
                kind_ = Kind::tablet;
            }
            else if (info->interface_subclass == 1)
            {
                keyboard_ = {};
                submit(Step::protocol, host_->control(index_, {0x21, 0x0b, 0, info->interface_number}, {}));
                return;
            }
            else
            {
                return;
            }
            const auto slot = static_cast<usize>(kind_);
            if (devices[slot].attached() || (bound_ && !published_[slot]))
            {
                pending_[index_] = kind_;
                standby_[index_] = true;
                return;
            }
        }
        auto& device = devices[static_cast<usize>(kind_)];
        if (device.stale(*info))
        {
            host_->discard(index_, usb::Host::DiscardReason::stale_input);
            return;
        }
        // SET_IDLE is optional. A timed-out EP0 has already been retired.
        if (!status && step != Step::set_idle)
        {
            host_->discard(index_);
            return;
        }
        if (step == Step::interrupt)
        {
            device.attach(*host_, index_, layout_, keyboard_);
            return;
        }
        if (step != Step::set_idle && kind_ != Kind::mouse)
        {
            submit(Step::set_idle, host_->control(index_, {0x21, 0x0a, 0, info->interface_number}, {}));
        }
        else
        {
            submit(Step::interrupt, host_->start_interrupt(index_));
        }
    }

    Step step_{Step::idle};
    Kind kind_{Kind::keyboard};
    usize index_{0};
    u8 bytes_[1024]{};
    Kind pending_[usb::max_devices]{};
    bool standby_[usb::max_devices]{};
    usb::hid::PointerReport layout_{};
    usb::hid::Keyboard keyboard_{};
    usb::Host* host_{nullptr};
    u64 seen_[usb::max_devices]{};
    bool stopped_{}, bound_{};
    bool published_[kinds]{};
};

Hid hid;

u64 host_generation()
{
    return hid.generation();
}

usb::Host& service_host()
{
    return *hid.host();
}

void service()
{
    hid.service();
}

NativeModuleContext module_context{};

Status shutdown(ModuleShutdownPhase phase)
{
    return hid.shutdown(phase);
}

Status init(NativeModuleContext& context)
{
    return os::drivers::DriverModule<shutdown>::load(
        context,
        [&]() -> Status
        {
            module_context = context;
            hid.context_ = &module_context;
            return native_module_publish_device(
                context,
                ModuleDeviceClass::generic,
                usb::hid_device,
                usb::class_interface,
                static_cast<usb::ClassDriver*>(&hid)
            );
        }
    );
}

Status unload_hid(NativeModuleContext&)
{
    return hid.unload();
}
} // namespace

OK_NATIVE_MODULE("usb-hid", "1", init, unload_hid);
