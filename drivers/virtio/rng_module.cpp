// Native module "virtio-rng": probes the Virtio entropy device in init and
// publishes it; exit resets the device so the module's queue memory can be
// released (the loader refuses unload while a consumer holds the device or
// its interrupt handler is bound).

#include <ok/core/module_abi.hpp>
#include "../module_interfaces.hpp"
#include "reset.hpp"
#include "rng.hpp"

namespace
{
using namespace ok;

class Entropy final : public os::drivers::EntropyDriver
{
public:
    driver::EntropySource& source() override
    {
        return *source_;
    }

    Status preflight_shutdown() const override
    {
        return os::drivers::preflight_virtio_rng_shutdown(source_);
    }

    Status stop_shutdown() override
    {
        return os::drivers::stop_virtio_rng_shutdown(source_);
    }

    driver::EntropySource* source_{};
};

Entropy entropy;

Status rng_shutdown(ModuleShutdownPhase phase)
{
    if (!entropy.source_)
    {
        return Status::unsupported("missing Virtio entropy owner");
    }
    return phase == ModuleShutdownPhase::stop ? entropy.stop_shutdown() : entropy.preflight_shutdown();
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, rng_shutdown); !status)
    {
        return status;
    }
    return os::drivers::virtio::start_module(
        context,
        [&]() -> Status
        {
            auto source = os::drivers::probe_virtio_rng();
            if (!source)
            {
                return source.status();
            }
            entropy.source_ = source.value();
            return native_module_publish_device(
                context,
                ModuleDeviceClass::entropy,
                os::drivers::entropy_device,
                os::drivers::entropy_interface,
                static_cast<os::drivers::EntropyDriver*>(&entropy)
            );
        },
        os::drivers::abort_virtio_rng_probe
    );
}

Status exit(NativeModuleContext& context)
{
    if (auto status = os::drivers::stop_virtio_rng_shutdown(entropy.source_); !status)
    {
        return status;
    }
    return native_module_withdraw_device(context, os::drivers::entropy_device);
}
} // namespace

OK_NATIVE_MODULE("virtio-rng", "1", init, exit);
