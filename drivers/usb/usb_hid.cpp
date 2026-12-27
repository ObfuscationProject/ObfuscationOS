// Native module "usb-hid". The boot glue binds os.usb.class-driver.v5 to
// the xHCI host. Seat nodes persist so polling can find the next device
// even when the last one is gone. Each attachment selects boot protocol
// for keyboards and mice or reads the absolute pointer report layout.

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/uapi/input.h>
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

void service_host();
void acquire_host();
bool leased{};

template <typename Input>
class HidDevice final : public Input
{
public:
    void attach(usb::Host& host, usize index, const usb::hid::PointerReport& layout)
    {
        host_ = &host;
        index_ = index;
        generation_ = host.device(index)->generation;
        port_ = host.device(index)->port;
        returning_ = 0;
        layout_ = layout;
    }

    bool attached() const
    {
        return host_ != nullptr;
    }

    void handover(u64 generation)
    {
        // A standby or half-configured device had no transfers to drain.
        reset_after_ = generation;
        if (host_ && host_->returning(port_))
        {
            returning_ = port_;
        }
    }

    // Port of the device that an input reset took from this node, else 0.
    u8 returning() const
    {
        return returning_;
    }

    bool stale(const usb::DeviceInfo& info) const
    {
        return info.generation <= reset_after_;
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

    Status activate() override
    {
        // All nodes share one event ring and one lease boundary.
        if (!leased)
        {
            acquire_host();
            leased = true;
        }
        acquiring_ = true;
        return Status::success();
    }

    Status deactivate() override
    {
        leased = false;
        return Status::success();
    }

    usize poll(std::span<display::InputRecord> out) override
    {
        if (!acquiring_)
        {
            service_host();
        }
        // Leave room for eight modifier changes, six releases, six presses and SYN.
        constexpr usize max_records = 8 + 6 + 6 + 1;
        u8 report[64];
        for (usize guard = 0; host_ && guard < 16; ++guard)
        {
            if (acquiring_)
            {
                drain({});
            }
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
                break;
            }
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
        }
        if constexpr (requires { this->report_loss(); })
        {
            if (lost_ && !acquiring_)
            {
                // Cancel native grabs before raw releases or replacement input.
                lost_ = false;
                this->report_loss();
                return 0;
            }
        }
        const auto moved = drain(out);
        if (acquiring_)
        {
            // The new holder never saw the discarded coordinates.
            positioned_ = false;
        }
        acquiring_ = lost_ = false;
        return moved;
    }

private:
    usize drain(std::span<display::InputRecord> out)
    {
        usize moved = 0;
        while (queue_.count && (acquiring_ || moved < out.size()))
        {
            const auto record = queue_.records[queue_.head];
            if (!acquiring_)
            {
                out[moved++] = record;
            }
            pending_sync_ = record.type != OK_INPUT_TYPE_SYN;
            if (record.type == OK_INPUT_TYPE_KEY)
            {
                down_[record.code] = record.value != 0;
            }
            queue_.head = (queue_.head + 1) % Queue::capacity;
            --queue_.count;
        }
        return moved;
    }

    void detach()
    {
        lost_ = true;
        handover(host_->generation());
        host_ = nullptr;
        queue_.head = queue_.count = 0;
        // Only release presses already handed to the seat. A second detach
        // can interrupt a partially drained batch of releases.
        for (u16 code = 0; code < std::size(down_); ++code)
        {
            if (down_[code])
            {
                key(code, false);
            }
        }
        // report_loss() drops what the seat has queued. Its reader skips events
        // up to the next SYN, which must not be the replacement's first.
        if constexpr (requires { this->report_loss(); })
        {
            pending_sync_ = true;
        }
        if (queue_.count || pending_sync_)
        {
            queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
        }
        modifiers_ = buttons_ = 0;
        for (auto& usage : keys_)
        {
            usage = 0;
        }
        positioned_ = false;
        layout_ = {};
    }

    void key(u16 code, bool pressed)
    {
        queue_.push({OK_INPUT_TYPE_KEY, code, pressed ? 1 : 0});
    }

