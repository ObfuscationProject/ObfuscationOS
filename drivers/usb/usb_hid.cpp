// Native module "usb-hid": the USB HID boot keyboard, boot mouse and absolute
// pointer class driver. It publishes "usb-hid" (os.usb.class-driver.v1, drivers/usb/usb.hpp);
// the boot glue binds it to the xhci module's host. On bind it switches each
// boot keyboard and mouse interface to the boot protocol, starts its
// interrupt IN transfers and publishes "usb-keyboard0" and "usb-mouse0" with
// the kernel's input interface. Reports become evdev events: keyboard usages
// through the HID usage table (press/release by comparing reports), mouse
// reports as REL_X, REL_Y, REL_WHEEL and the three buttons. A non-boot HID
// interface whose report descriptor (hid_report.hpp) describes absolute X and
// Y (QEMU's usb-tablet) becomes "usb-tablet0": ABS_X and ABS_Y with the
// descriptor's logical ranges, REL_WHEEL and up to five buttons.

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
    static constexpr usize capacity = 128; // Eight reports of a tablet at most 9 records each fit.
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

class HidDevice final : public display::InputDevice
{
public:
    void attach(usb::Host& host, usize index, Kind kind, const usb::hid::PointerReport& layout)
    {
        host_ = &host;
        index_ = index;
        kind_ = kind;
        layout_ = layout;
    }

    bool matches(const usb::Host* host) const
    {
        return host_ == host && (!host_ || host_->device(index_));
    }

    void stop()
    {
        host_ = nullptr;
    }

    u32 capabilities() const override
    {
        u32 types = (1u << OK_INPUT_TYPE_SYN) | (1u << OK_INPUT_TYPE_KEY);
        if (kind_ == Kind::mouse || (kind_ == Kind::tablet && layout_.wheel.bits))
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
        const auto& field = code == OK_INPUT_ABS_X ? layout_.x : layout_.y;
        return display::InputAxis{field.minimum, field.maximum, 0};
    }

    usize poll(std::span<display::InputSample> out) override
    {
        if (!host_)
        {
            return 0;
        }
        // Pull every completed report, then hand out as many records as fit.
        u8 report[64];
        for (usize guard = 0; guard < 16; ++guard)
        {
            auto got = host_->interrupt(index_, report);
            if (!got || !got.value())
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
        usize moved = 0;
        while (moved < out.size() && queue_.count)
        {
            out[moved++] = {queue_.records[queue_.head], display::InputOrigin::poll};
            queue_.head = (queue_.head + 1) % Queue::capacity;
            --queue_.count;
        }
        return moved;
    }

private:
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
            queue_.push({OK_INPUT_TYPE_ABS, OK_INPUT_ABS_X, x_ = value});
            changed = true;
        }
        if (usb::hid::read_field(report, layout_.y, value) && (!positioned_ || value != y_))
        {
            queue_.push({OK_INPUT_TYPE_ABS, OK_INPUT_ABS_Y, y_ = value});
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
    Kind kind_{Kind::keyboard};
    usb::hid::PointerReport layout_{};
    i32 x_{0}, y_{0};
    bool positioned_{false};
    u8 modifiers_{0}, buttons_{0};
    u8 keys_[6]{};
    Queue queue_{};
};

constexpr usize kinds = 3;
HidDevice devices[kinds]; // Indexed by Kind: the first device of each.
constexpr std::string_view device_names[kinds]{"usb-keyboard0", "usb-mouse0", "usb-tablet0"};

class Hid final : public usb::ClassDriver
{
public:
    Status bind(usb::Host& host) override
    {
        if (host_ || stopped_)
        {
            return Status::busy("usb-hid is already bound");
        }
        host_ = &host;
        for (usize index = 0; index < host.device_count(); ++index)
        {
            const auto* info = host.device(index);
            if (!info || info->interface_class != 3 || !info->endpoint)
            {
                continue;
            }
            Kind kind;
            usb::hid::PointerReport layout{};
            if (info->interface_subclass == 1 && info->interface_protocol == 1)
            {
                kind = Kind::keyboard;
            }
            else if (info->interface_subclass == 1 && info->interface_protocol == 2)
            {
                kind = Kind::mouse;
            }
            else if (info->interface_subclass != 1 && absolute_pointer(host, index, *info, layout))
            {
                kind = Kind::tablet;
            }
            else
            {
                continue;
            }
            const auto slot = static_cast<usize>(kind);
            if (have_[slot])
            {
                continue;
            }
            std::span<u8> none{};
            // SET_PROTOCOL(boot) for boot interfaces; SET_IDLE(0), reports only on
            // a change, for everything but the mouse.
            if (kind != Kind::tablet)
            {
                if (auto status = host.control(index, {0x21, 0x0b, 0, info->interface_number}, none); !status)
                {
                    return status;
                }
            }
            if (kind != Kind::mouse)
            {
                static_cast<void>(host.control(index, {0x21, 0x0a, 0, info->interface_number}, none));
            }
            if (auto status = host.start_interrupt(index); !status)
            {
                return status;
            }
            devices[slot].attach(host, index, kind, layout);
            if (auto status = native_module_publish_device(
                    *context_,
                    ModuleDeviceClass::input,
                    device_names[slot],
                    display::input_interface,
                    static_cast<display::InputDevice*>(&devices[slot])
                );
                !status)
            {
                return status;
            }
            have_[slot] = true;
        }
        bound_ = true;
        return Status::success();
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
        // The class module can be loaded on a board without a host.
        if (!context_ || stopped_ || bound_ != (host_ != nullptr))
        {
            return Status::unsupported("USB HID bind did not complete");
        }
        for (usize i = 0; i < kinds; ++i)
        {
            if (!devices[i].matches(have_[i] ? host_ : nullptr))
            {
                return Status::unsupported("USB HID host changed");
            }
        }
        switch (phase)
        {
            case ModuleShutdownPhase::capability:
            case ModuleShutdownPhase::preflight:
                return {};
            case ModuleShutdownPhase::stop:
                stopped_ = true;
                for (auto& device : devices)
                {
                    device.stop();
                }
                return {};
        }
        return Status::unsupported();
    }

    NativeModuleContext* context_{nullptr};

private:
    // Reads the interface's report descriptor. A device that refuses it or
    // describes no absolute pointer is left alone.
    static bool absolute_pointer(
        usb::Host& host,
        usize index,
        const usb::DeviceInfo& info,
        usb::hid::PointerReport& layout
    )
    {
        u8 bytes[256]; // The host's control buffer size.
        if (!info.report_descriptor_length || info.report_descriptor_length > sizeof(bytes))
        {
            return false;
        }
        const std::span<u8> descriptor{bytes, info.report_descriptor_length};
        if (!host.control(index, {0x81, 6, 0x2200, info.interface_number}, descriptor))
        {
            return false;
        }
        return usb::hid::parse_pointer(descriptor, layout);
    }

    usb::Host* host_{};
    bool stopped_{}, bound_{};
    bool have_[kinds]{};
};

Hid hid;
NativeModuleContext module_context{};

Status shutdown(ModuleShutdownPhase phase)
{
    return hid.shutdown(phase);
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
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
