// Native module "ps2": the i8042 keyboard as a seat0 input device, published
// as "ps2-keyboard0".
//
// On the PC the kernel rescue console reads the same controller. The device
// therefore takes the controller only while a seat lease holder reads input:
// activate() asks the kernel to lend it (ok::display::lend_rescue_input) and
// deactivate() gives it back. Malta has an i8042 the kernel does not use.
// QEMU's controller translates to scan code set 1, whose make codes for the
// main block equal the evdev key codes of ok/uapi/input.h; E0-prefixed keys
// go through a table. Mouse (auxiliary) bytes are discarded: the PS/2 mouse is
// not a seat device yet.

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/display/seat.hpp>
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
u8 status() { return inb(0x64); }
u8 data() { return inb(0x60); }
constexpr bool lend_from_kernel = true;
#elif defined(__mips__)
// Malta's ISA I/O space through the PIIX4 bridge, uncached.
uptr isa(u16 port) { return static_cast<uptr>(static_cast<i32>(0xb8000000u)) + port; }
u8 status() { return *reinterpret_cast<volatile u8 *>(isa(0x64)); }
u8 data() { return *reinterpret_cast<volatile u8 *>(isa(0x60)); }
void command(u8 value) { *reinterpret_cast<volatile u8 *>(isa(0x64)) = value; }
void write_data(u8 value) { *reinterpret_cast<volatile u8 *>(isa(0x60)) = value; }
constexpr bool lend_from_kernel = false;
// No firmware set the controller up: turn on scan code translation (set 1),
// as the PC firmware does, and leave its interrupts off (the device is polled).
bool wait_input_clear()
{
    for (u32 attempt = 0; attempt < 100000; ++attempt)
        if (!(status() & 2)) return true;
    return false;
}
bool enable_translation()
{
    if (!wait_input_clear()) return false;
    command(0x20); // Read the configuration byte.
    u32 attempt = 0;
    while (!(status() & 1) && ++attempt < 100000) {}
    if (!(status() & 1)) return false;
    const auto config = static_cast<u8>((data() | 0x40) & ~0x03); // Translate; no IRQ 1/12.
    if (!wait_input_clear()) return false;
    command(0x60);
    if (!wait_input_clear()) return false;
    write_data(config);
    return true;
}
#define OS_PS2_SETUP 1
#else
#define OS_PS2_ABSENT 1
constexpr bool lend_from_kernel = false;
#endif

constexpr u8 output_full = 1, aux_output = 1u << 5;

// Set 1 E0-prefixed make codes to evdev key codes.
[[maybe_unused]] u16 extended(u8 code)
{
    switch (code)
    {
    case 0x1c: return 96;  // KEY_KPENTER
    case 0x1d: return 97;  // KEY_RIGHTCTRL
    case 0x38: return 100; // KEY_RIGHTALT
    case 0x47: return 102; // KEY_HOME
    case 0x48: return 103; // KEY_UP
    case 0x49: return 104; // KEY_PAGEUP
    case 0x4b: return 105; // KEY_LEFT
    case 0x4d: return 106; // KEY_RIGHT
    case 0x4f: return 107; // KEY_END
    case 0x50: return 108; // KEY_DOWN
    case 0x51: return 109; // KEY_PAGEDOWN
    case 0x52: return 110; // KEY_INSERT
    case 0x53: return 111; // KEY_DELETE
    default: return 0;
    }
}

class Ps2Keyboard final : public display::InputDevice
{
  public:
    Status initialize()
    {
#if defined(OS_PS2_ABSENT)
        return Status::not_found("this board has no i8042");
#else
        if (status() == 0xff) return Status::not_found("no i8042 controller");
#if defined(OS_PS2_SETUP)
        if (!enable_translation()) return Status::io_error("i8042 did not take its configuration");
#endif
        return Status::success();
#endif
    }
    u32 capabilities() const override { return (1u << OK_INPUT_TYPE_SYN) | (1u << OK_INPUT_TYPE_KEY); }
    Status activate() override
    {
        if (lend_from_kernel) ok::display::lend_rescue_input(true);
        active_ = true;
        extended_ = false;
        return Status::success();
    }
    Status deactivate() override
    {
        active_ = false;
        if (lend_from_kernel) ok::display::lend_rescue_input(false);
        return Status::success();
    }
    usize poll(std::span<display::InputRecord> out) override
    {
#if defined(OS_PS2_ABSENT)
        static_cast<void>(out);
        return 0;
#else
        if (!active_) return 0;
        usize count = 0;
        // A key is two records (the key and SYN_REPORT); keep room for both.
        for (usize guard = 0; guard < 64 && count + 2 <= out.size(); ++guard)
        {
            const auto flags = status();
            if (!(flags & output_full)) break;
            const auto byte = data();
            if (flags & aux_output) continue;
            if (byte == 0xe0)
            {
                extended_ = true;
                continue;
            }
            const bool released = byte & 0x80;
            const auto make = static_cast<u8>(byte & 0x7f);
            const u16 code = extended_ ? extended(make) : make;
            extended_ = false;
            if (!code) continue;
            out[count++] = {OK_INPUT_TYPE_KEY, code, released ? OK_INPUT_KEY_RELEASED : OK_INPUT_KEY_PRESSED};
            out[count++] = {OK_INPUT_TYPE_SYN, OK_INPUT_SYN_REPORT, 0};
        }
        return count;
#endif
    }

  private:
    bool active_{false};
    bool extended_{false};
};

Ps2Keyboard keyboard;
constexpr std::string_view device_name{"ps2-keyboard0"};

Status init(NativeModuleContext &context)
{
    if (auto status = keyboard.initialize(); !status) return status;
    return native_module_publish_device(context, ModuleDeviceClass::input, device_name, display::input_interface,
                                        static_cast<display::InputDevice *>(&keyboard));
}

Status exit(NativeModuleContext &context)
{
    return native_module_withdraw_device(context, device_name);
}
} // namespace

OK_NATIVE_MODULE("ps2", "1", init, exit);
