// Native module "virtio-net": publishes the boot-lifetime Virtio NIC owner;
// the consumer starts the link. Exit refuses while the link is active or quarantined, so an
// unload never frees descriptor rings a started device still owns.

#include <ok/core/module_abi.hpp>
#include "../module_interfaces.hpp"
#include "net.hpp"

namespace
{
using namespace ok;

class Ethernet final : public os::drivers::EthernetDriver
{
public:
    Status start() override
    {
        return device().start();
    }

    Status stop() override
    {
        return device().stop();
    }

    Status transmit(std::span<const std::byte> frame) override
    {
        return device().transmit(frame);
    }

    Status try_transmit(std::span<const std::byte> frame) override
    {
        return device().try_transmit(frame);
    }

    Result<usize> poll_transmit(usize budget) override
    {
        return device().poll_transmit(budget);
    }

    usize transmit_credit() const override
    {
        return device().transmit_credit();
    }

    Result<usize> receive(std::span<std::byte> frame) override
    {
        return device().receive(frame);
    }

    std::array<u8, 6> mac() const override
    {
        return device().mac();
    }

    bool active() const override
    {
        return device().active();
    }

    Status shutdown_capability() const override
    {
        return device().shutdown_capability();
    }

    Status shutdown_transmit_idle(usize& pending) override
    {
        return device().shutdown_transmit_idle(pending);
    }

    Status shutdown_preflight() const override
    {
        return device().shutdown_preflight();
    }

private:
    static os::drivers::VirtioNetDevice& device()
    {
        return os::drivers::virtio_net_device();
    }
};

Ethernet ethernet;

Status shutdown(ModuleShutdownPhase phase)
{
    // COMMIT has counted any frames still held by the NIC.
    switch (phase)
    {
        case ModuleShutdownPhase::capability:
            return ethernet.shutdown_capability();
        case ModuleShutdownPhase::preflight:
            return ethernet.shutdown_preflight();
        case ModuleShutdownPhase::stop:
            return ethernet.active() ? Status::busy("virtio-net still active") : ethernet.shutdown_capability();
    }
    return Status::unsupported();
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
    return native_module_publish_device(
        context,
        ModuleDeviceClass::network,
        os::drivers::ethernet_device,
        os::drivers::ethernet_interface,
        static_cast<os::drivers::EthernetDriver*>(&ethernet)
    );
}

Status exit(NativeModuleContext& context)
{
    auto& link = os::drivers::virtio_net_device();
    if (link.active() || !link.shutdown_preflight())
    {
        return Status::busy("virtio-net link is active or quarantined");
    }
    return native_module_withdraw_device(context, os::drivers::ethernet_device);
}
} // namespace

OK_NATIVE_MODULE("virtio-net", "1", init, exit);
