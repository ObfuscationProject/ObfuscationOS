// Native module "ps2": the i8042 keyboard and mouse as seat0 input devices,
// published as "ps2-keyboard0" and "ps2-mouse0".
//
// On the PC the kernel rescue console reads the same controller. The devices
// therefore take the controller only while a seat lease holder reads input:
// the first activate() asks the kernel to lend it (ok::display::lend_rescue_input)
// and the last deactivate() returns it without disturbing the stream.
// Either shared PC line can drain both ports. Malta owns its configuration
// and polls a three-byte mouse stream.

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/interrupt/platform.hpp>
#include <ok/smp/lock.hpp>
#include <ok/uapi/input.h>
#include "../module_lifecycle.hpp"
#include "loss.hpp"

namespace
{
using namespace ok;

#if defined(__x86_64__) || defined(__i386__)
#if defined(OS_PS2_HOSTED_PORTS)
u8 inb(u16 port);
void outb(u16 port, u8 value);
#else
u8 inb(u16 port)
{
    u8 value = 0;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

void outb(u16 port, u8 value)
{
    asm volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

#endif

u8 status()
{
    return inb(0x64);
}

u8 data()
{
    return inb(0x60);
}

void command(u8 value)
{
    outb(0x64, value);
}

void write_data(u8 value)
{
    outb(0x60, value);
}

#if defined(OS_PS2_HOSTED_PORTS) && defined(TEST_MALTA)
constexpr bool lend_from_kernel = false;
#else
constexpr bool lend_from_kernel = true;
#endif
constexpr bool owns_configuration = !lend_from_kernel;
#elif defined(__mips__)
// Malta's ISA I/O space through the PIIX4 bridge, uncached.
uptr isa(u16 port)
{
    return static_cast<uptr>(static_cast<i32>(0xb8000000u)) + port;
}

u8 status()
{
    return *reinterpret_cast<volatile u8*>(isa(0x64));
}

u8 data()
{
    return *reinterpret_cast<volatile u8*>(isa(0x60));
}

void command(u8 value)
{
    *reinterpret_cast<volatile u8*>(isa(0x64)) = value;
}

void write_data(u8 value)
{
    *reinterpret_cast<volatile u8*>(isa(0x60)) = value;
}

constexpr bool lend_from_kernel = false;
constexpr bool owns_configuration = true;
#else
#define OS_PS2_ABSENT 1
constexpr bool lend_from_kernel = false;
#endif

constexpr u8 output_full = 1, input_full = 2, aux_output = 1u << 5;

// Set 1 E0-prefixed make codes to evdev key codes.
[[maybe_unused]] u16 extended(u8 code)
{
    switch (code)
    {
        case 0x1c:
            return 96; // KEY_KPENTER
        case 0x1d:
            return 97; // KEY_RIGHTCTRL
        case 0x38:
            return 100; // KEY_RIGHTALT
        case 0x47:
            return 102; // KEY_HOME
        case 0x48:
            return 103; // KEY_UP
        case 0x49:
            return 104; // KEY_PAGEUP
        case 0x4b:
            return 105; // KEY_LEFT
        case 0x4d:
            return 106; // KEY_RIGHT
        case 0x4f:
            return 107; // KEY_END
        case 0x50:
            return 108; // KEY_DOWN
        case 0x51:
            return 109; // KEY_PAGEDOWN
        case 0x52:
            return 110; // KEY_INSERT
        case 0x53:
            return 111; // KEY_DELETE
        default:
            return 0;
    }
}

// A small record ring per device.
struct Ring
{
    static constexpr usize capacity = 64;
    display::InputSample records[capacity]{};
    usize head{0}, count{0};
    u32 dropped{0};
    os::drivers::input_detail::Loss loss{};

    void push(display::InputRecord record, display::InputOrigin origin)
    {
        if (count == capacity)
        {
            loss.note(dropped, origin);
            dropped += count;
            head = count = 0;
        }
        records[(head + count++) % capacity] = {record, origin};
    }

    usize pop(std::span<display::InputSample> out)
    {
        usize moved = loss.emit(dropped, out);
        while (moved < out.size() && count)
        {
            out[moved++] = records[head];
            head = (head + 1) % capacity;
            --count;
        }
        return moved;
    }

    void clear()
    {
        head = count = 0;
        loss.clear(dropped);
    }
};

using PumpLock = smp::RankedSpinLock<smp::LockRank::device>;
PumpLock pump_lock;

struct Counts
{
    usize keys{}, pointer{};
};

class Controller
{
public:
    Status probe()
    {
#if defined(OS_PS2_ABSENT)
        return Status::not_found("this board has no i8042");
#else
        if (status() == 0xff)
        {
            return Status::not_found("no i8042 controller");
        }
        if constexpr (owns_configuration)
        {
            // No firmware set the controller up: scan code translation (set 1)
            // as the PC firmware does, both ports clocked, interrupts off.
            if (!write_command(0x20) || !read_byte(original_))
            {
                return Status::io_error("i8042 configuration unavailable");
            }
            restore_pending_ = true;
            if (!configure(static_cast<u8>((original_ | 0x40) & ~0x33)))
            {
                return Status::io_error("i8042 did not take its configuration");
            }
            if (!write_command(0xa8))
            {
                return Status::io_error("i8042 did not enable its auxiliary port");
            }
        }
        ready_ = true;
        return Status::success();
#endif
    }

    Status restore()
    {
        ready_ = false;
#if !defined(OS_PS2_ABSENT)
        if (restore_pending_)
        {
            if (!configure(original_) || !wait_input_clear())
            {
                return Status::io_error("i8042 configuration restore failed");
            }
            restore_pending_ = false;
        }
#endif
        return {};
    }

    bool ready_{};
    bool bound_{};
    usize users_{};
    display::Ps2Framing framing_{3};

    void take(bool mouse)
    {
        if (!users_++)
        {
            if constexpr (lend_from_kernel)
            {
                display::lend_rescue_input(true, framing_);
            }
            keyboard.clear();
            pointer.clear();
            extended_ = false;
#if !defined(OS_PS2_ABSENT)
            packet_index_ = 0;
            buttons_ = 0;
#endif
        }
#if !defined(OS_PS2_ABSENT)
        if (owns_configuration && mouse)
        {
            setup_mouse();
        }
#else
        static_cast<void>(mouse);
#endif
    }

    void give_back()
    {
        if (users_ && !--users_ && lend_from_kernel)
        {
            framing_.leave(packet_index_, extended_);
            display::lend_rescue_input(false, framing_);
            packet_index_ = 0;
            extended_ = false;
        }
    }

    // Moves every pending byte to its device's ring.
    Counts pump_locked([[maybe_unused]] display::InputOrigin origin, [[maybe_unused]] Ring* target = nullptr)
    {
#if !defined(OS_PS2_ABSENT)
        if (!users_)
        {
            return {};
        }
        const auto old_keys = keyboard.count, old_pointer = pointer.count;
        const auto key_loss = keyboard.dropped, pointer_loss = pointer.dropped;
        // A batch from the other port cannot confirm an empty poll.
        for (usize guard = 0; guard < 128 || (target && !target->count); ++guard)
        {
            const auto flags = status();
            if (!(flags & output_full) || flags == 0xff)
            {
                break;
            }
            if (guard == 256)
            {
                // Yield the lock without signalling the end of the pre-lease backlog.
                target->push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0}, origin);
                break;
            }
            const auto byte = data();
            if (flags & aux_output)
            {
                if (!framing_.discard_mouse())
                {
                    mouse_byte(byte, origin);
                }
            }
            else if (!framing_.discard_key(byte))
            {
                keyboard_byte(byte, origin);
            }
        }
        // An overflow discarded everything staged before the last clear.
        return {
            keyboard.count - (key_loss == keyboard.dropped ? old_keys : 0),
            pointer.count - (pointer_loss == pointer.dropped ? old_pointer : 0)
        };
#else
        return {};
#endif
    }

    Ring keyboard{};
    Ring pointer{};

private:
#if !defined(OS_PS2_ABSENT)
    static bool wait_input_clear()
    {
        for (u32 attempt = 0; attempt < 200000; ++attempt)
        {
            if (!(status() & input_full))
            {
                return true;
            }
        }
        return false;
    }

    static bool read_byte(u8& value)
    {
        for (u32 attempt = 0; attempt < 200000; ++attempt)
        {
            if (status() & output_full)
            {
                value = data();
                return true;
            }
        }
        return false;
    }

    static bool write_command(u8 value)
    {
        if (!wait_input_clear())
        {
            return false;
        }
        command(value);
        return true;
    }

    u8 original_{};
    bool restore_pending_{}, awaiting_config_{};

    bool configure(u8 config)
    {
        if (!awaiting_config_ && !write_command(0x60))
        {
            return false;
        }
        awaiting_config_ = true;
        if (!wait_input_clear())
        {
            return false;
        }
        write_data(config);
        awaiting_config_ = false;
        return true;
    }

    // One mouse command through the auxiliary port; the ACK may follow other
    // bytes that were already queued, which are dropped.
    static bool mouse_command(u8 value)
    {
        if (!write_command(0xd4) || !wait_input_clear())
        {
            return false;
        }
        write_data(value);
        for (usize guard = 0; guard < 16; ++guard)
        {
            u8 reply = 0;
            if (!read_byte(reply))
            {
                return false;
            }
            if (reply == 0xfa)
            {
                return true;
            }
        }
        return false;
    }

    void setup_mouse()
    {
        // Defaults (also leaves any IntelliMouse mode), then stream reporting.
        if (mouse_command(0xf6))
        {
            static_cast<void>(mouse_command(0xf4));
        }
        packet_index_ = 0;
        buttons_ = 0;
    }

    void keyboard_byte(u8 byte, display::InputOrigin origin)
    {
        if (byte == 0xe0)
        {
            extended_ = true;
            return;
        }
        if (byte == 0xfa || byte == 0xfe)
        {
            return; // Command replies.
        }
        const bool released = byte & 0x80;
        const auto make = static_cast<u8>(byte & 0x7f);
        const u16 code = extended_ ? extended(make) : make;
        extended_ = false;
        if (!code)
        {
            return;
        }
        keyboard.push({OK_INPUT_TYPE_KEY, code, released ? OK_INPUT_KEY_RELEASED : OK_INPUT_KEY_PRESSED}, origin);
        keyboard.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0}, origin);
    }

    void mouse_byte(u8 byte, display::InputOrigin origin)
    {
        // A packet starts with bit 3 set; anything else resynchronizes.
        if (packet_index_ == 0 && (!(byte & 0x08) || byte == 0xfa || byte == 0xfe))
        {
            return;
        }
        packet_[packet_index_++] = byte;
        if (packet_index_ < framing_.packet_size)
        {
            return;
        }
        packet_index_ = 0;
        const u8 header = packet_[0];
        if (header & 0xc0)
        {
            pointer.loss.note(pointer.dropped, origin);
            pointer.dropped += pointer.count + 1;
            pointer.head = pointer.count = 0;
            return; // Overflow.
        }
        const i32 dx = (header & 0x10) ? static_cast<i32>(packet_[1]) - 256 : packet_[1];
        const i32 dy = (header & 0x20) ? static_cast<i32>(packet_[2]) - 256 : packet_[2];
        if (dx)
        {
            pointer.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_X, dx}, origin);
        }
        if (dy)
        {
            pointer.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_Y, -dy}, origin); // PS/2 counts up; evdev counts down.
        }
        const u8 buttons = header & 7;
        constexpr u16 codes[3]{OK_INPUT_BTN_LEFT, OK_INPUT_BTN_RIGHT, OK_INPUT_BTN_MIDDLE};
        for (u8 bit = 0; bit < 3; ++bit)
        {
            if ((buttons ^ buttons_) & (1u << bit))
            {
                pointer.push({OK_INPUT_TYPE_KEY, codes[bit], (buttons >> bit) & 1 ? 1 : 0}, origin);
            }
        }
        buttons_ = buttons;
        pointer.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0}, origin);
    }

    u8 packet_[4]{};
    u8 buttons_{0};
