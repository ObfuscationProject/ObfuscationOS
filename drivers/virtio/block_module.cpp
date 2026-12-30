// Native module "virtio-blk": probes the Virtio disk in init and publishes it.
// The root filesystem lives on it, so the module has no exit entry and the
// loader refuses to unload it.

#include <ok/core/module_abi.hpp>
#include "../module_interfaces.hpp"
#include "../module_lifecycle.hpp"
#include "block.hpp"
#include "traffic_node.hpp"

namespace
{
using namespace ok;
os::drivers::TrafficNode<os::drivers::disk_bytes> traffic;

class Block final : public os::drivers::BlockDriver
{
public:
    driver::BlockDevice& device() override
    {
        return *device_;
    }

    Result<driver::BlockDevice*> installation_peer() override
    {
        return os::drivers::probe_installation_peer();
    }

    Status shutdown_capability() const override
    {
        return os::drivers::capability_virtio_block_shutdown(*device_);
    }

    Status preflight_shutdown() const override
    {
        return os::drivers::preflight_virtio_block_shutdown(*device_);
    }

    Status stop_shutdown() override
    {
        return os::drivers::stop_virtio_block_shutdown(*device_);
    }

    driver::BlockDevice* device_{};
};

Block block;

driver::BlockDevice* published_block_owner{};

Status shutdown(ModuleShutdownPhase phase)
{
    if (!block.device_ || block.device_ != published_block_owner)
    {
        return Status::unsupported("missing virtio-block owner");
    }
    switch (phase)
    {
        case ModuleShutdownPhase::capability:
        case ModuleShutdownPhase::preflight:
            return {};
        case ModuleShutdownPhase::stop:
            return {};
    }
    return Status::unsupported();
}

Status init(NativeModuleContext& context)
{
    auto loaded = os::drivers::DriverModule<shutdown>::load<os::drivers::StartupCharge::provisional>(
        context,
        [&]() -> Status
        {
            auto device = os::drivers::probe_virtio_block(&context);
            if (!device)
            {
                return device.status();
            }
            published_block_owner = block.device_ = device.value();
            return native_module_publish_device(
                context,
                ModuleDeviceClass::block,
                os::drivers::block_device,
                os::drivers::block_interface,
                static_cast<os::drivers::BlockDriver*>(&block)
            );
        },
        os::drivers::abort_virtio_block_probe
    );
    if (loaded)
    {
        traffic.publish(context, "blk-traffic");
    }
    return loaded;
}
} // namespace

OK_NATIVE_MODULE("virtio-blk", "1", init, nullptr);