    void keyboard_report(const u8* report, usize length)
    {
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

    static i32 scale(i32 value, const usb::hid::Field& field, display::InputAxis axis)
    {
        if (field.minimum == axis.minimum && field.maximum == axis.maximum)
        {
            return value;
        }
        const u64 width = i64{field.maximum} - field.minimum;
        const u64 offset = i64{value} - field.minimum;
        const u64 range = i64{axis.maximum} - axis.minimum;
        return static_cast<i32>(axis.minimum + static_cast<i64>((offset * range + width / 2) / width));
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
        bool changed = false;
        i32 value = 0;
        if (usb::hid::read_field(report, layout_.x, value) && (!positioned_ || value != x_))
        {
            x_ = value;
            queue_.push({OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, scale(value, layout_.x, axes_[0])});
            changed = true;
        }
        if (usb::hid::read_field(report, layout_.y, value) && (!positioned_ || value != y_))
        {
            y_ = value;
            queue_.push({OK_INPUT_TYPE_ABS, OK_INPUT_ABS_Y, scale(value, layout_.y, axes_[1])});
            changed = true;
        }
        positioned_ = positioned_ || changed;
        constexpr u16
            codes[usb::hid::max_buttons]{OK_INPUT_BTN_LEFT, OK_INPUT_BTN_RIGHT, OK_INPUT_BTN_MIDDLE, 0x113, 0x114};
        for (u8 bit = 0; bit < usb::hid::max_buttons; ++bit)
        {
            if (!usb::hid::read_field(report, layout_.buttons[bit], value))
            {
                continue;
            }
            const u8 mask = static_cast<u8>(1u << bit);
            if ((value != 0) == ((buttons_ & mask) != 0))
            {
                continue;
            }
            buttons_ ^= mask;
            key(codes[bit], value != 0);
            changed = true;
        }
        if (usb::hid::read_field(report, layout_.wheel, value) && value)
        {
            queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_WHEEL, value});
            changed = true;
        }
        if (changed)
        {
            queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
        }
    }

    usb::Host* host_{nullptr};
    usize index_{0};
    u64 generation_{0}, reset_after_{0};
    u8 port_{0}, returning_{0};
    bool acquiring_{false}, lost_{false}, pending_sync_{false};
    bool down_[OK_INPUT_BTN_LEFT + usb::hid::max_buttons]{};
    display::InputAxis axes_[2]{{0, 32767, 0}, {0, 32767, 0}};
    Kind kind_{Kind::keyboard};
    usb::hid::PointerReport layout_{};
    i32 x_{0}, y_{0};
    bool positioned_{false};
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
        if (host_)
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
            while (step_ != Step::idle)
            {
                service();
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
                    return status;
                }
                published_[slot] = true;
                --available_inputs;
            }
        }
        return Status::success();
    }

    void acquire()
    {
        host_->acquire_input();
        const auto generation = host_->generation();
        for (auto& device : devices)
        {
            device.handover(generation);
        }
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
        for (const auto& device : devices)
        {
            for (usize index = 0; device.returning() && index < usb::max_devices; ++index)
            {
                const auto* info = host_->device(index);
                if (info && info->port == device.returning() && discover(index))
                {
                    return;
                }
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

    bool discover(usize index, Candidate* boot = nullptr)
    {
        const auto* info = host_->device(index);
        if (!info || info->generation == seen_[index] || info->interface_class != 3 || !info->endpoint)
        {
            return false;
        }
        if (info->interface_subclass == 1 && info->interface_protocol == 1)
        {
            kind_ = Kind::keyboard;
        }
        else if (info->interface_subclass == 1 && info->interface_protocol == 2)
        {
            kind_ = Kind::mouse;
        }
        else if (
            info->interface_subclass != 1 && info->report_descriptor_length
            && info->report_descriptor_length <= sizeof(bytes_)
        )
        {
            kind_ = Kind::tablet;
        }
        else
        {
            return false;
        }
        const auto slot = static_cast<usize>(kind_);
        if (devices[slot].attached() || (!boot && !published_[slot]))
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
        if (boot)
        {
            *boot = {info->port, kind_};
        }
        layout_ = {};
        if (kind_ == Kind::tablet)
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
            device.attach(*host_, index_, layout_);
            return;
        }
        if (step == Step::descriptor && !usb::hid::parse_pointer({bytes_, info->report_descriptor_length}, layout_))
        {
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
    u8 bytes_[256]{};
    usb::hid::PointerReport layout_{};
    usb::Host* host_{nullptr};
    u64 seen_[usb::max_devices]{};
    bool published_[kinds]{};
};

Hid hid;

void acquire_host()
{
    hid.acquire();
}

void service_host()
{
    hid.service();
}

NativeModuleContext module_context{};

Status init(NativeModuleContext& context)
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
} // namespace

OK_NATIVE_MODULE("usb-hid", "1", init, nullptr);
