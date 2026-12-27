#pragma once

// The USB host interface the xhci module publishes and the class driver
// interface the usb-hid module publishes. The boot glue acquires both and
// binds the class driver to the host (modules cannot import from each other
// through the SDK's export list). Both are runtime device boundaries, so the
// interfaces are virtual. Every call runs under the kernel lock.

#include <ok/core/types.hpp>

#include <span>
#include <string_view>

namespace os::drivers::usb
{

inline constexpr std::string_view host_module{"xhci"};
inline constexpr std::string_view host_device{"xhci0"};
inline constexpr std::string_view host_interface{"os.usb.host.v2"};
inline constexpr std::string_view hid_module{"usb-hid"};
inline constexpr std::string_view hid_device{"usb-hid"};
inline constexpr std::string_view class_interface{"os.usb.class-driver.v1"};

inline constexpr ok::usize max_devices = 4;

enum class Speed : ok::u8
{
    unknown,
    full,
    low,
    high,
    super,
};

// One addressed and configured device and the interface the host selected:
// the first one with an interrupt IN endpoint.
struct DeviceInfo
{
    ok::u8 port{0};
    Speed speed{Speed::unknown};
    ok::u16 vendor{0}, product{0};
    ok::u8 configuration{0};
    ok::u8 interface_number{0}, interface_class{0}, interface_subclass{0}, interface_protocol{0};
    ok::u8 endpoint{0}; // Interrupt IN endpoint address (0x81 ...), 0 when none.
    ok::u16 max_packet{0};
    ok::u8 interval{0};                  // bInterval of that endpoint.
    ok::u16 report_descriptor_length{0}; // From the interface's HID descriptor, 0 when it has none.
};

struct Setup
{
    ok::u8 request_type{0};
    ok::u8 request{0};
    ok::u16 value{0};
    ok::u16 index{0};
};

class Host
{
public:
    [[nodiscard]] virtual ok::usize device_count() const = 0;
    [[nodiscard]] virtual const DeviceInfo* device(ok::usize index) const = 0;
    // A control transfer on the device's default endpoint; `data` is the data
    // stage (direction from request_type bit 7), empty for none.
    virtual ok::Status control(ok::usize index, const Setup& setup, std::span<ok::u8> data) = 0;
    // Configures the selected interrupt IN endpoint and keeps transfers queued.
    virtual ok::Status start_interrupt(ok::usize index) = 0;
    // Zero when empty. A confirmed disconnect returns no_device once,
    // discarding queued transfers; the index then stays empty.
    virtual ok::Result<ok::usize> interrupt(ok::usize index, std::span<ok::u8> report) = 0;

protected:
    ~Host() = default;
};

class ClassDriver
{
public:
    // Takes the devices of its class on `host` and publishes their devices.
    virtual ok::Status bind(Host& host) = 0;

protected:
    ~ClassDriver() = default;
};

} // namespace os::drivers::usb
