#pragma once

// The USB host interface the xhci module publishes and the class driver
// interface the usb-hid module publishes. The boot glue acquires both and
// binds the class driver to the host (modules cannot import from each other
// through the SDK's export list). Both are runtime device boundaries, so the
// interfaces are virtual. Seat polls, PCM and block I/O share one host gate.

#include <ok/audio/device.hpp>

#include <span>
#include <string_view>

namespace os::drivers
{
class BlockDriver;
} // namespace os::drivers

namespace os::drivers::usb
{

inline constexpr std::string_view host_module{"xhci"};
inline constexpr std::string_view host_device{"xhci0"};
inline constexpr std::string_view host_interface{"os.usb.host.v10"};
inline constexpr std::string_view hid_module{"usb-hid"};
inline constexpr std::string_view hid_device{"usb-hid"};
inline constexpr std::string_view class_interface{"os.usb.class-driver.v10"};
// A class driver calls the host it is bound to, and the boot glue compares
// only names: both change their version together.
static_assert(class_interface.ends_with(host_interface.substr(host_interface.rfind('.'))));

constexpr std::string_view input_devices[]{"usb-keyboard0", "usb-mouse0", "usb-tablet0"};
inline constexpr ok::usize max_devices = 12;
// A disk that answered discovery can still take many seconds for a cache flush
// or a block erase. A timeout ends the disk, so only a dead one should see it.
inline constexpr ok::u64 disk_probe_ns = 1'000'000'000, disk_request_ns = 30 * disk_probe_ns;

enum class Speed : ok::u8
{
    unknown,
    full,
    low,
    high,
    super,
};

// A composite device can supply several interfaces with the same generation.
struct DeviceInfo
{
    ok::u64 generation{0};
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

inline constexpr ok::usize disk_slots = 16;

class Host
{
public:
    virtual bool enter()
    {
        return true;
    }

    virtual void leave()
    {
    }

    // Called under the host gate by the single storage consumer. Pin the
    // publication until that consumer polls again after all old users drain.
    virtual BlockDriver* storage(ok::usize)
    {
        return nullptr;
    }

    virtual bool bind_sound(ok::audio::PlaybackDevice*)
    {
        return false;
    }

    // Only service adds devices. Indices are sparse in [0, max_devices).
    // would_block while busy. Otherwise returns the last class request's
    // result (success if idle) and allows one new submission.
    virtual ok::Status service() = 0;
    // Includes enumerations still in progress at an input handover.
    [[nodiscard]] virtual ok::u64 generation() const = 0;
    // A failed class request can leave a connected port without a live slot.
    [[nodiscard]] virtual bool connected_port(ok::u8 port) const = 0;
    // An input reset retired this port's device, which keeps its place until
    // it is configured again, disconnects or fails.
    [[nodiscard]] virtual bool returning(ok::u8 port) const = 0;
    // Only failed setup needs a retry delay. A device with stale input is
    // reset, which empties its own queue, and set up again.
    enum class DiscardReason
    {
        failed,
        stale_input
    };
    virtual void discard(ok::usize index, DiscardReason reason = DiscardReason::failed) = 0;
    [[nodiscard]] virtual ok::usize device_count() const = 0;
    [[nodiscard]] virtual const DeviceInfo* device(ok::usize index) const = 0;
    // Both submissions complete through service(). The class driver keeps
    // the control data span valid until then (bit 7 selects IN).
    virtual ok::Status control(ok::usize index, const Setup& setup, std::span<ok::u8> data) = 0;
    // Configures the selected interrupt IN endpoint and keeps transfers queued.
    virtual ok::Status start_interrupt(ok::usize index) = 0;
    // The next completed interrupt transfer's bytes (0 when none yet).
    virtual ok::Result<ok::usize> interrupt(ok::usize index, std::span<ok::u8> report) = 0;

protected:
    ~Host() = default;
};

template <class H>
struct Guard
{
    H& host;
    bool held;

    explicit Guard(H& h)
        : host(h)
        , held(h.enter())
    {
    }

    ~Guard()
    {
        if (held)
        {
            host.leave();
        }
    }

    explicit operator bool() const
    {
        return held;
    }
};

class ClassDriver
{
public:
    // Takes the devices of its class on `host` and publishes their devices.
    virtual ok::Status bind(Host& host, ok::usize available_inputs) = 0;

protected:
    ~ClassDriver() = default;
};

} // namespace os::drivers::usb