#endif
    usize packet_index_{};
    bool extended_{false};
};

Controller controller;

#if defined(__x86_64__) || defined(__i386__)
void attach_lines();
#endif

class Ps2Device final : public display::InputDevice
{
public:
    explicit Ps2Device(bool mouse)
        : mouse_(mouse)
    {
    }

    u32 capabilities() const override
    {
        return (1u << OK_INPUT_TYPE_SYN) | (1u << OK_INPUT_TYPE_KEY) | (mouse_ ? 1u << OK_INPUT_TYPE_REL : 0u);
    }

    Status activate() override
    {
        {
            const PumpLock::Guard guard(pump_lock);
            if (!controller.ready_)
            {
                return Status::no_device("i8042 is stopped");
            }
            if (!active_)
            {
                controller.take(mouse_);
                if (controller.framing_.packet_size != 3 && controller.framing_.packet_size != 4)
                {
                    controller.give_back();
                    return Status::unsupported("unknown i8042 packet format");
                }
                active_ = true;
            }
        }
#if defined(__x86_64__) || defined(__i386__)
        attach_lines();
#endif
        return {};
    }

    bool active_locked() const
    {
        return active_;
    }

    Status deactivate() override
    {
        const PumpLock::Guard guard(pump_lock);
        if (active_)
        {
            controller.give_back();
        }
        active_ = false;
        return Status::success();
    }

