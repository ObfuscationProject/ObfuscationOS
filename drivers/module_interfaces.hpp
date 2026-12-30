#pragma once

// Device interfaces the distribution's driver modules publish through the
// kernel module loader (ok/core/module_abi.hpp) and its boot glue acquires.
// Both sides compile against the same SDK and these declarations; the kernel
// carries the objects as opaque pointers checked by interface name. This is a
// runtime device boundary, so the interfaces are virtual.

#include <ok/driver/driver.hpp>
#include <ok/driver/entropy.hpp>

#include <array>
#include <span>
#include <string_view>

namespace os::drivers
{

// Module file names in the boot archive, descriptor names and device names.
inline constexpr std::string_view module_directory{"/lib/modules/"};
inline constexpr std::string_view sound_module{"virtio-snd"};
inline constexpr std::string_view entropy_module{"virtio-rng"};
inline constexpr std::string_view entropy_device{"virtio-rng0"};
inline constexpr std::string_view entropy_interface{"os.driver.entropy.v2"};
inline constexpr std::string_view block_module{"virtio-blk"};
inline constexpr std::string_view block_device{"virtio-blk0"};
inline constexpr std::string_view block_interface{"os.driver.block.v4"};
inline constexpr std::string_view ethernet_module{"virtio-net"};
inline constexpr std::string_view ethernet_device{"virtio-net0"};
inline constexpr std::string_view ethernet_interface{"os.driver.ethernet.v4"};
// Display and input modules publish the kernel's own interfaces
// (ok/display/device.hpp: ok.display.scanout.v1, ok.input.device.v2); the boot
// glue attaches their devices to seat0.
inline constexpr std::string_view gpu_module{"virtio-gpu"};
inline constexpr std::string_view gpu_device{"virtio-gpu0"};
inline constexpr std::string_view ramfb_module{"ramfb"};
inline constexpr std::string_view ramfb_device{"ramfb0"};
inline constexpr std::string_view input_module{"virtio-input"};
inline constexpr std::string_view ps2_module{"ps2"};
inline constexpr std::array<std::string_view, 6>
    input_devices{"virtio-input0", "virtio-input1", "virtio-input2", "virtio-input3", "ps2-keyboard0", "ps2-mouse0"};

class EntropyDriver
{
public:
    virtual ok::driver::EntropySource& source() = 0;
    // Read-only admission, then one serialized stop of the published source.
    virtual ok::Status shutdown_capability() const = 0;
    virtual ok::Status preflight_shutdown() const = 0;
    virtual ok::Status stop_shutdown() = 0;

protected:
    ~EntropyDriver() = default;
};

// A reader stays when its card leaves. Every request for the old card then fails
// with no_device, until reopen() takes the card that is there now. Only a caller
// that let go of everything from the old card may do that.
class Medium
{
public:
    // no_device when the opened medium is gone. A failed check of a
    // present medium preserves its error and does not permit a reopen.
    virtual ok::Status check() = 0;
    virtual ok::Status reopen() = 0;

protected:
    ~Medium() = default;
};

class BlockDriver
{
public:
    virtual ok::driver::BlockDevice& device() = 0;

    virtual Medium* medium()
    {
        return nullptr;
    }

    // Printable ASCII, empty when the device gave no name.
    virtual std::string_view model() const
    {
        return {};
    }

    virtual ok::Result<ok::driver::BlockDevice*> installation_peer()
    {
        return ok::Status::not_found();
    }

    virtual ok::Status shutdown_capability() const = 0;
    virtual ok::Status preflight_shutdown() const = 0;
    virtual ok::Status stop_shutdown() = 0;

protected:
    ~BlockDriver() = default;
};

inline constexpr std::string_view disks_interface{"os.driver.disks.v4"};

struct Disk
{
    ok::driver::BlockDevice* device{};
    std::string_view name{};
    std::string_view source{};
    ok::u32 logical_bytes{};
    std::string_view model{};
    bool removable{};
    Medium* medium{};
};

// One retained reference covers all controllers and their disks. The
// filesystem sees 512-byte sectors even on a native 4 KiB device.
class DiskDriver
{
public:
    virtual ok::Status activate(ok::u32 online) = 0;
    virtual std::span<const Disk> disks() const = 0;
    virtual ok::Status shutdown_capability() = 0;
    virtual ok::Status preflight_shutdown() = 0;
    virtual ok::Status stop_shutdown() = 0;

protected:
    ~DiskDriver() = default;
};

// The network service gate serializes the selected Ethernet link.
class EthernetDriver
{
public:
    virtual ok::Status start() = 0;
    virtual ok::Status stop() = 0;
    virtual ok::Status transmit(std::span<const std::byte> frame) = 0;
    virtual ok::Status try_transmit(std::span<const std::byte> frame) = 0;
    virtual ok::Result<ok::usize> poll_transmit(ok::usize budget) = 0;
    [[nodiscard]] virtual ok::usize transmit_credit() const = 0;
    virtual ok::Result<ok::usize> receive(std::span<std::byte> frame) = 0;
    [[nodiscard]] virtual std::array<ok::u8, 6> mac() const = 0;
    [[nodiscard]] virtual bool active() const = 0;
    [[nodiscard]] virtual ok::Status shutdown_capability() const = 0;
    [[nodiscard]] virtual ok::Status shutdown_transmit_idle(ok::usize& pending) = 0;
    [[nodiscard]] virtual ok::Status shutdown_preflight() const = 0;

    // The cable as of the last poll_transmit. No call into the driver: it is read on every pass.
    [[nodiscard]] bool carrier() const
    {
        return carrier_;
    }

protected:
    ~EthernetDriver() = default;
    // Stays true for a device that cannot tell.
    bool carrier_{true};
};

} // namespace os::drivers
