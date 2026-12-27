// Native module "ps2": the i8042 keyboard and mouse as seat0 input devices,
// published as "ps2-keyboard0" and "ps2-mouse0".
//
// On the PC the kernel rescue console reads the same controller. The devices
// therefore take the controller only while a seat lease holder reads input:
// the first activate() asks the kernel to lend it (ok::display::lend_rescue_input)
// and the last deactivate() gives it back; the kernel then sets its mouse up
// again. Malta has an i8042 the kernel does not use; the module sets it up.
//
// Keyboard: QEMU's controller translates to scan code set 1, whose make codes
// for the main block equal the evdev key codes of ok/uapi/input.h; E0-prefixed
// keys go through a table. Mouse: on activation the module sets the standard
// three-byte stream (defaults, then enable reporting) and reports REL_X,
// REL_Y and the three buttons. Both devices share one controller: whichever is
// polled moves every pending byte to the queue of the device it belongs to.
//
// Interrupts: the PC's lines 1 and 12 belong to the kernel (bound at boot);
// they still end the kernel's idle wait, after which seat0's service pass
// drains the controller. Malta's controller is drained on the tick.

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/uapi/input.h>

namespace
{
using namespace ok;

#if defined(__x86_64__) || defined(__i386__)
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

constexpr bool lend_from_kernel = true;
constexpr bool owns_configuration = false;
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

    usize pop(std::span<display::InputRecord> out)
    {
        usize moved = 0;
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
    }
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
            if (!configure(0x40, 0x33))
            {
                return Status::io_error("i8042 did not take its configuration");
            }
            if (!write_command(0xa8))
            {
                return Status::io_error("i8042 did not enable its auxiliary port");
            }
        }
        return Status::success();
#endif
    }

    // The first user takes the controller (and sets the mouse up), the last gives it back.
    void take(bool mouse)
    {
        if (!users_++)
        {
            if (lend_from_kernel)
            {
                ok::display::lend_rescue_input(true);
            }
            keyboard.clear();
            pointer.clear();
            extended_ = false;
#if !defined(OS_PS2_ABSENT)
            packet_index_ = 0;
#endif
        }
#if !defined(OS_PS2_ABSENT)
        if (mouse)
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
            ok::display::lend_rescue_input(false);
        }
    }

#if !defined(OS_PS2_ABSENT)
    void pump(const Ring& target, auto read_status, auto read_data)
    {
        if (!users_)
        {
            return;
        }
        // A batch from the other port cannot confirm an empty poll.
        for (usize guard = 0; guard < 128 || !target.count; ++guard)
        {
            const auto flags = read_status();
            if (!(flags & output_full) || flags == 0xff)
            {
                break;
            }
            const auto byte = read_data();
            if (flags & aux_output)
            {
                mouse_byte(byte);
            }
            else
            {
                keyboard_byte(byte);
            }
        }
    }
#endif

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

    // Configuration byte: set `set` bits, clear `clear` bits.
    static bool configure(u8 set, u8 clear)
    {
        u8 config = 0;
        if (!write_command(0x20) || !read_byte(config))
        {
            return false;
        }
        config = static_cast<u8>((config | set) & ~clear);
        if (!write_command(0x60) || !wait_input_clear())
        {
            return false;
        }
        write_data(config);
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

    void keyboard_byte(u8 byte)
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
        keyboard.push({OK_INPUT_TYPE_KEY, code, released ? OK_INPUT_KEY_RELEASED : OK_INPUT_KEY_PRESSED});
        keyboard.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }

    void mouse_byte(u8 byte)
    {
        // A packet starts with bit 3 set; anything else resynchronizes.
        if (packet_index_ == 0 && !(byte & 0x08))
        {
            return;
        }
        packet_[packet_index_++] = byte;
        if (packet_index_ < 3)
        {
            return;
        }
        packet_index_ = 0;
        const u8 header = packet_[0];
        if (header & 0xc0)
        {
            return; // Overflow.
        }
        const i32 dx = (header & 0x10) ? static_cast<i32>(packet_[1]) - 256 : packet_[1];
        const i32 dy = (header & 0x20) ? static_cast<i32>(packet_[2]) - 256 : packet_[2];
        if (dx)
        {
            pointer.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_X, dx});
        }
        if (dy)
        {
            pointer.push({OK_INPUT_TYPE_REL, OK_INPUT_REL_Y, -dy}); // PS/2 counts up; evdev counts down.
        }
        const u8 buttons = header & 7;
        constexpr u16 codes[3]{OK_INPUT_BTN_LEFT, OK_INPUT_BTN_RIGHT, OK_INPUT_BTN_MIDDLE};
        for (u8 bit = 0; bit < 3; ++bit)
        {
            if ((buttons ^ buttons_) & (1u << bit))
            {
                pointer.push({OK_INPUT_TYPE_KEY, codes[bit], (buttons >> bit) & 1 ? 1 : 0});
            }
        }
        buttons_ = buttons;
        pointer.push({OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0});
    }

    u8 packet_[3]{};
    usize packet_index_{0};
    u8 buttons_{0};
#endif
    bool extended_{false};
    usize users_{0};
};

Controller controller;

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
        if (!active_)
        {
            controller.take(mouse_);
        }
        active_ = true;
        return Status::success();
    }

    Status deactivate() override
    {
        if (active_)
        {
            controller.give_back();
        }
        active_ = false;
        return Status::success();
    }

    usize poll(std::span<display::InputRecord> out) override
    {
        if (!active_)
        {
            return 0;
        }
        auto& ring = mouse_ ? controller.pointer : controller.keyboard;
#if !defined(OS_PS2_ABSENT)
        controller.pump(ring, status, data);
#endif
        return ring.pop(out);
    }

private:
    bool mouse_;
    bool active_{false};
};

Ps2Device keyboard{false};
Ps2Device mouse{true};
constexpr std::string_view keyboard_name{"ps2-keyboard0"};
constexpr std::string_view mouse_name{"ps2-mouse0"};

Status ps2_shutdown(ModuleShutdownPhase phase)
{
    if (phase == ModuleShutdownPhase::stop)
    {
        mouse.deactivate();
        return keyboard.deactivate();
    }
    return {};
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, ps2_shutdown); !status)
    {
        return status;
    }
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
    return native_module_publish_device(
        context,
        ModuleDeviceClass::input,
        mouse_name,
        display::input_interface,
        static_cast<display::InputDevice*>(&mouse)
    );
}

Status exit(NativeModuleContext& context)
{
    if (auto status = native_module_withdraw_device(context, mouse_name); !status)
    {
        return status;
    }
    return native_module_withdraw_device(context, keyboard_name);
}
} // namespace

OK_NATIVE_MODULE("ps2", "1", init, exit);