    usize poll(std::span<display::InputSample> out) override
    {
#if defined(__x86_64__) || defined(__i386__)
        if (active_ && controller.ready_ && !controller.bound_)
        {
            attach_lines();
        }
#endif
        const PumpLock::Guard guard(pump_lock);
        if (!active_ || !controller.ready_)
        {
            return 0;
        }
        auto& ring = mouse_ ? controller.pointer : controller.keyboard;
        controller.pump_locked(display::InputOrigin::poll, &ring);
        if (ring.loss.announce(ring.dropped))
        {
            report_loss();
            return 0;
        }
        return ring.pop(out);
    }

private:
    bool mouse_;
    bool active_{false};
};

Ps2Device keyboard{false};
Ps2Device mouse{true};
#if defined(__x86_64__) || defined(__i386__)
interrupt::InputCount serve_ps2(interrupt::InputIrq&)
{
    Counts counts{};
    {
        const PumpLock::Guard guard(pump_lock);
        if (!controller.users_)
        {
            return {};
        }
        counts = controller.pump_locked(display::InputOrigin::interrupt);
    }
    return {counts.keys, counts.pointer};
}

interrupt::Ps2Irqs lines{keyboard, mouse, serve_ps2};

void attach_lines()
{
    // The BKL serializes activation. A callback may run inside bind.
    if (!interrupt::platform_irqs_started())
    {
        return;
    }
    {
        const PumpLock::Guard guard(pump_lock);
        if (controller.bound_)
        {
            return;
        }
    }
    const auto status = interrupt::bind_ps2_irqs(lines);
    const PumpLock::Guard guard(pump_lock);
    controller.bound_ = status.ok();
}
#endif

