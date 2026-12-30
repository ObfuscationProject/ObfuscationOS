#include "modules/boot/distribution.hpp"

#include "modules/boot/driver_modules.hpp"
#include "ok/net/native_tcp_sdk_profile.hpp"
#include "ok/net/native_udp_sdk_profile.hpp"
#include "ok/net/service_gate.hpp"
#include "ok/user/native_futex_wake_operation_sdk_profile.hpp"

#ifdef OS_NET_DHCP
#include "network_policy.hpp"
#endif

extern "C" void ok_platform_console_write_char(char value) __attribute__((weak));
extern "C" void ok_platform_display_clear() __attribute__((weak));
extern "C" void ok_platform_display_write_char(char value) __attribute__((weak));

namespace os::boot
{
using namespace ok;
static_assert(ShutdownExtension<DistributionRuntime>);
static_assert(net::NativeUdpSdkExtension<DistributionRuntime>);

namespace
{
// The started link's driver; network_link acquired it before network_started_.
os::drivers::EthernetDriver* ethernet()
{
    return os::boot::ethernet_driver();
}

// The published entropy driver must own exactly the source POSIX holds: a
// missing driver admits only a missing source.
Status preflight_entropy_shutdown(const driver::EntropySource* source, bool final)
{
    auto* driver = os::boot::entropy_driver();
    if (driver == nullptr)
    {
        return source == nullptr ? Status{}
                                 : Status::unsupported("shutdown entropy source is not a published module device");
    }
    if (source != &driver->source())
    {
        return Status::unsupported("shutdown entropy source is not the original published Virtio owner");
    }
    return final ? driver->preflight_shutdown() : driver->shutdown_capability();
}

Status stop_entropy_shutdown(const driver::EntropySource* source)
{
    auto* driver = os::boot::entropy_driver();
    if (driver == nullptr)
    {
        return preflight_entropy_shutdown(source, true);
    }
    if (source != &driver->source())
    {
        return Status::unsupported("shutdown entropy source is not the original published Virtio owner");
    }
    return driver->stop_shutdown();
}
} // namespace

Status DistributionRuntime::self_test(Kernel& kernel)
{
    kernel_ = &kernel;
    self_test_passed_ = true;
    return {};
}

Status DistributionRuntime::start(Kernel& kernel)
{
    if (shutdown_started_)
    {
        return Status::busy("distribution shutdown closed ordinary admission");
    }
    kernel_ = &kernel;
    // What the screen says until a compositor takes seat0. The root is not
    // mounted or not read here, so this cannot name the image's kind.
    if (ok_platform_display_clear != nullptr && ok_platform_display_write_char != nullptr)
    {
        ok_platform_display_clear();
        for (const char value : std::string_view{"ObfuscationOS is starting.\n\n"
                                                 "If no login screen appears here, this image has no desktop.\n"
                                                 "Its login is on the serial console.\n\n"})
        {
            ok_platform_display_write_char(value);
        }
    }
    announce(kernel);
    return {};
}

void DistributionRuntime::announce(Kernel& kernel)
{
#if defined(OK_ENABLE_TEST_POINTS)
    // Tests may call start() themselves. Only the boot start after them may
    // announce success, when every test and its cleanup has succeeded.
    if (!self_test_passed_)
    {
        return;
    }
#endif
    if (boot_announced_)
    {
        return;
    }
    constexpr std::string_view marker{"OK_DISTRIBUTION boot=complete\n"};
    static_cast<void>(kernel.console().write(marker));
    if (ok_platform_console_write_char != nullptr)
    {
        for (const char value : marker)
        {
            ok_platform_console_write_char(value);
        }
    }
    boot_announced_ = true;
}

Status DistributionRuntime::window_preflight(Kernel& kernel)
{
    if (kernel.gui().compositor().surface_count())
    {
        return Status::unsupported("distribution shutdown has an undeclared window owner");
    }
    return {};
}

Result<net::NativeUdpLink> DistributionRuntime::network_link(Kernel&)
{
    if (shutdown_started_)
    {
        return Status::busy("distribution shutdown closed ordinary admission");
    }
    // Boot retained the selected Ethernet module before switching roots.
    auto driver = os::boot::acquire_ethernet_driver();
    if (!driver)
    {
        return driver.status();
    }
    auto& device = *driver.value();
    if (!network_started_)
    {
        if (auto status = device.start(); !status)
        {
            return status;
        }
        network_owner_ = &device;
        network_started_ = true;
    }
#if defined(OK_PRIVATE_NATIVE_TCP_SLIRP_FIXTURE)
    return net::NativeUdpLink{device.mac(), {0x52, 0x55, 0x0a, 0, 2, 2}, {10, 0, 2, 15}, {10, 0, 2, 2}};
#else
    return net::NativeUdpLink{device.mac(), {2, 0xaa, 0xbb, 0xcc, 0xdd, 0xee}, {192, 0, 2, 2}, {192, 0, 2, 1}};
#endif
}

// The probe build (net_probe) runs the link as a routed interface: the gateway
// is resolved through ARP and IPv6 autoconfigures, as QEMU user networking on
// 192.0.2.0/24 expects. The OS_NET_DHCP builds (the graphical image with the
// network programs, the net-services DHCP fixture) bring the link up without
// IPv4: netd acquires the address and applies it through the interface
// ioctls. Other builds keep the static peer link.
Result<net::InterfaceConfig> DistributionRuntime::network_interface(Kernel& kernel)
{
#if defined(OS_NET_PROBE) || defined(OS_NET_DHCP)
    auto link = network_link(kernel);
    if (!link)
    {
        return link.status();
    }
#if defined(OS_NET_DHCP)
    return network_config(net::InterfaceConfig{link.value().local_mac, 1500, std::nullopt, true});
#else
    return net::InterfaceConfig{
        link.value().local_mac,
        1500,
        net::Ipv4Configuration{link.value().local_ip, 24, link.value().peer_ip, {}},
        true
    };
#endif
#else
    static_cast<void>(kernel);
    return Status::unsupported("distribution keeps the static peer link");
#endif
}

Result<net::ProbePlan> DistributionRuntime::network_probe(Kernel&)
{
#if defined(OS_NET_PROBE) && defined(OS_NET_DHCP)
    // Without an IPv4 address the probe reports the link and IPv6
    // autoconfiguration only; the IPv4 checks are netd's.
    return net::ProbePlan{false, std::nullopt, 0, 60000};
#elif defined(OS_NET_PROBE)
    // QEMU forwards 192.0.2.100:7 to an echo command (guestfwd).
    return net::ProbePlan{true, net::tcp::Endpoint{net::IpAddress{192, 0, 2, 100}, 7}, 8192, 60000};
#else
    return Status::unsupported("distribution requests no link probe");
#endif
}

Result<usize> DistributionRuntime::network_receive(Kernel&, std::span<std::byte> frame)
{
    if (shutdown_started_)
    {
        return Status::busy("distribution shutdown closed ordinary admission");
    }
    if (!network_started_)
    {
        return Status::not_initialized("native UDP link is inactive");
    }
    return ethernet()->receive(frame);
}

Status DistributionRuntime::network_transmit(Kernel&, std::span<const std::byte> frame)
{
    if (shutdown_started_)
    {
        return Status::busy("distribution shutdown closed ordinary admission");
    }
    if (!network_started_)
    {
        return Status::not_initialized("native UDP link is inactive");
    }
    return ethernet()->transmit(frame);
}

Status DistributionRuntime::network_try_transmit(Kernel&, std::span<const std::byte> frame)
{
    if (shutdown_started_)
    {
        return Status::busy("distribution shutdown closed ordinary admission");
    }
    if (!network_started_)
    {
        return Status::not_initialized("native UDP link is inactive");
    }
    auto* link = ethernet();
    if (!link || link != network_owner_)
    {
        return Status::unsupported("TX submission lost its started link");
    }
    return link->try_transmit(frame);
}

Result<net::NativeUdpTransmitState> DistributionRuntime::network_poll_transmit(Kernel&, usize budget)
{
    if (shutdown_started_)
    {
        return Status::busy("distribution shutdown closed ordinary admission");
    }
    if (!network_started_)
    {
        return Status::not_initialized("native UDP link is inactive");
    }
    auto* device = ethernet();
    auto completed = device->poll_transmit(budget);
    if (!completed)
    {
        return completed.status();
    }
    return net::NativeUdpTransmitState{completed.value(), device->transmit_credit(), device->carrier()};
}

Status DistributionRuntime::shutdown_capability(Kernel& kernel)
{
    return check_inventory(kernel, false);
}

Status DistributionRuntime::shutdown_transmit_idle(Kernel& kernel, usize& pending)
{
    pending = 0;
    auto* link = ethernet();
    if (shutdown_started_ || kernel_ != &kernel || !network_started_ || !link || link != network_owner_)
    {
        return Status::unsupported("TX drain lost its started link");
    }
    auto status = link->shutdown_transmit_idle(pending);
    return status && !link->active() ? Status::unsupported("TX drain lost its started link") : status;
}

Status DistributionRuntime::shutdown_preflight(Kernel& kernel)
{
    return check_inventory(kernel, true);
}

Status DistributionRuntime::check_inventory(Kernel& kernel, bool final)
{
    if (shutdown_started_)
    {
        return shutdown_failure_ ? Status::busy("distribution shutdown already consumed its producers")
                                 : shutdown_failure_;
    }
    if (kernel_ != &kernel)
    {
        return Status::unsupported("distribution shutdown has an unknown kernel");
    }
    if (auto status = shutdown_driver_inventory(); !status)
    {
        return status;
    }
    auto* link = ethernet();
    if ((network_started_ && (!link || link != network_owner_))
        || (final && network_started_ != (link && link->active())))
    {
        return Status::unsupported("distribution network owner differs from boot");
    }
    if (link)
    {
        if (auto status = final ? link->shutdown_preflight() : link->shutdown_capability(); !status)
        {
            return status;
        }
    }
    if (kernel.gui().desktop().shared_buffer_count())
    {
        return Status::unsupported("distribution shutdown has an undeclared GUI shared-buffer owner");
    }
    if (auto status = preflight_entropy_shutdown(kernel.posix().entropy_source(), final); !status)
    {
        return status;
    }
    return window_preflight(kernel);
}

Status DistributionRuntime::shutdown_stop_producers(Kernel& kernel)
{
    if (shutdown_started_)
    {
        return !shutdown_failure_  ? shutdown_failure_
               : shutdown_stopped_ ? Status{}
                                   : Status::busy("distribution shutdown callback is active");
    }
    if (kernel_ != &kernel)
    {
        return Status::unsupported("shutdown kernel changed");
    }
    shutdown_started_ = true;
    stop_unused_playback();
    const auto* source = kernel.posix().entropy_source();
    kernel.posix().set_entropy_source(nullptr);
    shutdown_failure_ = stop_entropy_shutdown(source);
    // A peer failure cannot leave a known NIC producing DMA.
    if (network_started_)
    {
        const net::ServiceScope service;
        auto* link = ethernet();
        auto status =
            link && link == network_owner_ ? link->stop() : Status::unsupported("shutdown link owner changed");
        if (shutdown_failure_ && !status)
        {
            shutdown_failure_ = status;
        }
    }
    shutdown_stopped_ = true;
    return shutdown_failure_;
}

} // namespace os::boot
