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

    Status shutdown_capability() const override
    {
        return os::drivers::capability_virtio_rng_shutdown(source_);
    }

    Status preflight_shutdown() const override
    {
        return os::drivers::preflight_virtio_rng_shutdown(source_);
    }

    Status stop_shutdown() override
    {
        const auto status = os::drivers::stop_virtio_rng_shutdown(source_);
        stopped_ = status.ok();
        return status;
    }

    driver::EntropySource* source_{};
    bool stopped_{};
};

Entropy entropy;

driver::EntropySource* published_rng_owner{};

Status shutdown(ModuleShutdownPhase phase)
{
    if (!entropy.source_ || entropy.source_ != published_rng_owner)
    {
        return Status::unsupported("missing virtio-rng owner");
    }
    switch (phase)
    {
        case ModuleShutdownPhase::capability:
        case ModuleShutdownPhase::preflight:
            return {};
        case ModuleShutdownPhase::stop:
            return entropy.stopped_ ? Status{} : Status::busy("virtio-rng reset was not acknowledged");
    }
    return Status::unsupported();
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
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
            published_rng_owner = entropy.source_ = source.value();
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
