// Native module "virtio-blk": probes the Virtio disk in init and publishes it.
// The root filesystem lives on it, so the module has no exit entry and the
// loader refuses to unload it.

#include <ok/core/module_abi.hpp>
#include "../module_interfaces.hpp"
#include "block.hpp"
#include "reset.hpp"

namespace
{
using namespace ok;

class Block final : public os::drivers::BlockDriver
{
public:
    driver::BlockDevice& device() override
    {
        return *device_;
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

Status init(NativeModuleContext& context)
{
    return os::drivers::virtio::start_module(
        context,
        [&]() -> Status
        {
            auto device = os::drivers::probe_virtio_block();
            if (!device)
            {
                return device.status();
            }
            block.device_ = device.value();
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
}
} // namespace

OK_NATIVE_MODULE("virtio-blk", "1", init, nullptr);
