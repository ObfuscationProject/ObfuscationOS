#pragma once

// The distribution's kernel extension: the network link and its driver, the
// entropy source's and the NIC's retirement at shutdown, and the boot marker
// `OK_DISTRIBUTION boot=complete`. It draws nothing: the display stays the
// kernel's text console until a user-space compositor takes seat0. The
// prelinked desktop of modules/system-gui, now a test fixture, derives from it.

#include "ok/core/extension.hpp"
#include "ok/core/kernel.hpp"

namespace os::drivers
{
class EthernetDriver;
} // namespace os::drivers

namespace os::boot
{

class DistributionRuntime : public ok::KernelExtension
{
public:
    ok::Status self_test(ok::Kernel& kernel) override;
    ok::Status start(ok::Kernel& kernel) override;
    ok::Status shutdown_storage_capability(ok::fs::VirtualFileSystem&, ok::SystemPowerAction) override;
    ok::Status shutdown_storage_preflight(ok::fs::VirtualFileSystem&, ok::SystemPowerAction) override;
    ok::Status shutdown_storage_seal(ok::fs::VirtualFileSystem&, const ok::ShutdownStorageBarrier&) override;
    ok::Status shutdown_capability(ok::Kernel& kernel) override;
    ok::Status shutdown_transmit_idle(ok::Kernel& kernel, ok::usize& pending) override;
    ok::Status shutdown_preflight(ok::Kernel& kernel) override;
    ok::Status shutdown_stop_producers(ok::Kernel& kernel) override;
    ok::Result<ok::net::NativeUdpLink> network_link(ok::Kernel& kernel) override;
    ok::Result<ok::net::InterfaceConfig> network_interface(ok::Kernel& kernel) override;
    ok::Result<ok::net::ProbePlan> network_probe(ok::Kernel& kernel) override;
    ok::Result<ok::usize> network_receive(ok::Kernel& kernel, std::span<std::byte> frame) override;
    ok::Status network_transmit(ok::Kernel& kernel, std::span<const std::byte> frame) override;
    ok::Status network_try_transmit(ok::Kernel& kernel, std::span<const std::byte> frame) override;
    ok::Result<ok::net::NativeUdpTransmitState> network_poll_transmit(ok::Kernel& kernel, ok::usize budget) override;

protected:
    // Admits the shutdown only if every kernel window belongs to the
    // extension; this runtime owns none.
    virtual ok::Status window_preflight(ok::Kernel& kernel);
    // Writes the marker once; in a debug kernel only after its self-tests.
    void announce(ok::Kernel& kernel);

    ok::Kernel* kernel_{nullptr};
    bool self_test_passed_{false};
    bool shutdown_started_{false};

private:
    ok::Status check_inventory(ok::Kernel& kernel, bool final);
    drivers::EthernetDriver* network_owner_{};
    bool boot_announced_{false};
    bool network_started_{false};
    bool shutdown_stopped_{false};
    ok::Status shutdown_failure_{};
};

} // namespace os::boot
