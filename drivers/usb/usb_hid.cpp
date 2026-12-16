// Native module "usb-hid": the USB HID boot keyboard and boot mouse class
// driver. It publishes "usb-hid" (os.usb.class-driver.v1, drivers/usb/usb.hpp);
// the boot glue binds it to the xhci module's host. On bind it switches each
// boot keyboard and mouse interface to the boot protocol, starts its
// interrupt IN transfers and publishes "usb-keyboard0" and "usb-mouse0" with
// the kernel's input interface. Reports become evdev events: keyboard usages
// through the HID usage table (press/release by comparing reports), mouse
// reports as REL_X, REL_Y, REL_WHEEL and the three buttons.

#include "usb.hpp"

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/uapi/input.h>

namespace
{
using namespace ok;
namespace usb = os::drivers::usb;

// HID keyboard usages 0x00..0x52 to evdev key codes (0: none).
constexpr u8 usage_keys[0x53] = {
    0,  0,  0,  0,  30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, // 0x00
    50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44, 2,  3,  // 0x10
    4,  5,  6,  7,  8,  9,  10, 11, 28, 1,  14, 15, 57, 12, 13, 26, // 0x20
    27, 43, 43, 39, 40, 41, 51, 52, 53, 58, 59, 60, 61, 62, 63, 64, // 0x30
    65, 66, 67, 68, 87, 88, 99, 70, 119, 110, 102, 104, 111, 107, 109, 106, // 0x40
    105, 108, 103,                                                  // 0x50
};
// Modifier bits 0..7 of a boot report.
constexpr u16 modifier_keys[8] = {29, 42, 56, 125, 97, 54, 100, 126};

struct Queue
{
    static constexpr usize capacity = 64;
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

class HidDevice final : public display::InputDevice
{
  public:
    void attach(usb::Host &host, usize index, bool mouse)
    {
        host_ = &host;
        index_ = index;
        mouse_ = mouse;
    }
    u32 capabilities() const override
    {
        return (1u << OK_INPUT_TYPE_SYN) | (1u << OK_INPUT_TYPE_KEY) | (mouse_ ? 1u << OK_INPUT_TYPE_REL : 0u);
    }
    usize poll(std::span<display::InputRecord> out) override
    {
        if (!host_) return 0;
        // Pull every completed report, then hand out as many records as fit.
        u8 report[64];
        for (usize guard = 0; guard < 16; ++guard)
        {
            auto got = host_->interrupt(index_, report);
            if (!got || !got.value()) break;
            mouse_ ? mouse_report(report, got.value()) : keyboard_report(report, got.value());
        }
        usize moved = 0;
        while (moved < out.size() && queue_.count)
        {
            out[moved++] = queue_.records[queue_.head];
            queue_.head = (queue_.head + 1) % Queue::capacity;
            --queue_.count;
        }
        return moved;
    }

  private:
    void key(u16 code, bool pressed) { queue_.push({OK_INPUT_TYPE_KEY, code, pressed ? 1 : 0}); }
    void keyboard_report(const u8 *report, usize length)
    {
        if (length < 8) return;
        bool changed = false;
        const u8 modifiers = report[0];
        for (u8 bit = 0; bit < 8; ++bit)
            if ((modifiers ^ modifiers_) & (1u << bit))
            {
                key(modifier_keys[bit], (modifiers >> bit) & 1);
                changed = true;
            }
        modifiers_ = modifiers;
        if (report[2] == 1) return; // Rollover error: keep the previous state.
        auto contains = [](const u8 *keys, u8 usage) {
            for (usize i = 0; i < 6; ++i)
                if (keys[i] == usage) return true;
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
        for (usize i = 0; i < 6; ++i) keys_[i] = report[2 + i];
        if (changed) queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }
    void mouse_report(const u8 *report, usize length)
    {
        if (length < 3) return;
        const u8 buttons = report[0] & 7;
        constexpr u16 codes[3]{OK_INPUT_BTN_LEFT, OK_INPUT_BTN_RIGHT, OK_INPUT_BTN_MIDDLE};
        for (u8 bit = 0; bit < 3; ++bit)
            if ((buttons ^ buttons_) & (1u << bit)) key(codes[bit], (buttons >> bit) & 1);
        buttons_ = buttons;
        const auto dx = static_cast<i8>(report[1]), dy = static_cast<i8>(report[2]);
        if (dx) queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_X, dx});
        if (dy) queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_Y, dy});
        if (length >= 4 && report[3]) queue_.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_WHEEL, static_cast<i8>(report[3])});
        queue_.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }

    usb::Host *host_{nullptr};
    usize index_{0};
    bool mouse_{false};
    u8 modifiers_{0}, buttons_{0};
    u8 keys_[6]{};
    Queue queue_{};
};

HidDevice keyboard;
HidDevice mouse;
constexpr std::string_view keyboard_name{"usb-keyboard0"};
constexpr std::string_view mouse_name{"usb-mouse0"};

class Hid final : public usb::ClassDriver
{
  public:
    Status bind(usb::Host &host) override
    {
        if (bound_) return Status::busy("usb-hid is already bound");
        bound_ = true;
        for (usize index = 0; index < host.device_count(); ++index)
        {
            const auto *info = host.device(index);
            if (!info || info->interface_class != 3 || info->interface_subclass != 1 || !info->endpoint) continue;
            const bool is_mouse = info->interface_protocol == 2;
            if (info->interface_protocol != 1 && !is_mouse) continue;
            auto &target = is_mouse ? mouse : keyboard;
            if (is_mouse ? have_mouse_ : have_keyboard_) continue;
            std::span<u8> none{};
            // SET_PROTOCOL(boot) and, for keyboards, SET_IDLE(0) on the interface.
            if (auto status = host.control(index, {0x21, 0x0b, 0, info->interface_number}, none); !status) return status;
            if (!is_mouse) static_cast<void>(host.control(index, {0x21, 0x0a, 0, info->interface_number}, none));
            if (auto status = host.start_interrupt(index); !status) return status;
            target.attach(host, index, is_mouse);
            if (auto status = native_module_publish_device(*context_, ModuleDeviceClass::input,
                                                           is_mouse ? mouse_name : keyboard_name,
                                                           display::input_interface,
                                                           static_cast<display::InputDevice *>(&target));
                !status)
                return status;
            (is_mouse ? have_mouse_ : have_keyboard_) = true;
        }
        return Status::success();
    }
    NativeModuleContext *context_{nullptr};

  private:
    bool bound_{false}, have_keyboard_{false}, have_mouse_{false};
};

Hid hid;
NativeModuleContext module_context{};

Status init(NativeModuleContext &context)
{
    module_context = context;
    hid.context_ = &module_context;
    return native_module_publish_device(context, ModuleDeviceClass::generic, usb::hid_device, usb::class_interface,
                                        static_cast<usb::ClassDriver *>(&hid));
}
} // namespace

OK_NATIVE_MODULE("usb-hid", "1", init, nullptr);