Status shutdown(ModuleShutdownPhase phase)
{
    {
        const PumpLock::Guard guard(pump_lock);
        switch (phase)
        {
            case ModuleShutdownPhase::capability:
            case ModuleShutdownPhase::preflight:
                if (!controller.ready_
                    || controller.users_ != usize{keyboard.active_locked()} + usize{mouse.active_locked()}
                    || (controller.users_ && controller.framing_.packet_size != 3
                        && controller.framing_.packet_size != 4))
                {
                    return Status::unsupported("i8042 loan or binding differs");
                }
                return {};
            case ModuleShutdownPhase::stop:
                controller.ready_ = false;
                if (controller.users_)
                {
                    controller.users_ = 1;
                    controller.give_back();
                }
                if (!controller.bound_)
                {
                    return controller.restore();
                }
                break;
            default:
                return Status::unsupported();
        }
    }
#if defined(__x86_64__) || defined(__i386__)
    auto status = interrupt::unbind_ps2_irqs(lines);
    const PumpLock::Guard guard(pump_lock);
    controller.bound_ = !status;
    return status;
#else
    return Status::unsupported();
#endif
}

constexpr std::string_view keyboard_name{"ps2-keyboard0"};
constexpr std::string_view mouse_name{"ps2-mouse0"};

Status init(NativeModuleContext& context)
{
    return os::drivers::DriverModule<shutdown>::load(
        context,
        [&]() -> Status
        {
            if (auto status = controller.probe(); !status)
            {
                return status;
            }
            if (auto status = native_module_publish_device(
                    context,
                    ModuleDeviceClass::input,
                    keyboard_name,
                    display::input_interface,
                    static_cast<display::InputDevice*>(&keyboard)
                );
                !status)
            {
                return status;
            }
            auto published = native_module_publish_device(
                context,
                ModuleDeviceClass::input,
                mouse_name,
                display::input_interface,
                static_cast<display::InputDevice*>(&mouse)
            );
            if (!published)
            {
                auto removed = native_module_withdraw_device(context, keyboard_name);
                return removed ? published : removed;
            }
            return {};
        },
        [] { return controller.restore(); }
    );
}

Status exit(NativeModuleContext& context)
{
    if (auto status = shutdown(ModuleShutdownPhase::stop); !status)
    {
        return status;
    }
    if (auto status = native_module_withdraw_device(context, mouse_name); !status)
    {
        return status;
    }
    return native_module_withdraw_device(context, keyboard_name);
}
} // namespace

OK_NATIVE_MODULE("ps2", "1", init, exit);
